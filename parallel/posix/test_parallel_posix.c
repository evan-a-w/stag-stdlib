/* Standalone FFI harness for parallel/posix/parallel_posix.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdlib.h>

static size_t c_heap_allocs = 0;
static void *counted_malloc(size_t n) { c_heap_allocs++; return malloc(n); }
static void *counted_calloc(size_t nm, size_t sz) { c_heap_allocs++; return calloc(nm, sz); }
static void *counted_realloc(void *p, size_t n) { c_heap_allocs++; return realloc(p, n); }

#define malloc counted_malloc
#define calloc counted_calloc
#define realloc counted_realloc
#include "../os/parallel_buf.c"
#include "parallel_posix.c"
#undef malloc
#undef calloc
#undef realloc
#include <assert.h>
#include <stdio.h>

struct test_str { size_t size; uint8_t data[]; };
static struct test_str *allocated[8192];
static size_t used = 0;
static size_t alloc_count = 0;

Str stag_str_new(const uint8_t *p, size_t n) {
  struct test_str *b = malloc(sizeof *b + n + 1);
  assert(b && used < sizeof allocated / sizeof *allocated);
  allocated[used++] = b;
  alloc_count++;
  b->size = n;
  if (n) memcpy(b->data, p, n);
  b->data[n] = 0;
  return (uintptr_t)b;
}
const uint8_t *stag_str_data(Str s) { return ((struct test_str *)(uintptr_t)s)->data; }
size_t stag_str_len(Str s) { return ((struct test_str *)(uintptr_t)s)->size; }

static Str mkstr(const char *s) {
  return stag_str_new((const uint8_t *)s, strlen(s));
}

static void write_spec_field(int64_t spec, const char *s) {
  size_t n = strlen(s);
  parallel_buf_write_u32le(spec, (int64_t)n);
  parallel_buf_write_bytes(spec, mkstr(s));
}

static int64_t spawn_self_worker(const char *self_path, const char *extra_val) {
  int64_t spec = parallel_buf_create(256);
  parallel_buf_write_u32le(spec, 1);
  write_spec_field(spec, self_path);
  parallel_buf_write_u32le(spec, extra_val ? 2 : 1);
  write_spec_field(spec, "STAG_TEST_WORKER");
  write_spec_field(spec, "1");
  if (extra_val) {
    write_spec_field(spec, "STAG_EXTRA_TEST_VAR");
    write_spec_field(spec, extra_val);
  }
  int64_t wid = 0;
  int64_t rc = parallel_spawn_worker(spec, &wid);
  parallel_buf_free(spec);
  assert(rc == 0 && wid > 0);
  return wid;
}

static int run_worker(void) {
  int64_t buf = parallel_buf_create(4096);
  for (;;) {
    int64_t rc = parallel_worker_ipc_read_buf(buf);
    if (rc == -1) break;
    assert(rc == 0);
    int64_t len = parallel_buf_len(buf);
    struct parallel_buf *raw = (struct parallel_buf *)(intptr_t)buf;
    if (len == 6 && memcmp(raw->data, "CRASH7", 6) == 0) {
      _exit(7);
    }
    if (len == 6 && memcmp(raw->data, "KILLME", 6) == 0) {
      raise(SIGKILL);
      _exit(99);
    }
    if (len == 11 && memcmp(raw->data, "CLOSE4_STAY", 11) == 0) {
      close(4);
      struct timespec ts = {0, 150000000L};
      nanosleep(&ts, NULL);
      _exit(0);
    }
    if (len == 13 && memcmp(raw->data, "SPAWN_SLEEPER", 13) == 0) {
      pid_t child = -1;
      char *sargv[] = {"/bin/sleep", "0.4", NULL};
      char *senv[] = {NULL};
      (void)posix_spawn(&child, "/bin/sleep", NULL, NULL, sargv, senv);
      _exit(0);
    }
    if (len == 7 && memcmp(raw->data, "BIG_HDR", 7) == 0) {
      uint8_t hdr[4];
      parallel_write_u32le_raw(hdr, 0x20000000u);
      (void)write_fd_exact(4, hdr, 4);
      _exit(0);
    }
    if (len == 3 && memcmp(raw->data, "ENV", 3) == 0) {
      const char *v = getenv("STAG_EXTRA_TEST_VAR");
      parallel_buf_clear(buf);
      if (v) parallel_buf_write_bytes(buf, mkstr(v));
    }
    assert(parallel_worker_ipc_write_buf(buf) == 0);
  }
  parallel_buf_free(buf);
  return 0;
}

static void test_buf_primitives(void) {
  int64_t b = parallel_buf_create(8);
  assert(parallel_buf_len(b) == 0);
  parallel_buf_write_u8(b, 0xAB);
  parallel_buf_write_u16le(b, 0x1234);
  parallel_buf_write_u32le(b, 0xDEADBEEFLL);
  parallel_buf_write_i64le(b, -987654321012345LL);
  parallel_buf_write_uvarint(b, 300);
  parallel_buf_write_svarint(b, -12345);
  parallel_buf_write_bytes(b, mkstr("hello!"));
  assert(parallel_buf_read_u8(b, 0) == 0xAB);
  assert(parallel_buf_read_u16le(b, 1) == 0x1234);
  assert(parallel_buf_read_u32le(b, 3) == 0xDEADBEEFLL);
  assert(parallel_buf_read_i64le(b, 7) == -987654321012345LL);
  /* uvarint(300) = 0xAC 0x02 (2 bytes at offset 15..16) */
  assert(parallel_buf_read_u8(b, 15) == 0xAC);
  assert(parallel_buf_read_u8(b, 16) == 0x02);
  /* svarint(-12345): zigzag = 24689 = 0x6071 -> 3 bytes at 17..19 */
  Str s = parallel_buf_read_bytes(b, 20, 6);
  assert(stag_str_len(s) == 6 && memcmp(stag_str_data(s), "hello!", 6) == 0);

  parallel_buf_set_string(b, mkstr("xyz"));
  assert(parallel_buf_len(b) == 3);
  Str copy = parallel_buf_to_string(b);
  assert(stag_str_len(copy) == 3 && memcmp(stag_str_data(copy), "xyz", 3) == 0);
  parallel_buf_clear(b);
  assert(parallel_buf_len(b) == 0);
  parallel_buf_free(b);
}

int main(void) {
  if (getenv("STAG_TEST_WORKER")) return run_worker();

  /* Record initial SIGPIPE disposition to verify [MEDIUM #1]: zero global SIGPIPE mutation. */
  struct sigaction sigpipe_before;
  assert(sigaction(SIGPIPE, NULL, &sigpipe_before) == 0);

  assert(parallel_cpu_count() >= 1);
  assert(parallel_pid() == (int64_t)getpid());
  int64_t t0 = parallel_monotonic_ns();
  int64_t t1 = parallel_monotonic_ns();
  assert(t1 >= t0);

  Str self_str = 0;
  assert(parallel_executable_path(&self_str) == 0);
  char self_path[4096];
  assert(stag_str_len(self_str) < sizeof self_path);
  memcpy(self_path, stag_str_data(self_str), stag_str_len(self_str));
  self_path[stag_str_len(self_str)] = '\0';

  Str env_out = 0;
  assert(parallel_env(mkstr("PATH"), &env_out) == 0);
  assert(parallel_env(mkstr("STAG_DEFINITELY_UNSET_XYZ_999"), &env_out) == missing);

  test_buf_primitives();

  /* 1. Missing binary fails cleanly */
  {
    int64_t spec = parallel_buf_create(128);
    parallel_buf_write_u32le(spec, 1);
    write_spec_field(spec, "/no/such/binary/parallel-test-xyz");
    parallel_buf_write_u32le(spec, 0);
    int64_t wid = 0;
    int64_t rc = parallel_spawn_worker(spec, &wid);
    parallel_buf_free(spec);
    assert(rc == ENOENT);
  }

  /* 2. Spawn 2 workers with extra env, test env, empty frame, and 1.5 MiB concurrent round-trips */
  int64_t w1 = spawn_self_worker(self_path, "env_one");
  int64_t w2 = spawn_self_worker(self_path, "env_two");

  int64_t tx = parallel_buf_create(4096);
  int64_t rx = parallel_buf_create(4096);
  int64_t ids = parallel_buf_create(64);
  int64_t out_id = 0, out_kind = 0, out_status = 0;

  /* Env check */
  parallel_buf_set_string(tx, mkstr("ENV"));
  assert(parallel_worker_send_buf(w1, tx) == 0);
  parallel_buf_clear(ids);
  parallel_buf_write_i64le(ids, w1);
  assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
  assert(out_id == w1 && out_kind == 0);
  Str env_rep = parallel_buf_to_string(rx);
  assert(stag_str_len(env_rep) == 7 && memcmp(stag_str_data(env_rep), "env_one", 7) == 0);

  /* Empty frame check */
  parallel_buf_clear(tx);
  assert(parallel_worker_send_buf(w2, tx) == 0);
  parallel_buf_clear(ids);
  parallel_buf_write_i64le(ids, w2);
  assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
  assert(out_id == w2 && out_kind == 0 && parallel_buf_len(rx) == 0);

  /* Concurrent 1.5 MiB payloads across both workers (tests full-duplex non-blocking I/O) */
  const size_t big_len = 1500000;
  uint8_t *big1 = malloc(big_len);
  uint8_t *big2 = malloc(big_len);
  assert(big1 && big2);
  for (size_t i = 0; i < big_len; i++) {
    big1[i] = (uint8_t)((i * 31 + 7) & 0xff);
    big2[i] = (uint8_t)((i * 17 + 13) & 0xff);
  }
  parallel_buf_clear(tx);
  parallel_buf_write_bytes(tx, stag_str_new(big1, big_len));
  assert(parallel_worker_send_buf(w1, tx) == 0);
  parallel_buf_clear(tx);
  parallel_buf_write_bytes(tx, stag_str_new(big2, big_len));
  assert(parallel_worker_send_buf(w2, tx) == 0);

  int got1 = 0, got2 = 0;
  for (int k = 0; k < 2; k++) {
    parallel_buf_clear(ids);
    if (!got1) parallel_buf_write_i64le(ids, w1);
    if (!got2) parallel_buf_write_i64le(ids, w2);
    assert(parallel_worker_recv_any_buf(ids, 10000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_kind == 0 && (size_t)parallel_buf_len(rx) == big_len);
    struct parallel_buf *raw = (struct parallel_buf *)(intptr_t)rx;
    if (out_id == w1) {
      assert(memcmp(raw->data, big1, big_len) == 0);
      got1 = 1;
    } else {
      assert(out_id == w2);
      assert(memcmp(raw->data, big2, big_len) == 0);
      got2 = 1;
    }
  }
  free(big1);
  free(big2);

  /* 3. Zero-allocation steady-state proof: 500 warm round-trips with ZERO stag_str_new
     calls AND ZERO C heap allocations (malloc/calloc/realloc). */
  parallel_buf_clear(ids);
  parallel_buf_write_i64le(ids, w1);
  for (int i = 0; i < 20; i++) {
    parallel_buf_clear(tx);
    parallel_buf_write_i64le(tx, (int64_t)i);
    assert(parallel_worker_send_buf(w1, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_kind == 0 && parallel_buf_read_i64le(rx, 0) == (int64_t)i);
  }
  size_t allocs_before = alloc_count;
  size_t heap_before = c_heap_allocs;
  for (int i = 0; i < 500; i++) {
    parallel_buf_clear(tx);
    parallel_buf_write_i64le(tx, (int64_t)(i * 7 + 3));
    assert(parallel_worker_send_buf(w1, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == w1 && out_kind == 0);
    assert(parallel_buf_len(rx) == 8 && parallel_buf_read_i64le(rx, 0) == (int64_t)(i * 7 + 3));
  }
  assert(alloc_count == allocs_before);
  assert(c_heap_allocs == heap_before);

  /* 4. Non-blocking poll (timeout 0) returns -1 when idle */
  assert(parallel_worker_recv_any_buf(ids, 0, rx, &out_id, &out_kind, &out_status) == -1);

  /* 5. Clean close & reap */
  assert(parallel_worker_close(w1, &out_status) == 0 && out_status == 0);
  assert(parallel_worker_close(w2, &out_status) == 0 && out_status == 0);

  /* 6. Worker crash (exit 7) + EPIPE without SIGPIPE death */
  {
    int64_t wc = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("CRASH7"));
    assert(parallel_worker_send_buf(wc, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wc);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == wc && out_kind == 1 && out_status == 7);
    /* Sending after death must return EPIPE (not kill parent via SIGPIPE) */
    parallel_buf_set_string(tx, mkstr("ping"));
    int64_t send_rc = parallel_worker_send_buf(wc, tx);
    assert(send_rc != 0);
    assert(parallel_worker_close(wc, &out_status) == 0 && out_status == 7);
  }

  /* 7. Worker SIGKILL detection */
  {
    int64_t wk = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("KILLME"));
    assert(parallel_worker_send_buf(wk, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wk);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == wk && out_kind == 1 && out_status == -SIGKILL);
    assert(parallel_worker_close(wk, &out_status) == 0 && out_status == -SIGKILL);
  }

  /* 8. Regression [HIGH #5a]: Worker closes fd 4 early while still alive must NOT block
     recv_any(..., 0) or starve peer workers! */
  {
    int64_t weof = spawn_self_worker(self_path, NULL);
    int64_t wpeer = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("CLOSE4_STAY"));
    assert(parallel_worker_send_buf(weof, tx) == 0);
    /* Give weof a brief moment to close fd 4 while still sleeping 150ms. */
    struct timespec brief = {0, 30000000L};
    nanosleep(&brief, NULL);
    /* Non-blocking poll must return immediately (missing = -1), NOT block on waitpid! */
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, weof);
    parallel_buf_write_i64le(ids, wpeer);
    int64_t poll_t0 = parallel_monotonic_ns();
    int64_t prc = parallel_worker_recv_any_buf(ids, 0, rx, &out_id, &out_kind, &out_status);
    int64_t poll_dt_ms = (parallel_monotonic_ns() - poll_t0) / 1000000;
    assert(prc == missing && poll_dt_ms < 80);
    /* Peer worker must still deliver its reply immediately without being starved by weof. */
    parallel_buf_set_string(tx, mkstr("peer-ok"));
    assert(parallel_worker_send_buf(wpeer, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == wpeer && out_kind == 0);
    Str peer_rep = parallel_buf_to_string(rx);
    assert(stag_str_len(peer_rep) == 7 && memcmp(stag_str_data(peer_rep), "peer-ok", 7) == 0);
    /* Once weof exits after 150ms, recv_any reports its clean exit. */
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, weof);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == weof && out_kind == 1 && out_status == 0);
    assert(parallel_worker_close(weof, &out_status) == 0 && out_status == 0);
    assert(parallel_worker_close(wpeer, &out_status) == 0 && out_status == 0);
  }

  /* 9. Regression [HIGH #5b]: FD_CLOEXEC on worker fds 3 & 4 prevents spawned child
     processes from holding fd 4 open and delaying EOF. */
  {
    int64_t wsp = spawn_self_worker(self_path, NULL);
    int64_t sp_t0 = parallel_monotonic_ns();
    parallel_buf_set_string(tx, mkstr("SPAWN_SLEEPER"));
    assert(parallel_worker_send_buf(wsp, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wsp);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    int64_t sp_dt_ms = (parallel_monotonic_ns() - sp_t0) / 1000000;
    assert(out_id == wsp && out_kind == 1 && out_status == 0);
    /* Grandchild sleeps 400ms; with FD_CLOEXEC parent observes EOF+exit well under 250ms. */
    assert(sp_dt_ms < 250);
    assert(parallel_worker_close(wsp, &out_status) == 0 && out_status == 0);
  }

  /* 10. Regression [MEDIUM #2]: Oversized frame header (> 256 MiB) rejected immediately. */
  {
    int64_t wbig = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("BIG_HDR"));
    assert(parallel_worker_send_buf(wbig, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wbig);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == EMSGSIZE);
    assert(parallel_worker_close(wbig, &out_status) == 0);
  }

  /* 11. Regression [MEDIUM #4]: Huge timeout (INT64_MAX) does not signed-overflow. */
  {
    int64_t wh = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("huge-timeout-ok"));
    assert(parallel_worker_send_buf(wh, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wh);
    assert(parallel_worker_recv_any_buf(ids, INT64_MAX, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == wh && out_kind == 0);
    assert(parallel_worker_close(wh, &out_status) == 0 && out_status == 0);
    /* Already-closed / unknown worker handle returns missing (-1 -> Ownership_lost). */
    assert(parallel_worker_close(wh, &out_status) == -1);
  }

  /* 12. Regression [MEDIUM #1]: Verify process-wide SIGPIPE handler was NEVER mutated. */
  {
    struct sigaction sigpipe_after;
    assert(sigaction(SIGPIPE, NULL, &sigpipe_after) == 0);
    assert(sigpipe_after.sa_handler == sigpipe_before.sa_handler);
  }

  /* 13. Regression [LOW]: parallel_pid_alive rejects pid <= 0 and pid > INT32_MAX
     (preventing 4294967296 from narrowing to pid_t 0 and probing the process group). */
  {
    assert(parallel_pid_alive(0) == 0);
    assert(parallel_pid_alive(-1) == 0);
    assert(parallel_pid_alive((int64_t)1 << 32) == 0);
    assert(parallel_pid_alive((int64_t)INT32_MAX + 1) == 0);
    assert(parallel_pid_alive(parallel_pid()) == 1);
  }

  parallel_buf_free(tx);
  parallel_buf_free(rx);
  parallel_buf_free(ids);

  /* 14. Verify zero un-reaped zombie children */
  assert(waitpid(-1, NULL, WNOHANG) < 0 && errno == ECHILD);

  for (size_t i = 0; i < used; i++) free(allocated[i]);
  return 0;
}
