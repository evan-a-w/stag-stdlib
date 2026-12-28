#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stag_ffi.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#include <mach-o/dyld.h>
#endif

typedef stag_str_t Str;

enum {
  missing = -1,
  deadline_expired = -1,
  max_ipc_frame = 256 * 1024 * 1024
};

static char **current_environ(void) {
#ifdef __APPLE__
  return *_NSGetEnviron();
#else
  extern char **environ;
  return environ;
#endif
}

static Str make_str(const char *s) {
  return stag_str_new((const uint8_t *)s, strlen(s));
}

static int copy_text(const uint8_t *data, size_t n, char **out) {
  if (memchr(data, 0, n)) return EINVAL;
  char *s = malloc(n + 1);
  if (!s) return ENOMEM;
  memcpy(s, data, n);
  s[n] = 0;
  *out = s;
  return 0;
}

static int str_to_cstr(Str value, char **out) {
  return copy_text(stag_str_data(value), stag_str_len(value), out);
}

Str parallel_error(int64_t status) {
  return make_str(strerror((int)status));
}

int64_t parallel_cpu_count(void) {
  long n = sysconf(_SC_NPROCESSORS_ONLN);
  return n >= 1 ? (int64_t)n : 1;
}

int64_t parallel_pid(void) {
  return (int64_t)getpid();
}

int64_t parallel_pid_alive(int64_t pid) {
  if (pid <= 0 || pid > INT32_MAX) return 0;
  if (kill((pid_t)pid, 0) == 0) return 1;
  return errno == EPERM ? 1 : 0;
}

int64_t parallel_monotonic_ns(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return -1;
  return ts.tv_sec * INT64_C(1000000000) + ts.tv_nsec;
}

int64_t parallel_env(Str key, Str *out) {
  char *name = NULL;
  int err = str_to_cstr(key, &name);
  if (err) return err;
  if (!*name || strchr(name, '=')) {
    err = EINVAL;
  } else {
    const char *v = getenv(name);
    if (v) *out = make_str(v);
    else err = missing;
  }
  free(name);
  return err;
}

static void close_fd(int *fd) {
  if (*fd >= 0) {
    close(*fd);
    *fd = -1;
  }
}

/* Write to a socket without triggering SIGPIPE (MSG_NOSIGNAL on Linux,
   SO_NOSIGPIPE on Darwin/BSD), falling back to write() for non-socket fds. */
static ssize_t ipc_send_some(int fd, const uint8_t *buf, size_t n) {
#ifdef MSG_NOSIGNAL
  ssize_t r = send(fd, buf, n, MSG_NOSIGNAL);
  if (r < 0 && errno == ENOTSOCK) return write(fd, buf, n);
  return r;
#else
  return write(fd, buf, n);
#endif
}

static int write_fd_exact(int fd, const uint8_t *buf, size_t n) {
  size_t sent = 0;
  while (sent < n) {
    ssize_t w = ipc_send_some(fd, buf + sent, n - sent);
    if (w > 0) {
      sent += (size_t)w;
      continue;
    }
    if (w < 0 && errno == EINTR) continue;
    if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return errno;
    struct pollfd p = {.fd = fd, .events = POLLOUT};
    if (poll(&p, 1, -1) < 0 && errno != EINTR) return errno;
  }
  return 0;
}

static int read_fd_exact(int fd, uint8_t *buf, size_t n, int *eof_at_start) {
  size_t got = 0;
  while (got < n) {
    ssize_t r = read(fd, buf + got, n - got);
    if (r > 0) {
      got += (size_t)r;
      continue;
    }
    if (r == 0) {
      if (got == 0 && eof_at_start) {
        *eof_at_start = 1;
        return 0;
      }
      return ECONNRESET;
    }
    if (errno == EINTR) continue;
    if (errno != EAGAIN && errno != EWOULDBLOCK) return errno;
    struct pollfd p = {.fd = fd, .events = POLLIN};
    if (poll(&p, 1, -1) < 0 && errno != EINTR) return errno;
  }
  return 0;
}

static int worker_ipc_cloexec_done = 0;

static void ensure_worker_ipc_cloexec(void) {
  if (worker_ipc_cloexec_done) return;
  worker_ipc_cloexec_done = 1;
  (void)fcntl(3, F_SETFD, FD_CLOEXEC);
  (void)fcntl(4, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
  int one = 1;
  (void)setsockopt(4, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
}

int64_t parallel_write_stderr(Str data) {
  size_t sent = 0;
  const uint8_t *buf = stag_str_data(data);
  size_t n = stag_str_len(data);
  while (sent < n) {
    ssize_t w = write(STDERR_FILENO, buf + sent, n - sent);
    if (w > 0) { sent += (size_t)w; continue; }
    if (w < 0 && errno == EINTR) continue;
    if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return errno;
    struct pollfd p = {.fd = STDERR_FILENO, .events = POLLOUT};
    if (poll(&p, 1, -1) < 0 && errno != EINTR) return errno;
  }
  return 0;
}

#ifndef __APPLE__
static int read_link_target(const char *path, Str *out) {
  for (size_t n = 256; n <= PTRDIFF_MAX; n *= 2) {
    char *buf = malloc(n);
    if (!buf) return ENOMEM;
    ssize_t len = readlink(path, buf, n);
    int err = len < 0 ? errno : 0;
    if (!err && (size_t)len < n) *out = stag_str_new((const uint8_t *)buf, (size_t)len);
    free(buf);
    if (err || (size_t)len < n) return err;
  }
  return EOVERFLOW;
}
#endif

int64_t parallel_executable_path(Str *out) {
#ifdef __APPLE__
  uint32_t n = 0;
  _NSGetExecutablePath(NULL, &n);
  char *path = malloc(n);
  if (!path) return ENOMEM;
  int err = 0;
  if (_NSGetExecutablePath(path, &n) != 0) {
    err = EIO;
  } else {
    char *resolved = realpath(path, NULL);
    if (!resolved) err = errno;
    else { *out = make_str(resolved); free(resolved); }
  }
  free(path);
  return err;
#else
  int err = read_link_target("/proc/self/exe", out);
  if (err) return err;
  struct stat exe, file;
  if (stat("/proc/self/exe", &exe)) return errno;
  char *path = NULL;
  err = str_to_cstr(*out, &path);
  if (err) return err;
  if (stat(path, &file)) err = errno;
  else if (exe.st_dev != file.st_dev || exe.st_ino != file.st_ino) err = ENOENT;
  free(path);
  return err;
#endif
}

static void write_u32le_raw(uint8_t out[4], uint32_t v) {
  out[0] = (uint8_t)(v & 0xffu);
  out[1] = (uint8_t)((v >> 8) & 0xffu);
  out[2] = (uint8_t)((v >> 16) & 0xffu);
  out[3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint32_t read_u32le_raw(const uint8_t in[4]) {
  return (uint32_t)in[0]
       | ((uint32_t)in[1] << 8)
       | ((uint32_t)in[2] << 16)
       | ((uint32_t)in[3] << 24);
}

/* ---- Reusable zero-GC-allocation byte buffers ---- */

struct parallel_buf {
  uint8_t *data;
  size_t len;
  size_t cap;
};

static int buf_reserve(struct parallel_buf *b, size_t extra) {
  if (extra > PTRDIFF_MAX - b->len) return ENOMEM;
  size_t needed = b->len + extra;
  if (needed <= b->cap) return 0;
  size_t cap = b->cap ? b->cap * 2 : 256;
  while (cap < needed) {
    if (cap > PTRDIFF_MAX / 2) { cap = needed; break; }
    cap *= 2;
  }
  uint8_t *grown = realloc(b->data, cap);
  if (!grown) return ENOMEM;
  b->data = grown;
  b->cap = cap;
  return 0;
}

int64_t parallel_buf_create(int64_t initial_cap) {
  struct parallel_buf *b = malloc(sizeof *b);
  if (!b) abort();
  size_t cap = initial_cap > 64 ? (size_t)initial_cap : 64;
  b->data = malloc(cap);
  if (!b->data) abort();
  b->len = 0;
  b->cap = cap;
  return (int64_t)(intptr_t)b;
}

void parallel_buf_free(int64_t h) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (!b) return;
  free(b->data);
  free(b);
}

void parallel_buf_clear(int64_t h) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  b->len = 0;
}

int64_t parallel_buf_len(int64_t h) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  return (int64_t)b->len;
}

void parallel_buf_write_u8(int64_t h, int64_t v) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (buf_reserve(b, 1)) abort();
  b->data[b->len++] = (uint8_t)(v & 0xff);
}

void parallel_buf_write_u16le(int64_t h, int64_t v) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (buf_reserve(b, 2)) abort();
  uint16_t u = (uint16_t)v;
  b->data[b->len++] = (uint8_t)(u & 0xffu);
  b->data[b->len++] = (uint8_t)((u >> 8) & 0xffu);
}

void parallel_buf_write_u32le(int64_t h, int64_t v) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (buf_reserve(b, 4)) abort();
  write_u32le_raw(b->data + b->len, (uint32_t)v);
  b->len += 4;
}

void parallel_buf_write_i64le(int64_t h, int64_t v) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (buf_reserve(b, 8)) abort();
  uint64_t u = (uint64_t)v;
  for (int i = 0; i < 8; ++i) b->data[b->len++] = (uint8_t)((u >> (8 * i)) & 0xffu);
}

void parallel_buf_write_uvarint(int64_t h, int64_t v) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (buf_reserve(b, 10)) abort();
  uint64_t u = (uint64_t)v;
  while (u >= 128u) {
    b->data[b->len++] = (uint8_t)((u & 0x7fu) | 0x80u);
    u >>= 7;
  }
  b->data[b->len++] = (uint8_t)u;
}

void parallel_buf_write_svarint(int64_t h, int64_t v) {
  uint64_t u = ((uint64_t)v << 1) ^ (uint64_t)(v >> 63);
  parallel_buf_write_uvarint(h, (int64_t)u);
}

void parallel_buf_write_bytes(int64_t h, Str s) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  size_t n = stag_str_len(s);
  if (n == 0) return;
  if (buf_reserve(b, n)) abort();
  memcpy(b->data + b->len, stag_str_data(s), n);
  b->len += n;
}

int64_t parallel_buf_read_u8(int64_t h, int64_t pos) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  return (int64_t)b->data[(size_t)pos];
}

int64_t parallel_buf_read_u16le(int64_t h, int64_t pos) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  const uint8_t *p = b->data + (size_t)pos;
  return (int64_t)((uint64_t)p[0] | ((uint64_t)p[1] << 8));
}

int64_t parallel_buf_read_u32le(int64_t h, int64_t pos) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  return (int64_t)read_u32le_raw(b->data + (size_t)pos);
}

int64_t parallel_buf_read_i64le(int64_t h, int64_t pos) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  const uint8_t *p = b->data + (size_t)pos;
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v |= (uint64_t)p[i] << (8 * i);
  return (int64_t)v;
}

Str parallel_buf_read_bytes(int64_t h, int64_t pos, int64_t len) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  if (len <= 0) return stag_str_new((const uint8_t *)"", 0);
  return stag_str_new(b->data + (size_t)pos, (size_t)len);
}

Str parallel_buf_to_string(int64_t h) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  if (b->len == 0) return stag_str_new((const uint8_t *)"", 0);
  return stag_str_new(b->data, b->len);
}

void parallel_buf_set_string(int64_t h, Str s) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  b->len = 0;
  size_t n = stag_str_len(s);
  if (n == 0) return;
  if (buf_reserve(b, n)) abort();
  memcpy(b->data, stag_str_data(s), n);
  b->len = n;
}

/* ---- Persistent framed-IPC worker channel ---- */

struct deadline {
  struct timespec start;
  int64_t timeout_ms;
};

static int remaining_ns(const struct deadline *d, int64_t *left) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) return errno;
  const int64_t max_ms = INT64_MAX / INT64_C(1000000);
  const int64_t max_sec = INT64_MAX / INT64_C(1000000000) - 1;
  int64_t limit_ns = (d->timeout_ms > max_ms ? max_ms : d->timeout_ms) * INT64_C(1000000);
  int64_t dsec = (int64_t)now.tv_sec - (int64_t)d->start.tv_sec;
  if (dsec > max_sec) { *left = 0; return deadline_expired; }
  int64_t elapsed = dsec < 0 ? 0 : dsec * INT64_C(1000000000) + ((int64_t)now.tv_nsec - (int64_t)d->start.tv_nsec);
  if (elapsed < 0) elapsed = 0;
  *left = limit_ns - elapsed;
  return *left > 0 ? 0 : deadline_expired;
}

static int reap_child(pid_t child, int *status) {
  pid_t result;
  do {
    result = waitpid(child, status, 0);
  } while (result < 0 && errno == EINTR);
  return result < 0 ? errno : 0;
}

static int poll_child(pid_t child, const struct deadline *d, int *status) {
  for (;;) {
    pid_t result = waitpid(child, status, WNOHANG);
    if (result == child) return 0;
    if (result < 0 && errno != EINTR) return errno;
    int64_t left;
    int err = remaining_ns(d, &left);
    if (err) return err;
    struct timespec delay = {0, left < 10000000 ? left : 10000000};
    if (nanosleep(&delay, NULL) < 0 && errno != EINTR) return errno;
  }
}

static int is_executable_file(const char *path) {
  if (access(path, X_OK)) return errno;
  struct stat st;
  if (stat(path, &st)) return errno;
  return S_ISREG(st.st_mode) ? 0 : EACCES;
}

static int resolve_command(const char *name, char **out) {
  if (strchr(name, '/')) {
    int err = is_executable_file(name);
    if (err) return err;
    *out = strdup(name);
    return *out ? 0 : ENOMEM;
  }
  const char *path = getenv("PATH");
  char *fallback = NULL;
  if (!path) {
    size_t size = confstr(_CS_PATH, NULL, 0);
    if (!size) return ENOENT;
    fallback = malloc(size);
    if (!fallback) return ENOMEM;
    if (confstr(_CS_PATH, fallback, size) != size) { free(fallback); return ENOENT; }
    path = fallback;
  }
  size_t len = strlen(name);
  char *file = malloc(strlen(path) + len + 2);
  if (!file) { free(fallback); return ENOMEM; }
  int err = ENOENT, denied = 0;
  for (;;) {
    size_t n = strcspn(path, ":");
    memcpy(file, path, n);
    size_t slash = n && path[n - 1] != '/';
    if (slash) file[n] = '/';
    memcpy(file + n + slash, name, len + 1);
    err = is_executable_file(file);
    if (err == EACCES) denied = 1;
    else if (err != ENOENT && err != ENOTDIR && err != ENAMETOOLONG) break;
    if (!path[n]) {
      if (denied) err = EACCES;
      break;
    }
    path += n + 1;
  }
  free(fallback);
  if (err) free(file);
  else *out = file;
  return err;
}

struct rx_queued_frame {
  uint8_t *data;
  size_t len;
};

struct ipc_worker {
  int64_t id;
  pid_t pid;
  int write_fd;
  int read_fd;
  /* O(N) incremental frame reader with pre-allocation length validation. */
  uint8_t hdr_buf[4];
  size_t hdr_len;
  int reading_body;
  size_t body_expected;
  size_t body_len;
  uint8_t *body_buf;
  size_t body_cap;
  int body_ready;
  /* Overflow queue for pipelined frames drained during send_buf. */
  struct rx_queued_frame *q_frames;
  size_t q_head;
  size_t q_len;
  size_t q_cap;
  int rx_err;
  int rx_eof;
  int reaped;
  int64_t outcome;
};

static struct ipc_worker *ipc_workers = NULL;
static size_t ipc_worker_count = 0;
static size_t ipc_worker_cap = 0;
static int64_t next_ipc_worker_id = 1;

static int find_ipc_worker(int64_t id, size_t *index_out) {
  for (size_t i = 0; i < ipc_worker_count; ++i) {
    if (ipc_workers[i].id == id) {
      *index_out = i;
      return 1;
    }
  }
  return 0;
}

static int make_cloexec_socketpair(int sv[2]) {
  sv[0] = -1;
  sv[1] = -1;
#ifdef SOCK_CLOEXEC
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) {
    sv[0] = -1;
    sv[1] = -1;
    return errno;
  }
#else
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
    sv[0] = -1;
    sv[1] = -1;
    return errno;
  }
  if (fcntl(sv[0], F_SETFD, FD_CLOEXEC) < 0 ||
      fcntl(sv[1], F_SETFD, FD_CLOEXEC) < 0) {
    int err = errno;
    close_fd(&sv[0]);
    close_fd(&sv[1]);
    return err;
  }
#endif
#ifdef SO_NOSIGPIPE
  int one = 1;
  if (setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) < 0 ||
      setsockopt(sv[1], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) < 0) {
    int err = errno;
    close_fd(&sv[0]);
    close_fd(&sv[1]);
    return err;
  }
#endif
  return 0;
}

static int move_fd_min(int *fd_ptr, int min_fd) {
  int orig = *fd_ptr;
  if (orig >= min_fd) return 0;
  int copy;
  do copy = fcntl(orig, F_DUPFD_CLOEXEC, min_fd);
  while (copy < 0 && errno == EINTR);
  if (copy < 0) return errno;
  close(orig);
  *fd_ptr = copy;
  return 0;
}

static int set_nonblock(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return errno;
  if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return errno;
  return 0;
}

struct cursor { const uint8_t *p; size_t left; };

static int read_u32le_cursor(struct cursor *c, uint32_t *out) {
  if (c->left < 4) return EINVAL;
  *out = read_u32le_raw(c->p);
  c->p += 4;
  c->left -= 4;
  return 0;
}

static int read_field_cursor(struct cursor *c, char **out) {
  uint32_t n = 0;
  int err = read_u32le_cursor(c, &n);
  if (err) return err;
  if ((size_t)n > c->left) return EINVAL;
  err = copy_text(c->p, (size_t)n, out);
  c->p += (size_t)n;
  c->left -= (size_t)n;
  return err;
}

static int build_worker_env(char **extra_keys, char **extra_vals, size_t extra_count,
                            char ***envp_out) {
  for (size_t i = 0; i < extra_count; ++i) {
    if (!extra_keys[i][0] || strchr(extra_keys[i], '=')) return EINVAL;
  }
  char **base = current_environ();
  size_t base_count = 0;
  if (base) while (base[base_count]) ++base_count;
  char **out = calloc(base_count + extra_count + 1, sizeof *out);
  if (!out) return ENOMEM;
  size_t used = 0;
  for (size_t i = 0; i < base_count; ++i) {
    const char *eq = strchr(base[i], '=');
    int overridden = 0;
    if (eq) {
      size_t klen = (size_t)(eq - base[i]);
      for (size_t j = 0; j < extra_count; ++j) {
        if (strlen(extra_keys[j]) == klen && memcmp(base[i], extra_keys[j], klen) == 0) {
          overridden = 1;
          break;
        }
      }
    }
    if (!overridden) {
      out[used] = strdup(base[i]);
      if (!out[used]) {
        for (size_t k = 0; k < used; ++k) free(out[k]);
        free(out);
        return ENOMEM;
      }
      ++used;
    }
  }
  for (size_t j = 0; j < extra_count; ++j) {
    size_t klen = strlen(extra_keys[j]);
    size_t vlen = strlen(extra_vals[j]);
    char *entry = malloc(klen + 1 + vlen + 1);
    if (!entry) {
      for (size_t k = 0; k < used; ++k) free(out[k]);
      free(out);
      return ENOMEM;
    }
    memcpy(entry, extra_keys[j], klen);
    entry[klen] = '=';
    memcpy(entry + klen + 1, extra_vals[j], vlen + 1);
    out[used++] = entry;
  }
  out[used] = NULL;
  *envp_out = out;
  return 0;
}

static void free_str_array(char **arr) {
  if (!arr) return;
  for (size_t i = 0; arr[i]; ++i) free(arr[i]);
  free(arr);
}

int64_t parallel_spawn_worker(int64_t spec_buf_h, int64_t *id_out) {
  const struct parallel_buf *spec = (const struct parallel_buf *)(intptr_t)spec_buf_h;
  struct cursor c = {spec->data, spec->len};
  uint32_t argc = 0, envc = 0;
  int err = read_u32le_cursor(&c, &argc);
  if (!err && argc == 0) err = EINVAL;
  char **argv = NULL;
  size_t argv_read = 0;
  if (!err) {
    argv = calloc((size_t)argc + 1, sizeof *argv);
    if (!argv) err = ENOMEM;
  }
  while (!err && argv_read < argc) err = read_field_cursor(&c, &argv[argv_read++]);
  if (!err && (!argv[0] || !argv[0][0])) err = EINVAL;
  if (!err) err = read_u32le_cursor(&c, &envc);
  char **extra_keys = NULL;
  char **extra_vals = NULL;
  size_t env_read = 0;
  if (!err && envc > 0) {
    extra_keys = calloc(envc, sizeof *extra_keys);
    extra_vals = calloc(envc, sizeof *extra_vals);
    if (!extra_keys || !extra_vals) err = ENOMEM;
  }
  while (!err && env_read < envc) {
    err = read_field_cursor(&c, &extra_keys[env_read]);
    if (!err) err = read_field_cursor(&c, &extra_vals[env_read]);
    if (!err) ++env_read;
  }
  if (!err && c.left != 0) err = EINVAL;

  struct sigaction disposition;
  if (!err && sigaction(SIGCHLD, NULL, &disposition) < 0) err = errno;
  if (!err && (disposition.sa_handler != SIG_DFL ||
               (disposition.sa_flags & SA_NOCLDWAIT))) err = ECHILD;

  char *file = NULL;
  char **envp = NULL;
  if (!err) err = resolve_command(argv[0], &file);
  if (!err) err = build_worker_env(extra_keys, extra_vals, envc, &envp);
  if (!err && ipc_worker_count == ipc_worker_cap) {
    size_t cap = ipc_worker_cap ? ipc_worker_cap * 2 : 16;
    struct ipc_worker *grown = realloc(ipc_workers, cap * sizeof *grown);
    if (!grown) err = ENOMEM;
    else { ipc_workers = grown; ipc_worker_cap = cap; }
  }

  int req_sv[2] = {-1, -1};
  int rep_sv[2] = {-1, -1};
  if (!err) err = make_cloexec_socketpair(req_sv);
  if (!err) err = make_cloexec_socketpair(rep_sv);
  if (!err) err = move_fd_min(&req_sv[0], 5);
  if (!err) err = move_fd_min(&rep_sv[1], 5);
  if (!err) err = set_nonblock(req_sv[1]);
  if (!err) err = set_nonblock(rep_sv[0]);

  pid_t child = -1;
  if (!err) {
    posix_spawn_file_actions_t actions;
    err = posix_spawn_file_actions_init(&actions);
    if (!err) {
      err = posix_spawn_file_actions_adddup2(&actions, req_sv[0], 3);
      if (!err) err = posix_spawn_file_actions_adddup2(&actions, rep_sv[1], 4);
      posix_spawnattr_t attr;
      if (!err) err = posix_spawnattr_init(&attr);
      if (!err) {
        sigset_t mask;
        sigemptyset(&mask);
        err = posix_spawnattr_setsigmask(&attr, &mask);
        sigaddset(&mask, SIGTERM);
        sigaddset(&mask, SIGINT);
        sigaddset(&mask, SIGPIPE);
        if (!err) err = posix_spawnattr_setsigdefault(&attr, &mask);
        if (!err) err = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
        if (!err) err = posix_spawn(&child, file, &actions, &attr, argv, envp);
        posix_spawnattr_destroy(&attr);
      }
      posix_spawn_file_actions_destroy(&actions);
    }
  }

  close_fd(&req_sv[0]);
  close_fd(&rep_sv[1]);
  if (err) {
    close_fd(&req_sv[1]);
    close_fd(&rep_sv[0]);
  }
  free(file);
  free_str_array(envp);
  for (size_t i = 0; i < argv_read; ++i) free(argv[i]);
  free(argv);
  for (size_t i = 0; i < envc; ++i) {
    if (extra_keys) free(extra_keys[i]);
    if (extra_vals) free(extra_vals[i]);
  }
  free(extra_keys);
  free(extra_vals);
  if (err) return err;

  /* Shut down unused half-duplex directions on parent endpoints. */
  (void)shutdown(req_sv[1], SHUT_RD);
  (void)shutdown(rep_sv[0], SHUT_WR);

  int64_t id = next_ipc_worker_id++;
  ipc_workers[ipc_worker_count++] = (struct ipc_worker){
    .id = id,
    .pid = child,
    .write_fd = req_sv[1],
    .read_fd = rep_sv[0],
    .hdr_len = 0,
    .reading_body = 0,
    .body_expected = 0,
    .body_len = 0,
    .body_buf = NULL,
    .body_cap = 0,
    .body_ready = 0,
    .q_frames = NULL,
    .q_head = 0,
    .q_len = 0,
    .q_cap = 0,
    .rx_err = 0,
    .rx_eof = 0,
    .reaped = 0,
    .outcome = 0,
  };
  *id_out = id;
  return 0;
}

static int worker_enqueue_ready(struct ipc_worker *w) {
  if (!w->body_ready) return 0;
  if (w->q_len == w->q_cap) {
    size_t cap = w->q_cap ? w->q_cap * 2 : 4;
    struct rx_queued_frame *grown = malloc(cap * sizeof *grown);
    if (!grown) return ENOMEM;
    for (size_t i = 0; i < w->q_len; ++i) {
      grown[i] = w->q_frames[(w->q_head + i) % w->q_cap];
    }
    free(w->q_frames);
    w->q_frames = grown;
    w->q_head = 0;
    w->q_cap = cap;
  }
  uint8_t *copy = NULL;
  if (w->body_expected > 0) {
    copy = malloc(w->body_expected);
    if (!copy) return ENOMEM;
    memcpy(copy, w->body_buf, w->body_expected);
  }
  size_t tail = (w->q_head + w->q_len) % w->q_cap;
  w->q_frames[tail].data = copy;
  w->q_frames[tail].len = w->body_expected;
  ++w->q_len;
  w->body_ready = 0;
  w->reading_body = 0;
  w->body_expected = 0;
  w->body_len = 0;
  return 0;
}

/* O(N) incremental reader: validates 4-byte length header BEFORE allocating or reading payload.
   When [stop_on_frame] is non-zero (ordinary recv_any), stops as soon as one frame is ready
   in [w->body_buf] so steady-state receives perform zero heap allocations. */
static int worker_drain_read(struct ipc_worker *w, int stop_on_frame) {
  if (w->rx_err) return w->rx_err;
  if (stop_on_frame && w->body_ready) return 0;
  if (w->read_fd < 0) {
    w->rx_eof = 1;
    return 0;
  }
  for (;;) {
    if (w->body_ready) {
      if (stop_on_frame) return 0;
      int qerr = worker_enqueue_ready(w);
      if (qerr) { w->rx_err = qerr; return qerr; }
    }
    if (!w->reading_body) {
      ssize_t n = read(w->read_fd, w->hdr_buf + w->hdr_len, 4 - w->hdr_len);
      if (n > 0) {
        w->hdr_len += (size_t)n;
        if (w->hdr_len == 4) {
          uint32_t frame_len = read_u32le_raw(w->hdr_buf);
          w->hdr_len = 0;
          if (frame_len > (uint32_t)max_ipc_frame) {
            w->rx_err = EMSGSIZE;
            close_fd(&w->read_fd);
            return EMSGSIZE;
          }
          if (frame_len == 0) {
            w->body_expected = 0;
            w->body_len = 0;
            w->body_ready = 1;
            if (stop_on_frame) return 0;
          } else {
            if (w->body_cap < (size_t)frame_len) {
              uint8_t *grown = realloc(w->body_buf, (size_t)frame_len);
              if (!grown) { w->rx_err = ENOMEM; return ENOMEM; }
              w->body_buf = grown;
              w->body_cap = (size_t)frame_len;
            }
            w->body_expected = (size_t)frame_len;
            w->body_len = 0;
            w->reading_body = 1;
          }
        }
        continue;
      }
      if (n == 0) {
        w->rx_eof = 1;
        close_fd(&w->read_fd);
        return 0;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
      w->rx_eof = 1;
      close_fd(&w->read_fd);
      return 0;
    } else {
      ssize_t n = read(w->read_fd, w->body_buf + w->body_len, w->body_expected - w->body_len);
      if (n > 0) {
        w->body_len += (size_t)n;
        if (w->body_len == w->body_expected) {
          w->reading_body = 0;
          w->body_ready = 1;
          if (stop_on_frame) return 0;
        }
        continue;
      }
      if (n == 0) {
        w->rx_eof = 1;
        close_fd(&w->read_fd);
        return 0;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
      w->rx_eof = 1;
      close_fd(&w->read_fd);
      return 0;
    }
  }
}

static int worker_pop_frame_to_buf(struct ipc_worker *w, struct parallel_buf *dst, int *found) {
  *found = 0;
  if (w->q_len > 0) {
    struct rx_queued_frame f = w->q_frames[w->q_head];
    w->q_head = (w->q_head + 1) % w->q_cap;
    --w->q_len;
    dst->len = 0;
    if (f.len > 0) {
      int rerr = buf_reserve(dst, f.len);
      if (rerr) { free(f.data); return rerr; }
      memcpy(dst->data, f.data, f.len);
      dst->len = f.len;
    }
    free(f.data);
    *found = 1;
    return 0;
  }
  if (w->body_ready) {
    dst->len = 0;
    if (w->body_expected > 0) {
      int rerr = buf_reserve(dst, w->body_expected);
      if (rerr) return rerr;
      memcpy(dst->data, w->body_buf, w->body_expected);
      dst->len = w->body_expected;
    }
    w->body_ready = 0;
    w->body_expected = 0;
    w->body_len = 0;
    *found = 1;
    return 0;
  }
  if (w->rx_err) return w->rx_err;
  return 0;
}

/* Non-blocking reap check: returns 0 with *reaped_out = 1 if exited, 0 if still alive. */
static int worker_try_reap(struct ipc_worker *w, int *reaped_out) {
  if (w->reaped) {
    *reaped_out = 1;
    return 0;
  }
  for (;;) {
    int status = 0;
    pid_t r = waitpid(w->pid, &status, WNOHANG);
    if (r == w->pid) {
      close_fd(&w->write_fd);
      close_fd(&w->read_fd);
      w->reaped = 1;
      w->outcome = WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status);
      *reaped_out = 1;
      return 0;
    }
    if (r == 0) {
      *reaped_out = 0;
      return 0;
    }
    if (errno == EINTR) continue;
    return errno;
  }
}

int64_t parallel_worker_send_buf(int64_t id, int64_t buf_h) {
  size_t idx;
  if (!find_ipc_worker(id, &idx)) return EINVAL;
  struct ipc_worker *w = &ipc_workers[idx];
  if (w->write_fd < 0) return EPIPE;
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)buf_h;
  if (b->len > (size_t)max_ipc_frame) return EMSGSIZE;
  uint8_t hdr[4];
  write_u32le_raw(hdr, (uint32_t)b->len);
  size_t total = 4 + b->len;
  size_t sent = 0;
  while (sent < total) {
    const uint8_t *chunk = sent < 4 ? hdr + sent : b->data + (sent - 4);
    size_t chunk_len = sent < 4 ? 4 - sent : total - sent;
    ssize_t n = ipc_send_some(w->write_fd, chunk, chunk_len);
    if (n > 0) {
      sent += (size_t)n;
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return errno;
    struct pollfd pfds[2];
    nfds_t nfds = 1;
    pfds[0].fd = w->write_fd;
    pfds[0].events = POLLOUT;
    pfds[0].revents = 0;
    if (w->read_fd >= 0) {
      pfds[1].fd = w->read_fd;
      pfds[1].events = POLLIN;
      pfds[1].revents = 0;
      nfds = 2;
    }
    int pr = poll(pfds, nfds, -1);
    if (pr < 0) {
      if (errno == EINTR) continue;
      return errno;
    }
    if (nfds == 2 && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
      int derr = worker_drain_read(w, 0);
      if (derr) return derr;
    }
    if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) return EPIPE;
  }
  return 0;
}

int64_t parallel_worker_recv_any_buf(int64_t ids_buf_h, int64_t timeout_ms, int64_t dst_buf_h,
                                     int64_t *out_id, int64_t *out_kind, int64_t *out_status) {
  const struct parallel_buf *ids_b = (const struct parallel_buf *)(intptr_t)ids_buf_h;
  struct parallel_buf *dst_b = (struct parallel_buf *)(intptr_t)dst_buf_h;
  if (ids_b->len % 8 != 0) return EINVAL;
  size_t count = ids_b->len / 8;
  if (count == 0) return missing;
  int64_t stack_ids[16];
  int64_t *ids = count <= 16 ? stack_ids : malloc(count * sizeof *ids);
  if (!ids) return ENOMEM;
  for (size_t i = 0; i < count; ++i) {
    uint64_t v = 0;
    for (int b = 0; b < 8; ++b) v |= (uint64_t)ids_b->data[i * 8 + (size_t)b] << (8 * b);
    ids[i] = (int64_t)v;
  }
  for (size_t i = 0; i < count; ++i) {
    size_t idx;
    if (!find_ipc_worker(ids[i], &idx)) {
      if (count > 16) free(ids);
      return EINVAL;
    }
  }
  struct deadline d = {.timeout_ms = timeout_ms > 0 ? timeout_ms : 0};
  if (timeout_ms > 0 && clock_gettime(CLOCK_MONOTONIC, &d.start) < 0) {
    int err = errno;
    if (count > 16) free(ids);
    return err;
  }
  struct pollfd stack_pfds[16];
  size_t stack_idx[16];
  struct pollfd *pfds = count <= 16 ? stack_pfds : malloc(count * sizeof *pfds);
  size_t *pfd_worker_idx = count <= 16 ? stack_idx : malloc(count * sizeof *pfd_worker_idx);
  if (!pfds || !pfd_worker_idx) {
    if (count > 16) { free(pfds); free(pfd_worker_idx); free(ids); }
    return ENOMEM;
  }
  int err = 0;
  int zero_polled = 0;
  for (;;) {
    for (size_t i = 0; i < count; ++i) {
      size_t idx;
      if (!find_ipc_worker(ids[i], &idx)) { err = EINVAL; goto done; }
      int found = 0;
      err = worker_pop_frame_to_buf(&ipc_workers[idx], dst_b, &found);
      if (err) goto done;
      if (found) {
        *out_id = ids[i];
        *out_kind = 0;
        *out_status = 0;
        err = 0;
        goto done;
      }
    }
    int has_eof_alive = 0;
    for (size_t i = 0; i < count; ++i) {
      size_t idx;
      if (!find_ipc_worker(ids[i], &idx)) { err = EINVAL; goto done; }
      struct ipc_worker *w = &ipc_workers[idx];
      if (w->rx_eof || w->read_fd < 0) {
        int reaped = 0;
        err = worker_try_reap(w, &reaped);
        if (err) goto done;
        if (reaped) {
          *out_id = ids[i];
          *out_kind = 1;
          *out_status = w->outcome;
          err = 0;
          goto done;
        }
        has_eof_alive = 1;
      }
    }
    nfds_t nfds = 0;
    for (size_t i = 0; i < count; ++i) {
      size_t idx;
      if (!find_ipc_worker(ids[i], &idx)) { err = EINVAL; goto done; }
      if (ipc_workers[idx].read_fd >= 0) {
        pfds[nfds].fd = ipc_workers[idx].read_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        pfd_worker_idx[nfds] = idx;
        ++nfds;
      }
    }
    int poll_ms = -1;
    if (timeout_ms == 0) {
      if (zero_polled || nfds == 0) { err = missing; goto done; }
      zero_polled = 1;
      poll_ms = 0;
    } else if (timeout_ms > 0) {
      int64_t left = 0;
      int rem_err = remaining_ns(&d, &left);
      if (rem_err) {
        err = rem_err == deadline_expired ? missing : rem_err;
        goto done;
      }
      int64_t ms = left / INT64_C(1000000) + (left % INT64_C(1000000) != 0 ? 1 : 0);
      if (ms < 1) ms = 1;
      if (ms > INT_MAX) ms = INT_MAX;
      poll_ms = (int)ms;
    }
    if (has_eof_alive && (poll_ms < 0 || poll_ms > 5)) {
      poll_ms = 5;
    }
    if (nfds == 0) {
      /* All watched workers have closed fd 4 but haven't exited yet. */
      struct timespec delay = {0, (long)poll_ms * 1000000L};
      if (nanosleep(&delay, NULL) < 0 && errno != EINTR) { err = errno; goto done; }
      continue;
    }
    int pr = poll(pfds, nfds, poll_ms);
    if (pr < 0) {
      if (errno == EINTR) continue;
      err = errno;
      goto done;
    }
    if (pr == 0) {
      if (timeout_ms == 0) { err = missing; goto done; }
      if (timeout_ms > 0) {
        int64_t left = 0;
        int rem_err = remaining_ns(&d, &left);
        if (rem_err) {
          err = rem_err == deadline_expired ? missing : rem_err;
          goto done;
        }
      }
      continue;
    }
    for (nfds_t i = 0; i < nfds; ++i) {
      if (pfds[i].revents != 0) {
        err = worker_drain_read(&ipc_workers[pfd_worker_idx[i]], 1);
        if (err) goto done;
      }
    }
  }
done:
  if (count > 16) { free(pfds); free(pfd_worker_idx); free(ids); }
  return err;
}

int64_t parallel_worker_close(int64_t id, int64_t *out_status) {
  size_t idx;
  if (!find_ipc_worker(id, &idx)) return missing;
  struct ipc_worker *w = &ipc_workers[idx];
  close_fd(&w->write_fd);
  close_fd(&w->read_fd);
  int err = 0;
  if (!w->reaped) {
    struct deadline grace = {.timeout_ms = 2000};
    int status = 0;
    if (clock_gettime(CLOCK_MONOTONIC, &grace.start) < 0) {
      err = errno;
    } else {
      err = poll_child(w->pid, &grace, &status);
      if (err == deadline_expired) {
        (void)kill(w->pid, SIGTERM);
        struct deadline term_grace = {.timeout_ms = 500};
        if (clock_gettime(CLOCK_MONOTONIC, &term_grace.start) < 0 ||
            poll_child(w->pid, &term_grace, &status) != 0) {
          (void)kill(w->pid, SIGKILL);
          err = reap_child(w->pid, &status);
        } else {
          err = 0;
        }
      }
    }
    if (!err) {
      w->reaped = 1;
      w->outcome = WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status);
    }
  }
  if (!w->reaped) {
    return err ? err : EIO;
  }
  *out_status = w->outcome;
  free(w->body_buf);
  for (size_t i = 0; i < w->q_len; ++i) {
    free(w->q_frames[(w->q_head + i) % w->q_cap].data);
  }
  free(w->q_frames);
  if (idx + 1 < ipc_worker_count) {
    ipc_workers[idx] = ipc_workers[ipc_worker_count - 1];
  }
  --ipc_worker_count;
  return err;
}

int64_t parallel_worker_ipc_read_buf(int64_t buf_h) {
  ensure_worker_ipc_cloexec();
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)buf_h;
  b->len = 0;
  uint8_t hdr[4];
  int eof = 0;
  int err = read_fd_exact(3, hdr, 4, &eof);
  if (err) return err;
  if (eof) return missing;
  uint32_t len = read_u32le_raw(hdr);
  if (len > (uint32_t)max_ipc_frame) return EMSGSIZE;
  if (len == 0) return 0;
  err = buf_reserve(b, (size_t)len);
  if (err) return err;
  err = read_fd_exact(3, b->data, (size_t)len, NULL);
  if (!err) b->len = (size_t)len;
  return err;
}

int64_t parallel_worker_ipc_write_buf(int64_t buf_h) {
  ensure_worker_ipc_cloexec();
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)buf_h;
  if (b->len > (size_t)max_ipc_frame) return EMSGSIZE;
  uint8_t hdr[4];
  write_u32le_raw(hdr, (uint32_t)b->len);
  int err = write_fd_exact(4, hdr, 4);
  if (!err && b->len > 0) err = write_fd_exact(4, b->data, b->len);
  return err;
}
