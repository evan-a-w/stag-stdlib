#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <time.h>

int64_t stag_monotonic_ms(void) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
  return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <stdbool.h>

/* Scratch space is confined to a single poll/read/write turn. No Stag
   value or pointer is retained across calls. */
static _Thread_local struct pollfd *fds;
static _Thread_local int capacity;
static _Thread_local unsigned char bytes[16384];

int stag_poll_reserve(int count) {
  if (count <= capacity) return 0;
  struct pollfd *buf = calloc((size_t)count, sizeof(*buf));
  if (!buf) return -1;
  free(fds);
  fds = buf;
  capacity = count;
  return 0;
}

void stag_poll_set(int i, int fd, bool writing) {
  if (i >= 0 && i < capacity)
    fds[i] = (struct pollfd){fd, writing ? POLLOUT : POLLIN, 0};
}

int stag_poll_wait(int count, int delay) {
  if (count < 0 || count > capacity) return -1;
  int rc = poll(fds, (nfds_t)count, delay);
  return rc < 0 && errno == EINTR ? 0 : rc;
}

bool stag_poll_ready(int i) {
  return i >= 0 && i < capacity && fds[i].revents != 0;
}

static int configure(int fd) {
  if (fd < 0) return -1;
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
      fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
    close(fd);
    return -1;
  }
#ifdef SO_NOSIGPIPE
  int yes = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes)) {
    close(fd);
    return -1;
  }
#endif
  return fd;
}

static bool address(const char *host, int port, struct sockaddr_in *addr) {
  if (port < 0 || port > 65535) return false;
  *addr = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(port)};
  return inet_pton(AF_INET, host, &addr->sin_addr) == 1;
}

int stag_tcp_listen(const char *host, int port) {
  struct sockaddr_in addr;
  if (!address(host, port, &addr)) return -1;
  int fd = configure(socket(AF_INET, SOCK_STREAM, 0));
  if (fd < 0) return -1;
  int yes = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) ||
      bind(fd, (struct sockaddr *)&addr, sizeof addr) || listen(fd, 128)) {
    close(fd);
    return -1;
  }
  return fd;
}

int stag_tcp_port(int fd) {
  struct sockaddr_in addr;
  socklen_t n = sizeof addr;
  return getsockname(fd, (struct sockaddr *)&addr, &n) ? -1 : ntohs(addr.sin_port);
}

int stag_tcp_connect(const char *host, int port) {
  struct sockaddr_in addr;
  if (!address(host, port, &addr)) return -1;
  int fd = configure(socket(AF_INET, SOCK_STREAM, 0));
  if (fd < 0) return -1;
  if (connect(fd, (struct sockaddr *)&addr, sizeof addr) && errno != EINPROGRESS) {
    close(fd);
    return -1;
  }
  return fd;
}

bool stag_tcp_connected(int fd) {
  int error;
  socklen_t n = sizeof error;
  return !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &n) && error == 0;
}

static int io_result(int n) {
  if (n >= 0) return n;
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? -2 : -1;
}

int stag_tcp_accept(int fd) {
  int peer = accept(fd, NULL, NULL);
  return peer < 0 ? io_result(peer) : configure(peer);
}

int stag_tcp_read(int fd) {
  return io_result((int)recv(fd, bytes, sizeof bytes, 0));
}

int stag_io_size(void) { return (int)sizeof bytes; }
int stag_io_get(int i) { return i >= 0 && i < stag_io_size() ? bytes[i] : -1; }
void stag_io_put(int i, int byte) {
  if (i >= 0 && i < stag_io_size()) bytes[i] = (unsigned char)byte;
}

int stag_tcp_write(int fd, int n) {
  if (n < 0 || n > stag_io_size()) return -1;
#ifdef MSG_NOSIGNAL
  return io_result((int)send(fd, bytes, (size_t)n, MSG_NOSIGNAL));
#else
  return io_result((int)send(fd, bytes, (size_t)n, 0));
#endif
}

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/stat.h>

/* Regular files can block even after poll(). A bounded set of workers
   transfers bytes over socket pairs. The task owns the non-blocking end.
   A trailing status byte distinguishes a complete read from a failed one. */
static atomic_int jobs;
struct file_job {
  char *path;
  int64_t length;
  int peer;
};

static bool send_all(int fd, const unsigned char *data, size_t n) {
  while (n) {
#ifdef MSG_NOSIGNAL
    ssize_t sent = send(fd, data, n, MSG_NOSIGNAL);
#else
    ssize_t sent = send(fd, data, n, 0);
#endif
    if (sent < 0 && errno == EINTR) continue;
    if (sent <= 0) return false;
    data += sent;
    n -= (size_t)sent;
  }
  return true;
}

static bool copy_file(struct file_job *job) {
  int fd = open(job->path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) return false;
  struct stat info;
  bool ok = fstat(fd, &info) == 0 && S_ISREG(info.st_mode);
  unsigned char buf[16384];
  while (ok) {
    ssize_t n = read(fd, buf, sizeof buf);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) { ok = n == 0; break; }
    ok = send_all(job->peer, buf, (size_t)n);
  }
  close(fd);
  return ok;
}

static bool create_file(struct file_job *job) {
  const char suffix[] = ".XXXXXX";
  size_t len = strlen(job->path);
  char *temp = malloc(len + sizeof suffix);
  if (!temp) return false;
  memcpy(temp, job->path, len);
  memcpy(temp + len, suffix, sizeof suffix);
  int fd = mkstemp(temp);
  if (fd < 0) { free(temp); return false; }
  (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
  int64_t remaining = job->length;
  unsigned char buf[16384];
  while (remaining > 0) {
    size_t count = remaining < (int64_t)sizeof buf ? (size_t)remaining : sizeof buf;
    ssize_t n = recv(job->peer, buf, count, 0);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    ssize_t pos = 0;
    while (pos < n) {
      ssize_t k = write(fd, buf + pos, (size_t)(n - pos));
      if (k < 0 && errno == EINTR) continue;
      if (k <= 0) break;
      pos += k;
    }
    if (pos != n) break;
    remaining -= n;
  }
  bool ok = close(fd) == 0 && remaining == 0 && link(temp, job->path) == 0;
  unlink(temp);
  free(temp);
  return ok;
}

static void *file_worker(void *arg) {
  struct file_job *job = arg;
  unsigned char status = (job->length < 0 ? copy_file(job) : create_file(job)) ? 0 : 1;
  send_all(job->peer, &status, 1);
  close(job->peer);
  free(job->path);
  free(job);
  atomic_fetch_sub(&jobs, 1);
  return NULL;
}

int stag_file_start(const char *path, int64_t length) {
  if (atomic_fetch_add(&jobs, 1) >= 16) {
    atomic_fetch_sub(&jobs, 1);
    return -1;
  }
  struct file_job *job = calloc(1, sizeof *job);
  int pair[2] = {-1, -1};
  if (!job || !(job->path = strdup(path)) ||
      socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) goto failed;
  pair[0] = configure(pair[0]);
  if (pair[0] < 0 || fcntl(pair[1], F_SETFD, FD_CLOEXEC) < 0) goto failed;
#ifdef SO_NOSIGPIPE
  int yes = 1;
  if (setsockopt(pair[1], SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes)) goto failed;
#endif
  job->peer = pair[1];
  job->length = length;
  pthread_t thread;
  if (pthread_create(&thread, NULL, file_worker, job)) goto failed;
  pthread_detach(thread);
  return pair[0];

failed:
  if (pair[0] >= 0) close(pair[0]);
  if (pair[1] >= 0) close(pair[1]);
  if (job) free(job->path);
  free(job);
  atomic_fetch_sub(&jobs, 1);
  return -1;
}
