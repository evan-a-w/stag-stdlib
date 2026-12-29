/* Standalone FFI harness for parallel/windows/parallel_win32.c. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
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
#include "parallel_win32.c"
#undef malloc
#undef calloc
#undef realloc

#include <assert.h>
#include <stdio.h>

struct test_str { size_t size; uint8_t data[]; };
static struct test_str *allocated[16384];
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

static int64_t spawn_self_worker_ex(const char *self_path,
                                    const char *extra_arg,
                                    const char *extra_val) {
  int64_t spec = parallel_buf_create(256);
  parallel_buf_write_u32le(spec, extra_arg ? 2 : 1);
  write_spec_field(spec, self_path);
  if (extra_arg) write_spec_field(spec, extra_arg);
  parallel_buf_write_u32le(spec, extra_val ? 3 : 2);
  write_spec_field(spec, "STAG_TEST_WORKER");
  write_spec_field(spec, "1");
  write_spec_field(spec, "STAG_PARALLEL_WORKER");
  write_spec_field(spec, "1");
  if (extra_val) {
    write_spec_field(spec, "STAG_EXTRA_TEST_VAR");
    write_spec_field(spec, extra_val);
  }
  int64_t wid = 0;
  int64_t rc = parallel_spawn_worker(spec, &wid);
  parallel_buf_free(spec);
  if (rc != 0) {
    Str em = parallel_error(rc);
    fprintf(stderr, "spawn_self_worker_ex failed: rc=%lld (%.*s)\n",
            (long long)rc, (int)stag_str_len(em), (const char *)stag_str_data(em));
  }
  assert(rc == 0 && wid > 0);
  return wid;
}

static int64_t spawn_self_worker(const char *self_path, const char *extra_val) {
  return spawn_self_worker_ex(self_path, NULL, extra_val);
}

static int run_worker(int argc, char **argv) {
  int64_t buf = parallel_buf_create(4096);
  for (;;) {
    int64_t rc = parallel_worker_ipc_read_buf(buf);
    if (rc == PARALLEL_MISSING) break;
    assert(rc == 0);
    int64_t len = parallel_buf_len(buf);
    struct parallel_buf *raw = (struct parallel_buf *)(intptr_t)buf;

    if (len == 6 && memcmp(raw->data, "CRASH7", 6) == 0) {
      ExitProcess(7);
    }
    if (len == 6 && memcmp(raw->data, "KILL42", 6) == 0) {
      TerminateProcess(GetCurrentProcess(), 42);
      ExitProcess(99);
    }
    if (len == 7 && memcmp(raw->data, "EXIT259", 7) == 0) {
      parallel_buf_clear(buf);
      parallel_buf_write_i64le(buf, parallel_pid());
      assert(parallel_worker_ipc_write_buf(buf) == 0);
      ExitProcess(STILL_ACTIVE); /* 259 */
    }
    if (len == 15 && memcmp(raw->data, "BIG_REPLY_BLOCK", 15) == 0) {
      /* Attempt to write a 256 KiB reply (> 64 KiB pipe buffer). When parent
         closes read_pipe without reading, WriteFile must wake up immediately
         with ERROR_BROKEN_PIPE so we exit with distinctive code 3 (not 1). */
      const size_t n = 256 * 1024;
      uint8_t *big = malloc(n);
      assert(big != NULL);
      memset(big, 0x5A, n);
      parallel_buf_clear(buf);
      parallel_buf_write_bytes(buf, stag_str_new(big, n));
      free(big);
      int64_t wrc = parallel_worker_ipc_write_buf(buf);
      ExitProcess(wrc != 0 ? 3 : 0);
    }
    if (len == 4 && memcmp(raw->data, "HANG", 4) == 0) {
      /* Reply with our PID, then hang ignoring EOF so parent must terminate us. */
      parallel_buf_clear(buf);
      parallel_buf_write_i64le(buf, parallel_pid());
      assert(parallel_worker_ipc_write_buf(buf) == 0);
      Sleep(60000);
      ExitProcess(0);
    }
    if (len == 14 && memcmp(raw->data, "CLOSE_REP_STAY", 14) == 0) {
      CloseHandle(g_worker_rep);
      g_worker_rep = INVALID_HANDLE_VALUE;
      Sleep(150);
      ExitProcess(0);
    }
    if (len == 13 && memcmp(raw->data, "SPAWN_SLEEPER", 13) == 0) {
      /* Spawn a grandchild with bInheritHandles=TRUE; because our IPC handles
         had HANDLE_FLAG_INHERIT cleared, grandchild must NOT hold rep pipe! */
      Str self_s = 0;
      assert(parallel_executable_path(&self_s) == 0);
      wchar_t *wself = NULL;
      size_t wlen = 0;
      assert(utf8_to_wide((const char *)stag_str_data(self_s),
                          stag_str_len(self_s), &wself, &wlen) == 0);
      wchar_t cmd[4096];
      int n = swprintf(cmd, sizeof(cmd) / sizeof(cmd[0]),
                       L"\"%ls\" --sleep-grandchild", wself);
      assert(n > 0);
      STARTUPINFOW si;
      memset(&si, 0, sizeof si);
      si.cb = sizeof si;
      PROCESS_INFORMATION pi;
      memset(&pi, 0, sizeof pi);
      BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, 0,
                               NULL, NULL, &si, &pi);
      if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
      }
      free(wself);
      ExitProcess(0);
    }
    if (len == 7 && memcmp(raw->data, "BIG_HDR", 7) == 0) {
      uint8_t hdr[4];
      parallel_write_u32le_raw(hdr, 0x20000000u);
      (void)write_handle_exact(g_worker_rep, hdr, 4);
      ExitProcess(0);
    }
    if (len == 3 && memcmp(raw->data, "PID", 3) == 0) {
      parallel_buf_clear(buf);
      parallel_buf_write_i64le(buf, parallel_pid());
    } else if (len == 3 && memcmp(raw->data, "ENV", 3) == 0) {
      Str v = 0;
      int64_t erc = parallel_env(mkstr("STAG_EXTRA_TEST_VAR"), &v);
      parallel_buf_clear(buf);
      if (erc == 0) parallel_buf_write_bytes(buf, v);
    } else if (len == 10 && memcmp(raw->data, "WORKER_ENV", 10) == 0) {
      Str v = 0;
      int64_t erc = parallel_env(mkstr("STAG_PARALLEL_WORKER"), &v);
      parallel_buf_clear(buf);
      if (erc == 0) parallel_buf_write_bytes(buf, v);
      else parallel_buf_write_bytes(buf, mkstr("<UNSET>"));
    } else if (len > 7 && memcmp(raw->data, "GETENV:", 7) == 0) {
      Str key = stag_str_new(raw->data + 7, (size_t)len - 7);
      Str v = 0;
      int64_t erc = parallel_env(key, &v);
      parallel_buf_clear(buf);
      if (erc == 0) {
        parallel_buf_write_u8(buf, 1);
        parallel_buf_write_bytes(buf, v);
      } else {
        parallel_buf_write_u8(buf, 0);
      }
    } else if (len == 4 && memcmp(raw->data, "ARG1", 4) == 0) {
      parallel_buf_clear(buf);
      if (argc >= 2) parallel_buf_write_bytes(buf, mkstr(argv[1]));
    } else if (len == 8 && memcmp(raw->data, "ALL_ARGS", 8) == 0) {
      parallel_buf_clear(buf);
      parallel_buf_write_u32le(buf, (int64_t)(argc - 1));
      for (int i = 1; i < argc; ++i) {
        size_t alen = strlen(argv[i]);
        parallel_buf_write_u32le(buf, (int64_t)alen);
        parallel_buf_write_bytes(buf, mkstr(argv[i]));
      }
    }
    if (parallel_worker_ipc_write_buf(buf) != 0) {
      parallel_buf_free(buf);
      return 1;
    }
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
  assert(parallel_buf_read_u8(b, 15) == 0xAC);
  assert(parallel_buf_read_u8(b, 16) == 0x02);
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

int main(int argc, char **argv) {
  if (argc >= 2 && strcmp(argv[1], "--sleep-grandchild") == 0) {
    Sleep(500);
    return 0;
  }
  {
    Str wv = 0;
    if (parallel_env(mkstr("STAG_TEST_WORKER"), &wv) == 0) {
      return run_worker(argc, argv);
    }
  }

  /* 0. Basic OS primitives */
  assert(parallel_cpu_count() >= 1);
  assert(parallel_pid() == (int64_t)GetCurrentProcessId());
  int64_t t0 = parallel_monotonic_ns();
  int64_t t1 = parallel_monotonic_ns();
  assert(t0 > 0 && t1 >= t0);

  Str self_str = 0;
  assert(parallel_executable_path(&self_str) == 0);
  char self_path[4096];
  assert(stag_str_len(self_str) > 0 && stag_str_len(self_str) < sizeof self_path);
  memcpy(self_path, stag_str_data(self_str), stag_str_len(self_str));
  self_path[stag_str_len(self_str)] = '\0';

  Str env_out = 0;
  assert(parallel_env(mkstr("PATH"), &env_out) == 0 && stag_str_len(env_out) > 0);
  assert(parallel_env(mkstr("path"), &env_out) == 0 && stag_str_len(env_out) > 0);
  assert(parallel_env(mkstr("STAG_DEFINITELY_UNSET_XYZ_999"), &env_out) == PARALLEL_MISSING);
  assert(parallel_env(mkstr(""), &env_out) == ERROR_INVALID_PARAMETER);
  assert(parallel_env(mkstr("BAD=KEY"), &env_out) == ERROR_INVALID_PARAMETER);

  Str err_msg = parallel_error(ERROR_FILE_NOT_FOUND);
  assert(stag_str_len(err_msg) > 0);
  assert(parallel_write_stderr(mkstr("")) == 0);

  test_buf_primitives();

  /* 1. Missing binary fails cleanly */
  {
    int64_t spec = parallel_buf_create(128);
    parallel_buf_write_u32le(spec, 1);
    write_spec_field(spec, "C:\\no\\such\\binary\\parallel-test-xyz.exe");
    parallel_buf_write_u32le(spec, 0);
    int64_t wid = 0;
    int64_t rc = parallel_spawn_worker(spec, &wid);
    parallel_buf_free(spec);
    assert(rc != 0);
  }

  int64_t tx = parallel_buf_create(4096);
  int64_t rx = parallel_buf_create(4096);
  int64_t ids = parallel_buf_create(64);
  int64_t out_id = 0, out_kind = 0, out_status = 0;

  /* 2. Multi-worker spawn + env + arg quoting + empty frame + >2 MiB round-trips */
  {
    const char *tricky_arg = "hello \"quoted\" path\\with\\trail\\";
    int64_t w1 = spawn_self_worker_ex(self_path, tricky_arg, "env_one");
    int64_t w2 = spawn_self_worker(self_path, "env_two");

    /* Extra env & STAG_PARALLEL_WORKER=1 check */
    parallel_buf_set_string(tx, mkstr("ENV"));
    assert(parallel_worker_send_buf(w1, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, w1);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == w1 && out_kind == 0);
    Str env_rep = parallel_buf_to_string(rx);
    assert(stag_str_len(env_rep) == 7 && memcmp(stag_str_data(env_rep), "env_one", 7) == 0);

    parallel_buf_set_string(tx, mkstr("WORKER_ENV"));
    assert(parallel_worker_send_buf(w1, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == w1 && out_kind == 0);
    Str wflag = parallel_buf_to_string(rx);
    assert(stag_str_len(wflag) == 1 && stag_str_data(wflag)[0] == '1');

    /* Command-line quoting round-trip */
    parallel_buf_set_string(tx, mkstr("ARG1"));
    assert(parallel_worker_send_buf(w1, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == w1 && out_kind == 0);
    Str arg_rep = parallel_buf_to_string(rx);
    assert(stag_str_len(arg_rep) == strlen(tricky_arg) &&
           memcmp(stag_str_data(arg_rep), tricky_arg, strlen(tricky_arg)) == 0);

    /* Empty frame */
    parallel_buf_clear(tx);
    assert(parallel_worker_send_buf(w2, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, w2);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == w2 && out_kind == 0 && parallel_buf_len(rx) == 0);

    /* Concurrent 2.5 MiB payloads across both workers (exercises multi-chunk
       overlapped writes, multi-chunk overlapped reads, and IOCP multiplexing) */
    const size_t big_len = 2621440; /* 2.5 MiB */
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
      assert(parallel_worker_recv_any_buf(ids, 15000, rx, &out_id, &out_kind, &out_status) == 0);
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

    /* 3. Zero-allocation steady-state proof: 200 warm round-trips with ZERO
       stag_str_new calls AND ZERO C heap allocations. */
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
    for (int i = 0; i < 200; i++) {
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
    assert(parallel_worker_recv_any_buf(ids, 0, rx, &out_id, &out_kind, &out_status) == PARALLEL_MISSING);

    /* 5. Huge timeout (INT64_MAX) does not signed-overflow */
    parallel_buf_set_string(tx, mkstr("huge-timeout-ok"));
    assert(parallel_worker_send_buf(w1, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, INT64_MAX, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == w1 && out_kind == 0);

    /* 6. Clean graceful close & reap + pid_alive verification */
    parallel_buf_set_string(tx, mkstr("PID"));
    assert(parallel_worker_send_buf(w2, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, w2);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    int64_t w2_pid = parallel_buf_read_i64le(rx, 0);
    assert(parallel_pid_alive(w2_pid) == 1);

    assert(parallel_worker_close(w1, &out_status) == 0 && out_status == 0);
    assert(parallel_worker_close(w2, &out_status) == 0 && out_status == 0);
    assert(parallel_pid_alive(w2_pid) == 0);
    /* Already-closed / unknown worker handle returns missing (-1 -> Ownership_lost) */
    assert(parallel_worker_close(w2, &out_status) == PARALLEL_MISSING);
  }
  printf("  [PASS] multi-worker, >2.5 MiB round-trip, zero-alloc steady-state, quoting, graceful close\n");

  /* 7. Worker crash / abrupt exit mid-request */
  {
    int64_t wc = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("CRASH7"));
    assert(parallel_worker_send_buf(wc, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wc);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == wc && out_kind == 1 && out_status == 7);
    /* Sending after death must return an error cleanly */
    parallel_buf_set_string(tx, mkstr("ping"));
    assert(parallel_worker_send_buf(wc, tx) != 0);
    assert(parallel_worker_close(wc, &out_status) == 0 && out_status == 7);

    int64_t wk = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("KILL42"));
    assert(parallel_worker_send_buf(wk, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wk);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == wk && out_kind == 1 && out_status == 42);
    assert(parallel_worker_close(wk, &out_status) == 0 && out_status == 42);
  }
  printf("  [PASS] worker crash / abrupt exit mid-request\n");

  /* 8. Worker closes reply handle early while still alive: no blocking or peer starvation! */
  {
    int64_t weof = spawn_self_worker(self_path, NULL);
    int64_t wpeer = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("CLOSE_REP_STAY"));
    assert(parallel_worker_send_buf(weof, tx) == 0);
    Sleep(30);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, weof);
    parallel_buf_write_i64le(ids, wpeer);
    int64_t poll_t0 = parallel_monotonic_ns();
    int64_t prc = parallel_worker_recv_any_buf(ids, 0, rx, &out_id, &out_kind, &out_status);
    int64_t poll_dt_ms = (parallel_monotonic_ns() - poll_t0) / 1000000;
    assert(prc == PARALLEL_MISSING && poll_dt_ms < 80);

    parallel_buf_set_string(tx, mkstr("peer-ok"));
    assert(parallel_worker_send_buf(wpeer, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == wpeer && out_kind == 0);
    Str peer_rep = parallel_buf_to_string(rx);
    assert(stag_str_len(peer_rep) == 7 && memcmp(stag_str_data(peer_rep), "peer-ok", 7) == 0);

    /* Once weof exits after 150ms, RegisterWaitForSingleObject wakes IOCP immediately */
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, weof);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == weof && out_kind == 1 && out_status == 0);
    assert(parallel_worker_close(weof, &out_status) == 0 && out_status == 0);
    assert(parallel_worker_close(wpeer, &out_status) == 0 && out_status == 0);
  }
  printf("  [PASS] early reply pipe close without blocking or peer starvation\n");

  /* 9. Grandchild inheritance isolation (HANDLE_FLAG_INHERIT cleared in worker) */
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
    assert(sp_dt_ms < 350);
    assert(parallel_worker_close(wsp, &out_status) == 0 && out_status == 0);
  }
  printf("  [PASS] grandchild handle isolation\n");

  /* 10. Oversized frame header (> 256 MiB) rejected immediately */
  {
    int64_t wbig = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("BIG_HDR"));
    assert(parallel_worker_send_buf(wbig, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wbig);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == ERROR_BAD_LENGTH);
    assert(parallel_worker_close(wbig, &out_status) == 0);
  }
  printf("  [PASS] oversized frame header rejection\n");

  /* 11. Hung/unresponsive worker forced termination + pid_alive before/after */
  {
    int64_t wh = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("HANG"));
    assert(parallel_worker_send_buf(wh, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wh);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == wh && out_kind == 0);
    int64_t hpid = parallel_buf_read_i64le(rx, 0);
    assert(parallel_pid_alive(hpid) == 1);

    int64_t ct0 = parallel_monotonic_ns();
    assert(parallel_worker_close(wh, &out_status) == 0 && out_status == 1);
    int64_t cdt_ms = (parallel_monotonic_ns() - ct0) / 1000000;
    assert(cdt_ms >= 1800 && cdt_ms < 6000);
    assert(parallel_pid_alive(hpid) == 0);

    /* pid_alive boundary rejections */
    assert(parallel_pid_alive(0) == 0);
    assert(parallel_pid_alive(-1) == 0);
    assert(parallel_pid_alive((int64_t)1 << 33) == 0);
    assert(parallel_pid_alive(parallel_pid()) == 1);
  }
  printf("  [PASS] hung worker forced termination + pid_alive\n");

  /* 12. Rapid spawn/send/retire/close stress loop (60 cycles) + handle leak check */
  {
    DWORD handles_before = 0, handles_after = 0;
    assert(GetProcessHandleCount(GetCurrentProcess(), &handles_before));
    for (int i = 0; i < 60; i++) {
      int64_t w = spawn_self_worker(self_path, NULL);
      if (i % 3 != 0) {
        parallel_buf_clear(tx);
        parallel_buf_write_i64le(tx, (int64_t)i);
        assert(parallel_worker_send_buf(w, tx) == 0);
        if (i % 3 == 1) {
          /* Receive reply then close */
          parallel_buf_clear(ids);
          parallel_buf_write_i64le(ids, w);
          assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
          assert(out_id == w && out_kind == 0 && parallel_buf_read_i64le(rx, 0) == (int64_t)i);
        }
        /* else (i % 3 == 2): close immediately while reply may be in-flight! */
      }
      /* else (i % 3 == 0): close immediately while read_ov is pending with zero sends! */
      assert(parallel_worker_close(w, &out_status) == 0);
      if (i % 3 == 2) {
        /* Reply may hit ERROR_BROKEN_PIPE when read_pipe closes before reply is written. */
        assert(out_status == 0 || out_status == 1);
      } else {
        assert(out_status == 0);
      }
    }
    assert(GetProcessHandleCount(GetCurrentProcess(), &handles_after));
    printf("  [INFO] handle count across 60 spawn/close cycles: before=%lu after=%lu\n",
           (unsigned long)handles_before, (unsigned long)handles_after);
    /* Allow at most +4 for OS threadpool lazy threads; 60 workers * 3+ handles would be +180 if leaking. */
    assert(handles_after <= handles_before + 4);
  }
  printf("  [PASS] 60-cycle rapid spawn/send/close stress + handle leak check\n");

  /* 13. Interleaved close while peer workers have replies in-flight + pipelined small writes */
  {
    int64_t ws[4];
    for (int i = 0; i < 4; i++) ws[i] = spawn_self_worker(self_path, NULL);
    for (int i = 0; i < 4; i++) {
      parallel_buf_clear(tx);
      parallel_buf_write_i64le(tx, (int64_t)(1000 + i));
      assert(parallel_worker_send_buf(ws[i], tx) == 0);
    }
    /* Close ws[1] while ws[0], ws[2], ws[3] replies are arriving on the same IOCP */
    assert(parallel_worker_close(ws[1], &out_status) == 0 &&
           (out_status == 0 || out_status == 1));
    int seen[4] = {0, 1, 0, 0};
    for (int k = 0; k < 3; k++) {
      parallel_buf_clear(ids);
      for (int i = 0; i < 4; i++) {
        if (!seen[i]) parallel_buf_write_i64le(ids, ws[i]);
      }
      assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
      assert(out_kind == 0 && parallel_buf_len(rx) == 8);
      int matched = 0;
      for (int i = 0; i < 4; i++) {
        if (!seen[i] && out_id == ws[i]) {
          assert(parallel_buf_read_i64le(rx, 0) == (int64_t)(1000 + i));
          seen[i] = 1;
          matched = 1;
          break;
        }
      }
      assert(matched);
    }
    /* Pipelined full-duplex saturation: 24 x 8 KiB (192 KiB > 64 KiB pipe buffer)
       sent before calling recv_any_buf forces real ERROR_IO_PENDING + q_frames
       draining on both req and rep pipes without deadlock. */
    const int pipe_frames = 24;
    const size_t frame_sz = 8192;
    uint8_t *scratch = malloc(frame_sz);
    assert(scratch != NULL);
    for (int i = 0; i < pipe_frames; i++) {
      parallel_write_u32le_raw(scratch, (uint32_t)(3000 + i));
      memset(scratch + 4, (uint8_t)((i * 29 + 5) & 0xff), frame_sz - 4);
      parallel_buf_clear(tx);
      parallel_buf_write_bytes(tx, stag_str_new(scratch, frame_sz));
      assert(parallel_worker_send_buf(ws[0], tx) == 0);
    }
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, ws[0]);
    for (int i = 0; i < pipe_frames; i++) {
      assert(parallel_worker_recv_any_buf(ids, 10000, rx, &out_id, &out_kind, &out_status) == 0);
      assert(out_id == ws[0] && out_kind == 0 && (size_t)parallel_buf_len(rx) == frame_sz);
      struct parallel_buf *raw = (struct parallel_buf *)(intptr_t)rx;
      assert(parallel_read_u32le_raw(raw->data) == (uint32_t)(3000 + i));
      uint8_t expect = (uint8_t)((i * 29 + 5) & 0xff);
      assert(raw->data[4] == expect && raw->data[frame_sz - 1] == expect);
    }
    free(scratch);
    assert(parallel_worker_close(ws[0], &out_status) == 0 && out_status == 0);
    assert(parallel_worker_close(ws[2], &out_status) == 0 && out_status == 0);
    assert(parallel_worker_close(ws[3], &out_status) == 0 && out_status == 0);
  }
  printf("  [PASS] interleaved close + 24x8KiB (192 KiB) full-duplex pipe saturation\n");

  /* 14. Regression [HIGH #1]: Closing a worker blocked writing a >64 KiB reply
     must close read_pipe BEFORE the 2000ms grace wait so worker exits cleanly
     with ERROR_BROKEN_PIPE (exit code 3) in << 500ms, not TerminateProcess(1). */
  {
    int64_t wb = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("BIG_REPLY_BLOCK"));
    assert(parallel_worker_send_buf(wb, tx) == 0);
    Sleep(40); /* Give worker time to block inside 256 KiB WriteFile */
    int64_t ct0 = parallel_monotonic_ns();
    assert(parallel_worker_close(wb, &out_status) == 0);
    int64_t cdt_ms = (parallel_monotonic_ns() - ct0) / 1000000;
    assert(cdt_ms < 500);
    assert(out_status == 3);
  }
  printf("  [PASS] close worker blocked writing 256 KiB reply (<500ms, exit=3)\n");

  /* 15. Regression [MEDIUM #6 + ci5 #11]: Command-line quoting (empty arg,
     tabs/newlines, embedded \" and trailing backslashes), case-insensitive env
     override, empty env value, invalid env keys, and no implicit STAG_PARALLEL_WORKER. */
  {
    /* Invalid env keys in spawn_worker must be rejected */
    const char *bad_keys[2] = {"", "A=B"};
    for (int i = 0; i < 2; i++) {
      int64_t spec = parallel_buf_create(128);
      parallel_buf_write_u32le(spec, 1);
      write_spec_field(spec, self_path);
      parallel_buf_write_u32le(spec, 1);
      write_spec_field(spec, bad_keys[i]);
      write_spec_field(spec, "val");
      int64_t wid = 0;
      assert(parallel_spawn_worker(spec, &wid) == ERROR_INVALID_PARAMETER);
      parallel_buf_free(spec);
    }

    /* Case-insensitive env override + empty env value + no implicit STAG_PARALLEL_WORKER */
    assert(SetEnvironmentVariableW(L"stag_ci_override_test", L"old_val"));
    assert(SetEnvironmentVariableW(L"STAG_PARALLEL_WORKER", NULL));
    const char *args_to_test[4] = {
      "",
      "tab\there\nline",
      "embed\\\"quote\\",
      "plain_arg"
    };
    int64_t spec = parallel_buf_create(512);
    parallel_buf_write_u32le(spec, 5);
    write_spec_field(spec, self_path);
    for (int i = 0; i < 4; i++) write_spec_field(spec, args_to_test[i]);
    parallel_buf_write_u32le(spec, 3);
    write_spec_field(spec, "STAG_TEST_WORKER");
    write_spec_field(spec, "1");
    write_spec_field(spec, "STAG_CI_OVERRIDE_TEST");
    write_spec_field(spec, "new_val");
    write_spec_field(spec, "STAG_EMPTY_TEST_VAR");
    write_spec_field(spec, "");
    int64_t we = 0;
    assert(parallel_spawn_worker(spec, &we) == 0 && we > 0);
    parallel_buf_free(spec);
    assert(SetEnvironmentVariableW(L"stag_ci_override_test", NULL));

    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, we);

    /* Verify ALL_ARGS round-trip */
    parallel_buf_set_string(tx, mkstr("ALL_ARGS"));
    assert(parallel_worker_send_buf(we, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == we && out_kind == 0);
    struct parallel_buf *raw = (struct parallel_buf *)(intptr_t)rx;
    struct parallel_cursor ac = {raw->data, raw->len};
    uint32_t got_argc = 0;
    assert(parallel_cursor_read_u32le(&ac, &got_argc) == 0 && got_argc == 4);
    for (int i = 0; i < 4; i++) {
      char *got_arg = NULL;
      assert(parallel_cursor_read_field(&ac, &got_arg) == 0);
      assert(strcmp(got_arg, args_to_test[i]) == 0);
      free(got_arg);
    }
    assert(ac.left == 0);

    /* Verify STAG_PARALLEL_WORKER was NOT implicitly injected */
    parallel_buf_set_string(tx, mkstr("WORKER_ENV"));
    assert(parallel_worker_send_buf(we, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    Str wenv = parallel_buf_to_string(rx);
    assert(stag_str_len(wenv) == 7 && memcmp(stag_str_data(wenv), "<UNSET>", 7) == 0);

    /* Verify case-insensitive env override */
    parallel_buf_set_string(tx, mkstr("GETENV:stag_ci_override_test"));
    assert(parallel_worker_send_buf(we, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(parallel_buf_read_u8(rx, 0) == 1);
    Str cival = parallel_buf_read_bytes(rx, 1, parallel_buf_len(rx) - 1);
    assert(stag_str_len(cival) == 7 && memcmp(stag_str_data(cival), "new_val", 7) == 0);

    /* Verify empty env value round-trip (Note: on Windows Win32,
       SetEnvironmentVariableW/CreateProcess empty value may be represented as
       "" or absent depending on CRT; check GetEnvironmentVariableW semantics) */
    parallel_buf_set_string(tx, mkstr("GETENV:STAG_EMPTY_TEST_VAR"));
    assert(parallel_worker_send_buf(we, tx) == 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(parallel_buf_read_u8(rx, 0) == 1 && parallel_buf_len(rx) == 1);

    assert(parallel_worker_close(we, &out_status) == 0 && out_status == 0);
  }
  printf("  [PASS] cmdline quoting, CI env override, empty env, invalid keys, no implicit worker env\n");

  /* 16. Regression [MEDIUM #6]: Non-inheritable STD_ERROR_HANDLE during spawn_worker */
  {
    HANDLE h_err = GetStdHandle(STD_ERROR_HANDLE);
    DWORD orig_flags = 0;
    int changed = 0;
    if (h_err != NULL && h_err != INVALID_HANDLE_VALUE &&
        GetHandleInformation(h_err, &orig_flags) &&
        (orig_flags & HANDLE_FLAG_INHERIT) != 0) {
      assert(SetHandleInformation(h_err, HANDLE_FLAG_INHERIT, 0));
      changed = 1;
    }
    int64_t wni = spawn_self_worker(self_path, NULL);
    if (changed) {
      assert(SetHandleInformation(h_err, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT));
    }
    parallel_buf_set_string(tx, mkstr("non-inherit-ok"));
    assert(parallel_worker_send_buf(wni, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, wni);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == wni && out_kind == 0 && parallel_buf_len(rx) == 14);
    assert(parallel_worker_close(wni, &out_status) == 0 && out_status == 0);
  }
  printf("  [PASS] spawn_worker with non-inheritable STD_ERROR_HANDLE\n");

  /* 17. Regression [MEDIUM #6]: Worker exiting with exit code 259 (STILL_ACTIVE) */
  {
    int64_t w259 = spawn_self_worker(self_path, NULL);
    parallel_buf_set_string(tx, mkstr("EXIT259"));
    assert(parallel_worker_send_buf(w259, tx) == 0);
    parallel_buf_clear(ids);
    parallel_buf_write_i64le(ids, w259);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == w259 && out_kind == 0);
    int64_t pid259 = parallel_buf_read_i64le(rx, 0);
    assert(parallel_worker_recv_any_buf(ids, 5000, rx, &out_id, &out_kind, &out_status) == 0);
    assert(out_id == w259 && out_kind == 1 && out_status == 259);
    assert(parallel_pid_alive(pid259) == 0);
    assert(parallel_worker_close(w259, &out_status) == 0 && out_status == 259);
  }
  printf("  [PASS] exit code 259 (STILL_ACTIVE) handled accurately by recv/pid_alive/close\n");

  parallel_buf_free(tx);
  parallel_buf_free(rx);
  parallel_buf_free(ids);
  for (size_t i = 0; i < used; i++) free(allocated[i]);

  printf("ALL WIN32 PARALLEL TESTS PASSED!\n");
  return 0;
}
