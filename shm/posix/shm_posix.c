#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "../os/shm_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/random.h>
#endif

/* ---- Thread-safe atexit creator registry ---- */

struct shm_reg_node {
  uint64_t id;
  pid_t creator_pid;
  char *name;
  struct shm_reg_node *next;
};

static pthread_mutex_t g_shm_reg_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_shm_atexit_once = PTHREAD_ONCE_INIT;
static struct shm_reg_node *g_shm_reg_head = NULL;
static uint64_t g_shm_reg_next_id = 1;

static void shm_atexit_cleanup(void) {
  pthread_mutex_lock(&g_shm_reg_mu);
  struct shm_reg_node *head = g_shm_reg_head;
  g_shm_reg_head = NULL;
  pthread_mutex_unlock(&g_shm_reg_mu);

  pid_t me = getpid();
  while (head) {
    struct shm_reg_node *next = head->next;
    if (head->creator_pid == me && head->name) {
      (void)shm_unlink(head->name);
    }
    free(head->name);
    free(head);
    head = next;
  }
}

static void register_shm_atexit(void) {
  (void)atexit(shm_atexit_cleanup);
}

static int register_creator_name(const char *name, uint64_t *id_out) {
  pthread_once(&g_shm_atexit_once, register_shm_atexit);
  struct shm_reg_node *node = malloc(sizeof *node);
  if (!node) return ENOMEM;
  node->name = strdup(name);
  if (!node->name) {
    free(node);
    return ENOMEM;
  }
  node->creator_pid = getpid();

  pthread_mutex_lock(&g_shm_reg_mu);
  uint64_t id = g_shm_reg_next_id++;
  node->id = id;
  node->next = g_shm_reg_head;
  g_shm_reg_head = node;
  pthread_mutex_unlock(&g_shm_reg_mu);

  *id_out = id;
  return 0;
}

static void unregister_creator_name(uint64_t id) {
  if (id == 0) return;
  pthread_mutex_lock(&g_shm_reg_mu);
  struct shm_reg_node **pp = &g_shm_reg_head;
  while (*pp) {
    struct shm_reg_node *cur = *pp;
    if (cur->id == id) {
      *pp = cur->next;
      pthread_mutex_unlock(&g_shm_reg_mu);
      free(cur->name);
      free(cur);
      return;
    }
    pp = &cur->next;
  }
  pthread_mutex_unlock(&g_shm_reg_mu);
}

/* ---- CSPRNG name generation ("/s-" + 20 hex chars = 23 chars <= 25, < macOS PSHMNAMLEN=31) ---- */

static int fill_random_bytes(uint8_t *buf, size_t len) {
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  arc4random_buf(buf, len);
  return 0;
#else
  size_t off = 0;
#ifdef __linux__
  while (off < len) {
    ssize_t n = getrandom(buf + off, len - off, 0);
    if (n > 0) {
      off += (size_t)n;
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && errno == ENOSYS) break;
    return errno ? errno : EIO;
  }
  if (off == len) return 0;
#endif
  int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return errno;
  while (off < len) {
    ssize_t n = read(fd, buf + off, len - off);
    if (n > 0) {
      off += (size_t)n;
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    int err = n < 0 ? errno : EIO;
    close(fd);
    return err;
  }
  close(fd);
  return 0;
#endif
}

static int generate_shm_name(char out[24]) {
  static const char hex[] = "0123456789abcdef";
  uint8_t rnd[10];
  int err = fill_random_bytes(rnd, sizeof rnd);
  if (err) return err;
  out[0] = '/';
  out[1] = 's';
  out[2] = '-';
  for (size_t i = 0; i < sizeof rnd; ++i) {
    out[3 + i * 2] = hex[(rnd[i] >> 4) & 0xfu];
    out[3 + i * 2 + 1] = hex[rnd[i] & 0xfu];
  }
  out[23] = '\0';
  return 0;
}

static void close_fd_quiet(int fd) {
  if (fd >= 0) {
    int saved = errno;
    close(fd);
    errno = saved;
  }
}

/* ---- Platform FFI entry points ---- */

stag_str_t stag_shm_error(int64_t code) {
  char buf[256];
  const char *msg = NULL;
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
  msg = strerror_r((int)code, buf, sizeof buf);
#else
  if (strerror_r((int)code, buf, sizeof buf) == 0) {
    msg = buf;
  }
#endif
  if (!msg || !msg[0]) msg = "POSIX shared memory error";
  return stag_str_new((const uint8_t *)msg, strlen(msg));
}

int64_t stag_shm_create(int64_t byte_len, int64_t *out_handle, stag_str_t *out_name) {
  if (byte_len <= 0) return EINVAL;
  if ((uint64_t)byte_len > (uint64_t)SIZE_MAX) return EINVAL;
  if ((int64_t)(off_t)byte_len != byte_len) return EINVAL;

  char name[24];
  int fd = -1;
  int err = 0;
  for (int attempt = 0; attempt < 32; ++attempt) {
    err = generate_shm_name(name);
    if (err) return err;
    do {
      fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, (mode_t)0600);
    } while (fd < 0 && errno == EINTR);
    if (fd >= 0) break;
    err = errno;
    if (err != EEXIST) return err;
  }
  if (fd < 0) return err ? err : EEXIST;

  int trc;
  do {
    trc = ftruncate(fd, (off_t)byte_len);
  } while (trc < 0 && errno == EINTR);
  if (trc < 0) {
    err = errno;
    close_fd_quiet(fd);
    (void)shm_unlink(name);
    return err;
  }

  void *base = mmap(NULL, (size_t)byte_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (base == MAP_FAILED) {
    err = errno;
    close_fd_quiet(fd);
    (void)shm_unlink(name);
    return err;
  }
  close_fd_quiet(fd);

  struct stag_shm_slab *slab = calloc(1, sizeof *slab);
  if (!slab) {
    (void)munmap(base, (size_t)byte_len);
    (void)shm_unlink(name);
    return ENOMEM;
  }
  slab->name = strdup(name);
  if (!slab->name) {
    free(slab);
    (void)munmap(base, (size_t)byte_len);
    (void)shm_unlink(name);
    return ENOMEM;
  }

  uint64_t reg_id = 0;
  err = register_creator_name(name, &reg_id);
  if (err) {
    free(slab->name);
    free(slab);
    (void)munmap(base, (size_t)byte_len);
    (void)shm_unlink(name);
    return err;
  }

  slab->base = (uint8_t *)base;
  slab->byte_len = (size_t)byte_len;
  slab->writable = 1;
  slab->is_creator = 1;
  slab->name_unlinked = 0;
  slab->registry_id = reg_id;

  *out_handle = (int64_t)(intptr_t)slab;
  *out_name = stag_str_new((const uint8_t *)name, strlen(name));
  return 0;
}

int64_t stag_shm_open(stag_str_t name, int64_t byte_len, int64_t writable, int64_t *out_handle) {
  if (byte_len <= 0) return EINVAL;
  if ((uint64_t)byte_len > (uint64_t)SIZE_MAX) return EINVAL;
  if ((int64_t)(off_t)byte_len != byte_len) return EINVAL;

  const uint8_t *raw = stag_str_data(name);
  size_t n = stag_str_len(name);
  if (n < 2 || n > 255 || raw[0] != '/') return EINVAL;
  if (memchr(raw, 0, n) != NULL) return EINVAL;
  if (memchr(raw + 1, '/', n - 1) != NULL) return EINVAL;
  if ((n == 2 && raw[1] == '.') ||
      (n == 3 && raw[1] == '.' && raw[2] == '.')) {
    return EINVAL;
  }

  char cname[256];
  memcpy(cname, raw, n);
  cname[n] = '\0';

  int oflag = writable ? O_RDWR : O_RDONLY;
  int fd;
  do {
    fd = shm_open(cname, oflag, 0);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) return errno;

  struct stat st;
  if (fstat(fd, &st) < 0) {
    int err = errno;
    close_fd_quiet(fd);
    return err;
  }
  if (st.st_size < (off_t)byte_len) {
    close_fd_quiet(fd);
    return EINVAL;
  }

  int prot = writable ? (PROT_READ | PROT_WRITE) : PROT_READ;
  void *base = mmap(NULL, (size_t)byte_len, prot, MAP_SHARED, fd, 0);
  if (base == MAP_FAILED) {
    int err = errno;
    close_fd_quiet(fd);
    return err;
  }
  close_fd_quiet(fd);

  struct stag_shm_slab *slab = calloc(1, sizeof *slab);
  if (!slab) {
    (void)munmap(base, (size_t)byte_len);
    return ENOMEM;
  }
  slab->base = (uint8_t *)base;
  slab->byte_len = (size_t)byte_len;
  slab->writable = writable ? 1 : 0;
  slab->is_creator = 0;
  slab->name_unlinked = 1;
  slab->name = NULL;
  slab->registry_id = 0;

  *out_handle = (int64_t)(intptr_t)slab;
  return 0;
}

int64_t stag_shm_unlink_name(int64_t handle) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  if (!s || !s->is_creator || s->name_unlinked) return 0;
  unregister_creator_name(s->registry_id);
  s->registry_id = 0;
  s->name_unlinked = 1;
  if (s->name && shm_unlink(s->name) < 0 && errno != ENOENT) {
    return errno;
  }
  return 0;
}

int64_t stag_shm_close(int64_t handle) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  if (!s) return 0;
  int err = 0;
  if (s->base && munmap(s->base, s->byte_len) < 0) {
    err = errno;
  }
  if (s->is_creator && !s->name_unlinked) {
    unregister_creator_name(s->registry_id);
    s->registry_id = 0;
    s->name_unlinked = 1;
    if (s->name && shm_unlink(s->name) < 0 && errno != ENOENT && !err) {
      err = errno;
    }
  }
  free(s->name);
  free(s);
  return err;
}
