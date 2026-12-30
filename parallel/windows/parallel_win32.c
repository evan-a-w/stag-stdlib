#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "../os/parallel_buf.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef stag_str_t Str;

enum {
  missing = PARALLEL_MISSING,
  deadline_expired = -1,
  max_ipc_frame = PARALLEL_MAX_IPC_FRAME,
  ipc_pipe_buf_size = 65536,
  ipc_small_coalesce = 4092,
  ipc_write_chunk = 65536,
  ipc_read_chunk = 1024 * 1024
};

static DWORD crt_err_to_win32(int err) {
  if (err == 0) return 0;
  if (err == ENOMEM) return ERROR_NOT_ENOUGH_MEMORY;
  if (err == EINVAL) return ERROR_INVALID_PARAMETER;
  return ERROR_GEN_FAILURE;
}

static void close_handle(HANDLE *h) {
  if (*h != NULL && *h != INVALID_HANDLE_VALUE) {
    CloseHandle(*h);
    *h = INVALID_HANDLE_VALUE;
  }
}

/* ---- UTF-8 <-> UTF-16 conversion helpers ---- */

static DWORD utf8_to_wide(const char *src, size_t src_len,
                          wchar_t **out_w, size_t *out_len) {
  if (src_len > 0 && memchr(src, 0, src_len)) return ERROR_INVALID_PARAMETER;
  if (src_len > (size_t)INT_MAX) return ERROR_INVALID_PARAMETER;
  if (src_len == 0) {
    wchar_t *w = malloc(sizeof(wchar_t));
    if (!w) return ERROR_NOT_ENOUGH_MEMORY;
    w[0] = L'\0';
    *out_w = w;
    if (out_len) *out_len = 0;
    return 0;
  }
  int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                 src, (int)src_len, NULL, 0);
  if (need <= 0) return GetLastError();
  wchar_t *w = malloc(((size_t)need + 1) * sizeof(wchar_t));
  if (!w) return ERROR_NOT_ENOUGH_MEMORY;
  int got = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                src, (int)src_len, w, need);
  if (got <= 0) {
    DWORD err = GetLastError();
    free(w);
    return err;
  }
  w[got] = L'\0';
  *out_w = w;
  if (out_len) *out_len = (size_t)got;
  return 0;
}

static DWORD wide_to_utf8(const wchar_t *src, size_t src_len,
                          char **out_u8, size_t *out_len) {
  if (src_len > (size_t)INT_MAX) return ERROR_INVALID_PARAMETER;
  if (src_len == 0) {
    char *s = malloc(1);
    if (!s) return ERROR_NOT_ENOUGH_MEMORY;
    s[0] = '\0';
    *out_u8 = s;
    if (out_len) *out_len = 0;
    return 0;
  }
  int need = WideCharToMultiByte(CP_UTF8, 0, src, (int)src_len,
                                 NULL, 0, NULL, NULL);
  if (need <= 0) return GetLastError();
  char *s = malloc((size_t)need + 1);
  if (!s) return ERROR_NOT_ENOUGH_MEMORY;
  int got = WideCharToMultiByte(CP_UTF8, 0, src, (int)src_len,
                                s, need, NULL, NULL);
  if (got <= 0) {
    DWORD err = GetLastError();
    free(s);
    return err;
  }
  s[got] = '\0';
  *out_u8 = s;
  if (out_len) *out_len = (size_t)got;
  return 0;
}

/* ---- OS primitives ---- */

Str parallel_error(int64_t status) {
  DWORD code = (DWORD)status;
  LPWSTR wmsg = NULL;
  DWORD n = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      NULL, code, 0, (LPWSTR)&wmsg, 0, NULL);
  if (n > 0 && wmsg) {
    while (n > 0 && (wmsg[n - 1] == L'\r' || wmsg[n - 1] == L'\n' ||
                     wmsg[n - 1] == L' ')) {
      --n;
    }
    char *u8 = NULL;
    size_t u8_len = 0;
    DWORD cerr = wide_to_utf8(wmsg, (size_t)n, &u8, &u8_len);
    LocalFree(wmsg);
    if (cerr == 0 && u8) {
      Str res = stag_str_new((const uint8_t *)u8, u8_len);
      free(u8);
      return res;
    }
    free(u8);
  }
  char fallback[64];
  int flen = snprintf(fallback, sizeof fallback, "Win32 error %lu",
                      (unsigned long)code);
  if (flen < 0) return stag_str_new((const uint8_t *)"Win32 error", 11);
  return stag_str_new((const uint8_t *)fallback, (size_t)flen);
}

int64_t parallel_cpu_count(void) {
  DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  if (n == 0) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    n = si.dwNumberOfProcessors;
  }
  return n >= 1 ? (int64_t)n : 1;
}

int64_t parallel_pid(void) {
  return (int64_t)GetCurrentProcessId();
}

int64_t parallel_pid_alive(int64_t pid) {
  if (pid <= 0 || pid > (int64_t)UINT32_MAX) return 0;
  DWORD dpid = (DWORD)pid;
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                         FALSE, dpid);
  if (h) {
    DWORD wr = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return wr == WAIT_TIMEOUT ? 1 : 0;
  }
  if (GetLastError() == ERROR_ACCESS_DENIED) {
    h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, dpid);
    if (h) {
      DWORD code = 0;
      BOOL ok = GetExitCodeProcess(h, &code);
      CloseHandle(h);
      return (ok && code == STILL_ACTIVE) ? 1 : 0;
    }
    return GetLastError() == ERROR_ACCESS_DENIED ? 1 : 0;
  }
  return 0;
}

static INIT_ONCE g_qpc_once = INIT_ONCE_STATIC_INIT;
static LARGE_INTEGER g_qpc_freq = {0};

static BOOL CALLBACK init_qpc_freq_cb(PINIT_ONCE once, PVOID param,
                                      PVOID *ctx) {
  (void)once;
  (void)param;
  (void)ctx;
  return QueryPerformanceFrequency(&g_qpc_freq) && g_qpc_freq.QuadPart > 0;
}

static int64_t qpc_to_ns(LONGLONG ticks, LONGLONG freq) {
  int64_t sec = ticks / freq;
  int64_t rem = ticks % freq;
  return sec * INT64_C(1000000000) + (rem * INT64_C(1000000000)) / freq;
}

int64_t parallel_monotonic_ns(void) {
  if (!InitOnceExecuteOnce(&g_qpc_once, init_qpc_freq_cb, NULL, NULL)) {
    return -1;
  }
  LARGE_INTEGER now;
  if (!QueryPerformanceCounter(&now)) return -1;
  return qpc_to_ns(now.QuadPart, g_qpc_freq.QuadPart);
}

int64_t parallel_env(Str key, Str *out) {
  size_t klen = stag_str_len(key);
  if (klen == 0) return ERROR_INVALID_PARAMETER;
  wchar_t *wname = NULL;
  size_t wlen = 0;
  DWORD err = utf8_to_wide((const char *)stag_str_data(key), klen,
                           &wname, &wlen);
  if (err) return (int64_t)err;
  if (wlen == 0 || wcschr(wname, L'=') != NULL) {
    free(wname);
    return ERROR_INVALID_PARAMETER;
  }
  SetLastError(0);
  DWORD need = GetEnvironmentVariableW(wname, NULL, 0);
  if (need == 0) {
    DWORD le = GetLastError();
    free(wname);
    if (le == ERROR_ENVVAR_NOT_FOUND) return missing;
    if (le == 0) {
      *out = stag_str_new((const uint8_t *)"", 0);
      return 0;
    }
    return (int64_t)le;
  }
  wchar_t *wbuf = NULL;
  DWORD got = 0;
  for (;;) {
    wchar_t *grown = realloc(wbuf, (size_t)need * sizeof(wchar_t));
    if (!grown) {
      free(wbuf);
      free(wname);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    wbuf = grown;
    SetLastError(0);
    got = GetEnvironmentVariableW(wname, wbuf, need);
    if (got == 0) {
      DWORD le = GetLastError();
      free(wbuf);
      free(wname);
      if (le == ERROR_ENVVAR_NOT_FOUND) return missing;
      if (le == 0) {
        *out = stag_str_new((const uint8_t *)"", 0);
        return 0;
      }
      return (int64_t)le;
    }
    if (got < need) break;
    need = got;
  }
  free(wname);
  char *u8 = NULL;
  size_t u8_len = 0;
  err = wide_to_utf8(wbuf, (size_t)got, &u8, &u8_len);
  free(wbuf);
  if (err) return (int64_t)err;
  *out = stag_str_new((const uint8_t *)u8, u8_len);
  free(u8);
  return 0;
}

static DWORD write_handle_exact(HANDLE h, const uint8_t *buf, size_t n) {
  size_t sent = 0;
  while (sent < n) {
    size_t rem = n - sent;
    DWORD chunk = rem > (size_t)ipc_read_chunk ? (DWORD)ipc_read_chunk
                                               : (DWORD)rem;
    DWORD written = 0;
    if (!WriteFile(h, buf + sent, chunk, &written, NULL)) {
      return GetLastError();
    }
    if (written == 0) return ERROR_BROKEN_PIPE;
    sent += (size_t)written;
  }
  return 0;
}

static DWORD read_handle_exact(HANDLE h, uint8_t *buf, size_t n,
                               int *eof_at_start) {
  size_t got = 0;
  while (got < n) {
    size_t rem = n - got;
    DWORD chunk = rem > (size_t)ipc_read_chunk ? (DWORD)ipc_read_chunk
                                               : (DWORD)rem;
    DWORD nread = 0;
    BOOL ok = ReadFile(h, buf + got, chunk, &nread, NULL);
    if (ok && nread > 0) {
      got += (size_t)nread;
      continue;
    }
    DWORD le = ok ? 0 : GetLastError();
    if ((ok && nread == 0) || le == ERROR_BROKEN_PIPE ||
        le == ERROR_PIPE_NOT_CONNECTED) {
      if (got == 0 && eof_at_start) {
        *eof_at_start = 1;
        return 0;
      }
      return ERROR_BROKEN_PIPE;
    }
    return le ? le : ERROR_READ_FAULT;
  }
  return 0;
}

int64_t parallel_write_stderr(Str data) {
  size_t n = stag_str_len(data);
  if (n == 0) return 0;
  HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
  if (h == NULL || h == INVALID_HANDLE_VALUE) return ERROR_INVALID_HANDLE;
  return (int64_t)write_handle_exact(h, stag_str_data(data), n);
}

int64_t parallel_executable_path(Str *out) {
  DWORD cap = 260;
  for (;;) {
    wchar_t *wbuf = malloc((size_t)cap * sizeof(wchar_t));
    if (!wbuf) return ERROR_NOT_ENOUGH_MEMORY;
    SetLastError(0);
    DWORD len = GetModuleFileNameW(NULL, wbuf, cap);
    DWORD le = GetLastError();
    if (len == 0) {
      free(wbuf);
      return (int64_t)(le ? le : ERROR_GEN_FAILURE);
    }
    if (len < cap && le != ERROR_INSUFFICIENT_BUFFER) {
      char *u8 = NULL;
      size_t u8_len = 0;
      DWORD err = wide_to_utf8(wbuf, (size_t)len, &u8, &u8_len);
      free(wbuf);
      if (err) return (int64_t)err;
      *out = stag_str_new((const uint8_t *)u8, u8_len);
      free(u8);
      return 0;
    }
    free(wbuf);
    if (cap >= 65536) return ERROR_BUFFER_OVERFLOW;
    cap *= 2;
  }
}

/* ---- Deadline helper ---- */

struct win_deadline {
  LONGLONG start_ticks;
  LONGLONG freq;
  int64_t timeout_ms;
};

static DWORD deadline_init(struct win_deadline *d, int64_t timeout_ms) {
  if (!InitOnceExecuteOnce(&g_qpc_once, init_qpc_freq_cb, NULL, NULL)) {
    return ERROR_GEN_FAILURE;
  }
  LARGE_INTEGER now;
  if (!QueryPerformanceCounter(&now)) return GetLastError();
  d->start_ticks = now.QuadPart;
  d->freq = g_qpc_freq.QuadPart;
  d->timeout_ms = timeout_ms;
  return 0;
}

static int deadline_remaining_ms(const struct win_deadline *d, DWORD *out_ms) {
  LARGE_INTEGER now;
  if (!QueryPerformanceCounter(&now)) {
    *out_ms = 0;
    return deadline_expired;
  }
  LONGLONG delta = now.QuadPart - d->start_ticks;
  if (delta < 0) delta = 0;
  const int64_t max_ms = INT64_MAX / INT64_C(1000000);
  int64_t limit_ns = (d->timeout_ms > max_ms ? max_ms : d->timeout_ms)
                     * INT64_C(1000000);
  int64_t elapsed_ns = qpc_to_ns(delta, d->freq);
  int64_t left_ns = limit_ns - elapsed_ns;
  if (left_ns <= 0) {
    *out_ms = 0;
    return deadline_expired;
  }
  int64_t ms = left_ns / INT64_C(1000000) +
               (left_ns % INT64_C(1000000) != 0 ? 1 : 0);
  if (ms < 1) ms = 1;
  if (ms > (int64_t)0x7FFFFFFF) ms = (int64_t)0x7FFFFFFF;
  *out_ms = (DWORD)ms;
  return 0;
}

/* ---- Global IOCP & worker table ---- */

static INIT_ONCE g_iocp_once = INIT_ONCE_STATIC_INIT;
static HANDLE g_iocp = NULL;
static volatile LONG64 g_pipe_seq = 0;

static BOOL CALLBACK init_iocp_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
  (void)once;
  (void)param;
  (void)ctx;
  g_iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);
  return g_iocp != NULL;
}

static DWORD ensure_iocp(void) {
  if (!InitOnceExecuteOnce(&g_iocp_once, init_iocp_cb, NULL, NULL)) {
    DWORD le = GetLastError();
    return le ? le : ERROR_GEN_FAILURE;
  }
  return 0;
}

struct rx_queued_frame {
  uint8_t *data;
  size_t len;
};

/* Heap-allocated per worker so &read_ov, &write_ov, &exit_ov, and completion
   key (ULONG_PTR)w remain at a fixed address across ipc_workers[] resizes. */
struct win_worker {
  int64_t id;
  HANDLE h_proc;
  HANDLE write_pipe;
  HANDLE read_pipe;
  HANDLE wait_handle;

  OVERLAPPED read_ov;
  OVERLAPPED write_ov;
  OVERLAPPED exit_ov;

  int read_pending;
  int write_pending;
  volatile LONG exit_posted;
  int exit_dequeued;
  int closing;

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

  DWORD rx_err;
  int rx_eof;
  int reaped;
  int64_t outcome;
};

static struct win_worker **ipc_workers = NULL;
static size_t ipc_worker_count = 0;
static size_t ipc_worker_cap = 0;
static int64_t next_ipc_worker_id = 1;

static int find_ipc_worker(int64_t id, size_t *index_out) {
  for (size_t i = 0; i < ipc_worker_count; ++i) {
    if (ipc_workers[i]->id == id) {
      *index_out = i;
      return 1;
    }
  }
  return 0;
}

static VOID CALLBACK worker_exit_wait_cb(PVOID param, BOOLEAN timed_out) {
  (void)timed_out;
  struct win_worker *w = (struct win_worker *)param;
  if (PostQueuedCompletionStatus(g_iocp, 0, (ULONG_PTR)w, &w->exit_ov)) {
    InterlockedExchange(&w->exit_posted, 1);
  }
}

/* ---- Command line quoting (Microsoft CommandLineToArgvW rules) ---- */

struct wbuf {
  wchar_t *data;
  size_t len;
  size_t cap;
};

static DWORD wbuf_reserve(struct wbuf *wb, size_t extra) {
  if (extra > SIZE_MAX / sizeof(wchar_t) - wb->len) {
    return ERROR_NOT_ENOUGH_MEMORY;
  }
  size_t need = wb->len + extra;
  if (need <= wb->cap) return 0;
  size_t cap = wb->cap ? wb->cap * 2 : 256;
  while (cap < need) {
    if (cap > SIZE_MAX / (2 * sizeof(wchar_t))) { cap = need; break; }
    cap *= 2;
  }
  wchar_t *grown = realloc(wb->data, cap * sizeof(wchar_t));
  if (!grown) return ERROR_NOT_ENOUGH_MEMORY;
  wb->data = grown;
  wb->cap = cap;
  return 0;
}

static DWORD wbuf_push(struct wbuf *wb, wchar_t ch) {
  DWORD err = wbuf_reserve(wb, 1);
  if (err) return err;
  wb->data[wb->len++] = ch;
  return 0;
}

static DWORD wbuf_append(struct wbuf *wb, const wchar_t *s, size_t n) {
  DWORD err = wbuf_reserve(wb, n);
  if (err) return err;
  if (n > 0) memcpy(wb->data + wb->len, s, n * sizeof(wchar_t));
  wb->len += n;
  return 0;
}

static DWORD append_quoted_arg(struct wbuf *wb, const wchar_t *arg,
                               size_t len) {
  int needs_quote = (len == 0);
  if (!needs_quote) {
    for (size_t i = 0; i < len; ++i) {
      wchar_t c = arg[i];
      if (c == L' ' || c == L'\t' || c == L'\n' || c == L'\v' || c == L'"') {
        needs_quote = 1;
        break;
      }
    }
  }
  if (!needs_quote) {
    return wbuf_append(wb, arg, len);
  }
  DWORD err = wbuf_push(wb, L'"');
  if (err) return err;
  size_t bs = 0;
  for (size_t i = 0; i < len; ++i) {
    wchar_t c = arg[i];
    if (c == L'\\') {
      ++bs;
    } else if (c == L'"') {
      for (size_t k = 0; k < bs * 2 + 1; ++k) {
        err = wbuf_push(wb, L'\\');
        if (err) return err;
      }
      err = wbuf_push(wb, L'"');
      if (err) return err;
      bs = 0;
    } else {
      for (size_t k = 0; k < bs; ++k) {
        err = wbuf_push(wb, L'\\');
        if (err) return err;
      }
      err = wbuf_push(wb, c);
      if (err) return err;
      bs = 0;
    }
  }
  for (size_t k = 0; k < bs * 2; ++k) {
    err = wbuf_push(wb, L'\\');
    if (err) return err;
  }
  return wbuf_push(wb, L'"');
}

static DWORD build_command_line(char *const *argv, size_t argc,
                                wchar_t **cmdline_out) {
  struct wbuf wb = {0};
  DWORD err = 0;
  for (size_t i = 0; i < argc; ++i) {
    if (i > 0) {
      err = wbuf_push(&wb, L' ');
      if (err) break;
    }
    wchar_t *warg = NULL;
    size_t wlen = 0;
    err = utf8_to_wide(argv[i], strlen(argv[i]), &warg, &wlen);
    if (err) break;
    err = append_quoted_arg(&wb, warg, wlen);
    free(warg);
    if (err) break;
  }
  if (!err) err = wbuf_push(&wb, L'\0');
  if (!err && wb.len > 32767) err = ERROR_FILENAME_EXCED_RANGE;
  if (err) {
    free(wb.data);
    return err;
  }
  *cmdline_out = wb.data;
  return 0;
}

/* ---- Case-insensitive sorted UTF-16 environment block ---- */

struct env_entry {
  wchar_t *text;  /* "KEY=VALUE" */
  size_t key_len; /* index of '=' separator (handling leading "=C:=...") */
  size_t total_len;
};

static size_t env_key_len(const wchar_t *entry) {
  const wchar_t *search = entry[0] == L'=' ? entry + 1 : entry;
  const wchar_t *eq = wcschr(search, L'=');
  return eq ? (size_t)(eq - entry) : wcslen(entry);
}

static int env_keys_equal_ci(const wchar_t *a, size_t alen,
                             const wchar_t *b, size_t blen) {
  if (alen != blen) return 0;
  if (alen == 0) return 1;
  return CompareStringOrdinal(a, (int)alen, b, (int)blen, TRUE) == CSTR_EQUAL;
}

static int compare_env_entries(const void *pa, const void *pb) {
  const struct env_entry *a = (const struct env_entry *)pa;
  const struct env_entry *b = (const struct env_entry *)pb;
  int r = CompareStringOrdinal(a->text, (int)a->key_len,
                               b->text, (int)b->key_len, TRUE);
  if (r == CSTR_LESS_THAN) return -1;
  if (r == CSTR_GREATER_THAN) return 1;
  return 0;
}

static DWORD env_set_wide(struct env_entry **entries, size_t *count,
                          size_t *cap, const wchar_t *wkey, size_t klen,
                          const wchar_t *wval, size_t vlen) {
  size_t total = klen + 1 + vlen;
  wchar_t *text = malloc((total + 1) * sizeof(wchar_t));
  if (!text) return ERROR_NOT_ENOUGH_MEMORY;
  memcpy(text, wkey, klen * sizeof(wchar_t));
  text[klen] = L'=';
  if (vlen > 0) memcpy(text + klen + 1, wval, vlen * sizeof(wchar_t));
  text[total] = L'\0';

  size_t found = (size_t)-1;
  for (size_t i = 0; i < *count; ) {
    if (env_keys_equal_ci((*entries)[i].text, (*entries)[i].key_len,
                          wkey, klen)) {
      if (found == (size_t)-1) {
        free((*entries)[i].text);
        (*entries)[i].text = text;
        (*entries)[i].key_len = klen;
        (*entries)[i].total_len = total;
        found = i;
        ++i;
      } else {
        free((*entries)[i].text);
        (*entries)[i] = (*entries)[--(*count)];
      }
    } else {
      ++i;
    }
  }
  if (found != (size_t)-1) return 0;
  if (*count == *cap) {
    size_t ncap = *cap ? *cap * 2 : 64;
    struct env_entry *grown = realloc(*entries, ncap * sizeof *grown);
    if (!grown) {
      free(text);
      return ERROR_NOT_ENOUGH_MEMORY;
    }
    *entries = grown;
    *cap = ncap;
  }
  (*entries)[(*count)++] = (struct env_entry){
    .text = text,
    .key_len = klen,
    .total_len = total,
  };
  return 0;
}

static DWORD build_worker_env_block(char *const *extra_keys,
                                    char *const *extra_vals,
                                    size_t extra_count,
                                    HANDLE child_req,
                                    HANDLE child_rep,
                                    wchar_t **block_out) {
  for (size_t i = 0; i < extra_count; ++i) {
    if (!extra_keys[i][0] || strchr(extra_keys[i], '=')) {
      return ERROR_INVALID_PARAMETER;
    }
  }

  struct env_entry *entries = NULL;
  size_t count = 0;
  size_t cap = 0;
  DWORD err = 0;

  LPWCH base = GetEnvironmentStringsW();
  if (!base) return GetLastError();

  for (const wchar_t *p = base; *p != L'\0'; p += wcslen(p) + 1) {
    size_t total = wcslen(p);
    size_t klen = env_key_len(p);
    if (klen == total) continue; /* malformed entry without '=' */
    wchar_t *dup = malloc((total + 1) * sizeof(wchar_t));
    if (!dup) { err = ERROR_NOT_ENOUGH_MEMORY; break; }
    memcpy(dup, p, (total + 1) * sizeof(wchar_t));
    if (count == cap) {
      size_t ncap = cap ? cap * 2 : 64;
      struct env_entry *grown = realloc(entries, ncap * sizeof *grown);
      if (!grown) { free(dup); err = ERROR_NOT_ENOUGH_MEMORY; break; }
      entries = grown;
      cap = ncap;
    }
    entries[count++] = (struct env_entry){
      .text = dup,
      .key_len = klen,
      .total_len = total,
    };
  }
  FreeEnvironmentStringsW(base);

  for (size_t i = 0; !err && i < extra_count; ++i) {
    wchar_t *wk = NULL, *wv = NULL;
    size_t klen = 0, vlen = 0;
    err = utf8_to_wide(extra_keys[i], strlen(extra_keys[i]), &wk, &klen);
    if (!err) err = utf8_to_wide(extra_vals[i], strlen(extra_vals[i]), &wv, &vlen);
    if (!err) {
      err = env_set_wide(&entries, &count, &cap, wk, klen, wv, vlen);
    }
    free(wk);
    free(wv);
  }

  if (!err) {
    char req_s[32], rep_s[32];
    int rn = snprintf(req_s, sizeof req_s, "%" PRIuPTR, (uintptr_t)child_req);
    int pn = snprintf(rep_s, sizeof rep_s, "%" PRIuPTR, (uintptr_t)child_rep);
    if (rn <= 0 || pn <= 0) {
      err = ERROR_GEN_FAILURE;
    } else {
      wchar_t wreq[32], wrep[32];
      for (int i = 0; i <= rn; ++i) wreq[i] = (wchar_t)(unsigned char)req_s[i];
      for (int i = 0; i <= pn; ++i) wrep[i] = (wchar_t)(unsigned char)rep_s[i];
      err = env_set_wide(&entries, &count, &cap,
                         L"STAG_PAR_REQ_HANDLE", 19, wreq, (size_t)rn);
      if (!err) {
        err = env_set_wide(&entries, &count, &cap,
                           L"STAG_PAR_REP_HANDLE", 19, wrep, (size_t)pn);
      }
    }
  }

  if (!err) {
    if (count > 1) {
      qsort(entries, count, sizeof *entries, compare_env_entries);
    }
    size_t total_chars = 1; /* trailing final NUL */
    if (count == 0) total_chars = 2; /* "\0\0" */
    for (size_t i = 0; i < count; ++i) {
      total_chars += entries[i].total_len + 1;
    }
    wchar_t *block = malloc(total_chars * sizeof(wchar_t));
    if (!block) {
      err = ERROR_NOT_ENOUGH_MEMORY;
    } else {
      size_t pos = 0;
      if (count == 0) {
        block[pos++] = L'\0';
      } else {
        for (size_t i = 0; i < count; ++i) {
          memcpy(block + pos, entries[i].text,
                 (entries[i].total_len + 1) * sizeof(wchar_t));
          pos += entries[i].total_len + 1;
        }
      }
      block[pos] = L'\0';
      *block_out = block;
    }
  }

  for (size_t i = 0; i < count; ++i) free(entries[i].text);
  free(entries);
  return err;
}

/* ---- Named pipe pair creation ---- */

static DWORD create_pipe_pair(int parent_writes, HANDLE *parent_h,
                              HANDLE *child_h) {
  *parent_h = INVALID_HANDLE_VALUE;
  *child_h = INVALID_HANDLE_VALUE;

  DWORD pid = GetCurrentProcessId();
  LONGLONG seq = InterlockedIncrement64(&g_pipe_seq);
  wchar_t name[128];
  int n = swprintf(name, sizeof(name) / sizeof(name[0]),
                   L"\\\\.\\pipe\\stag-par-%lu-%lld-%ls",
                   (unsigned long)pid, (long long)seq,
                   parent_writes ? L"req" : L"rep");
  if (n <= 0 || (size_t)n >= sizeof(name) / sizeof(name[0])) {
    return ERROR_BUFFER_OVERFLOW;
  }

  DWORD open_mode = (parent_writes ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND)
                    | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE;
  DWORD pipe_mode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT
                    | PIPE_REJECT_REMOTE_CLIENTS;
  HANDLE server = CreateNamedPipeW(
      name, open_mode, pipe_mode, 1,
      parent_writes ? (DWORD)ipc_pipe_buf_size : 0,
      parent_writes ? 0 : (DWORD)ipc_pipe_buf_size,
      0, NULL /* parent handle is NOT inheritable */);
  if (server == INVALID_HANDLE_VALUE) return GetLastError();

  SECURITY_ATTRIBUTES child_sa = {
    .nLength = sizeof(SECURITY_ATTRIBUTES),
    .lpSecurityDescriptor = NULL,
    .bInheritHandle = TRUE,
  };
  HANDLE client = CreateFileW(
      name,
      parent_writes ? GENERIC_READ : GENERIC_WRITE,
      0,
      &child_sa,
      OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL, /* synchronous child handle */
      NULL);
  if (client == INVALID_HANDLE_VALUE) {
    DWORD err = GetLastError();
    CloseHandle(server);
    return err;
  }

  *parent_h = server;
  *child_h = client;
  return 0;
}

static int is_valid_inheritable_std_handle(HANDLE h) {
  if (h == NULL || h == INVALID_HANDLE_VALUE) return 0;
  DWORD flags = 0;
  if (!GetHandleInformation(h, &flags)) return 0;
  if ((flags & HANDLE_FLAG_INHERIT) == 0) return 0;
  SetLastError(NO_ERROR);
  DWORD ftype = GetFileType(h);
  if (ftype == FILE_TYPE_UNKNOWN && GetLastError() != NO_ERROR) return 0;
  return 1;
}

static void add_unique_handle(HANDLE *list, size_t *count, HANDLE h) {
  for (size_t i = 0; i < *count; ++i) {
    if (list[i] == h) return;
  }
  list[(*count)++] = h;
}

/* ---- Async read state machine & IOCP packet handler ---- */

static int worker_enqueue_ready(struct win_worker *w) {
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

static void worker_arm_read(struct win_worker *w) {
  if (w->closing || w->read_pending || w->rx_eof || w->rx_err ||
      w->body_ready || w->read_pipe == INVALID_HANDLE_VALUE) {
    return;
  }
  uint8_t *dst = NULL;
  DWORD to_read = 0;
  if (!w->reading_body) {
    dst = w->hdr_buf + w->hdr_len;
    to_read = (DWORD)(4 - w->hdr_len);
  } else {
    size_t rem = w->body_expected - w->body_len;
    dst = w->body_buf + w->body_len;
    to_read = rem > (size_t)ipc_read_chunk ? (DWORD)ipc_read_chunk : (DWORD)rem;
  }
  memset(&w->read_ov, 0, sizeof w->read_ov);
  /* On an IOCP-associated handle (without FILE_SKIP_COMPLETION_PORT_ON_SUCCESS),
     both TRUE and FALSE/ERROR_IO_PENDING post a completion packet to g_iocp. */
  BOOL ok = ReadFile(w->read_pipe, dst, to_read, NULL, &w->read_ov);
  if (ok) {
    w->read_pending = 1;
    return;
  }
  DWORD le = GetLastError();
  if (le == ERROR_IO_PENDING) {
    w->read_pending = 1;
    return;
  }
  w->rx_eof = 1;
}

static void worker_on_read_complete(struct win_worker *w, DWORD transferred,
                                    DWORD io_err, int allow_enqueue) {
  w->read_pending = 0;
  if (w->closing) return;
  if (io_err != 0 || transferred == 0) {
    w->rx_eof = 1;
    return;
  }
  if (!w->reading_body) {
    w->hdr_len += (size_t)transferred;
    if (w->hdr_len < 4) {
      worker_arm_read(w);
      return;
    }
    uint32_t frame_len = parallel_read_u32le_raw(w->hdr_buf);
    w->hdr_len = 0;
    if (frame_len > (uint32_t)max_ipc_frame) {
      w->rx_err = ERROR_BAD_LENGTH;
      return;
    }
    if (frame_len == 0) {
      w->body_expected = 0;
      w->body_len = 0;
      w->body_ready = 1;
      if (allow_enqueue) {
        int qerr = worker_enqueue_ready(w);
        if (qerr) { w->rx_err = crt_err_to_win32(qerr); return; }
        worker_arm_read(w);
      }
      return;
    }
    if (w->body_cap < (size_t)frame_len) {
      uint8_t *grown = realloc(w->body_buf, (size_t)frame_len);
      if (!grown) {
        w->rx_err = ERROR_NOT_ENOUGH_MEMORY;
        return;
      }
      w->body_buf = grown;
      w->body_cap = (size_t)frame_len;
    }
    w->body_expected = (size_t)frame_len;
    w->body_len = 0;
    w->reading_body = 1;
    worker_arm_read(w);
    return;
  }

  w->body_len += (size_t)transferred;
  if (w->body_len < w->body_expected) {
    worker_arm_read(w);
    return;
  }
  w->reading_body = 0;
  w->body_ready = 1;
  if (allow_enqueue) {
    int qerr = worker_enqueue_ready(w);
    if (qerr) { w->rx_err = crt_err_to_win32(qerr); return; }
    worker_arm_read(w);
  }
}

static void handle_iocp_packet(struct win_worker *w, LPOVERLAPPED ov,
                               DWORD transferred, DWORD io_err,
                               struct win_worker *enqueue_target) {
  if (!w || !ov) return;
  if (ov == &w->read_ov) {
    int allow_enqueue = (enqueue_target != NULL && w == enqueue_target);
    worker_on_read_complete(w, transferred, io_err, allow_enqueue);
  } else if (ov == &w->write_ov) {
    w->write_pending = 0;
  } else if (ov == &w->exit_ov) {
    w->exit_dequeued = 1;
  }
}

static DWORD worker_pop_frame_to_buf(struct win_worker *w,
                                     struct parallel_buf *dst, int *found) {
  *found = 0;
  if (w->q_len > 0) {
    struct rx_queued_frame f = w->q_frames[w->q_head];
    w->q_head = (w->q_head + 1) % w->q_cap;
    --w->q_len;
    dst->len = 0;
    if (f.len > 0) {
      int rerr = parallel_buf_reserve(dst, f.len);
      if (rerr) {
        free(f.data);
        return crt_err_to_win32(rerr);
      }
      memcpy(dst->data, f.data, f.len);
      dst->len = f.len;
    }
    free(f.data);
    *found = 1;
    worker_arm_read(w);
    return 0;
  }
  if (w->body_ready) {
    dst->len = 0;
    if (w->body_expected > 0) {
      int rerr = parallel_buf_reserve(dst, w->body_expected);
      if (rerr) return crt_err_to_win32(rerr);
      memcpy(dst->data, w->body_buf, w->body_expected);
      dst->len = w->body_expected;
    }
    w->body_ready = 0;
    w->body_expected = 0;
    w->body_len = 0;
    *found = 1;
    worker_arm_read(w);
    return 0;
  }
  if (w->rx_err) return w->rx_err;
  return 0;
}

static DWORD worker_try_reap(struct win_worker *w, int *reaped_out) {
  if (w->reaped) {
    *reaped_out = 1;
    return 0;
  }
  DWORD wr = WaitForSingleObject(w->h_proc, 0);
  if (wr == WAIT_OBJECT_0) {
    DWORD code = 0;
    if (!GetExitCodeProcess(w->h_proc, &code)) return GetLastError();
    if (!w->write_pending) close_handle(&w->write_pipe);
    w->reaped = 1;
    w->outcome = (int64_t)(uint32_t)code;
    *reaped_out = 1;
    return 0;
  }
  if (wr == WAIT_TIMEOUT) {
    *reaped_out = 0;
    return 0;
  }
  return GetLastError();
}

/* ---- Spawn / send / recv / close ---- */

int64_t parallel_spawn_worker(int64_t spec_buf_h, int64_t *id_out) {
  const struct parallel_buf *spec = (const struct parallel_buf *)(intptr_t)spec_buf_h;
  struct parallel_cursor c = {spec->data, spec->len};
  uint32_t argc = 0, envc = 0;
  int perr = parallel_cursor_read_u32le(&c, &argc);
  if (!perr && argc == 0) perr = EINVAL;

  char **argv = NULL;
  size_t argv_read = 0;
  if (!perr) {
    argv = calloc((size_t)argc + 1, sizeof *argv);
    if (!argv) perr = ENOMEM;
  }
  while (!perr && argv_read < argc) {
    perr = parallel_cursor_read_field(&c, &argv[argv_read++]);
  }
  if (!perr && (!argv[0] || !argv[0][0])) perr = EINVAL;
  if (!perr) perr = parallel_cursor_read_u32le(&c, &envc);

  char **extra_keys = NULL;
  char **extra_vals = NULL;
  size_t env_read = 0;
  if (!perr && envc > 0) {
    extra_keys = calloc(envc, sizeof *extra_keys);
    extra_vals = calloc(envc, sizeof *extra_vals);
    if (!extra_keys || !extra_vals) perr = ENOMEM;
  }
  while (!perr && env_read < envc) {
    perr = parallel_cursor_read_field(&c, &extra_keys[env_read]);
    if (!perr) perr = parallel_cursor_read_field(&c, &extra_vals[env_read]);
    if (!perr) ++env_read;
  }
  if (!perr && c.left != 0) perr = EINVAL;

  DWORD err = crt_err_to_win32(perr);
  if (!err) err = ensure_iocp();

  if (!err && ipc_worker_count == ipc_worker_cap) {
    size_t cap = ipc_worker_cap ? ipc_worker_cap * 2 : 16;
    struct win_worker **grown = realloc(ipc_workers, cap * sizeof *grown);
    if (!grown) err = ERROR_NOT_ENOUGH_MEMORY;
    else { ipc_workers = grown; ipc_worker_cap = cap; }
  }

  HANDLE parent_write = INVALID_HANDLE_VALUE;
  HANDLE child_read = INVALID_HANDLE_VALUE;
  HANDLE parent_read = INVALID_HANDLE_VALUE;
  HANDLE child_write = INVALID_HANDLE_VALUE;

  if (!err) err = create_pipe_pair(1, &parent_write, &child_read);
  if (!err) err = create_pipe_pair(0, &parent_read, &child_write);

  wchar_t *cmdline = NULL;
  wchar_t *env_block = NULL;
  if (!err) err = build_command_line(argv, (size_t)argc, &cmdline);
  if (!err) {
    err = build_worker_env_block(extra_keys, extra_vals, (size_t)envc,
                                 child_read, child_write, &env_block);
  }

  struct win_worker *w = NULL;
  if (!err) {
    w = calloc(1, sizeof *w);
    if (!w) err = ERROR_NOT_ENOUGH_MEMORY;
    else {
      w->h_proc = INVALID_HANDLE_VALUE;
      w->write_pipe = INVALID_HANDLE_VALUE;
      w->read_pipe = INVALID_HANDLE_VALUE;
    }
  }

  /* Must remain in scope until after DeleteProcThreadAttributeList(). */
  HANDLE inherit_list[5];
  LPPROC_THREAD_ATTRIBUTE_LIST attr_list = NULL;
  int attr_init = 0;
  PROCESS_INFORMATION pi = {0};
  int proc_created = 0;

  if (!err) {
    size_t inherit_count = 0;
    add_unique_handle(inherit_list, &inherit_count, child_read);
    add_unique_handle(inherit_list, &inherit_count, child_write);

    HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE h_err = GetStdHandle(STD_ERROR_HANDLE);
    int use_in = is_valid_inheritable_std_handle(h_in);
    int use_out = is_valid_inheritable_std_handle(h_out);
    int use_err = is_valid_inheritable_std_handle(h_err);
    if (use_in) add_unique_handle(inherit_list, &inherit_count, h_in);
    if (use_out) add_unique_handle(inherit_list, &inherit_count, h_out);
    if (use_err) add_unique_handle(inherit_list, &inherit_count, h_err);

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
    if (attr_size == 0) {
      err = GetLastError();
    } else {
      attr_list = malloc(attr_size);
      if (!attr_list) {
        err = ERROR_NOT_ENOUGH_MEMORY;
      } else if (!InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size)) {
        err = GetLastError();
      } else {
        attr_init = 1;
        if (!UpdateProcThreadAttribute(
                attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                inherit_list, inherit_count * sizeof(HANDLE), NULL, NULL)) {
          err = GetLastError();
        }
      }
    }

    if (!err) {
      STARTUPINFOEXW siex;
      memset(&siex, 0, sizeof siex);
      siex.StartupInfo.cb = sizeof(STARTUPINFOEXW);
      siex.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
      siex.StartupInfo.hStdInput = use_in ? h_in : NULL;
      siex.StartupInfo.hStdOutput = use_out ? h_out : NULL;
      siex.StartupInfo.hStdError = use_err ? h_err : NULL;
      siex.lpAttributeList = attr_list;

      DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
      if (!CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, flags,
                          env_block, NULL, &siex.StartupInfo, &pi)) {
        err = GetLastError();
      } else {
        proc_created = 1;
        CloseHandle(pi.hThread);
        pi.hThread = NULL;
      }
    }
  }

  /* Close parent's copies of child pipe ends immediately after CreateProcessW. */
  close_handle(&child_read);
  close_handle(&child_write);
  if (attr_init) DeleteProcThreadAttributeList(attr_list);
  free(attr_list);
  free(cmdline);
  free(env_block);
  for (size_t i = 0; i < argv_read; ++i) free(argv[i]);
  free(argv);
  for (size_t i = 0; i < envc; ++i) {
    if (extra_keys) free(extra_keys[i]);
    if (extra_vals) free(extra_vals[i]);
  }
  free(extra_keys);
  free(extra_vals);

  if (!err) {
    w->id = next_ipc_worker_id++;
    w->h_proc = pi.hProcess;
    w->write_pipe = parent_write;
    w->read_pipe = parent_read;

    if (!CreateIoCompletionPort(w->write_pipe, g_iocp, (ULONG_PTR)w, 0) ||
        !CreateIoCompletionPort(w->read_pipe, g_iocp, (ULONG_PTR)w, 0)) {
      err = GetLastError();
    } else if (!RegisterWaitForSingleObject(
                   &w->wait_handle, w->h_proc, worker_exit_wait_cb, w,
                   INFINITE, WT_EXECUTEONLYONCE | WT_EXECUTEINWAITTHREAD)) {
      err = GetLastError();
    }
  }

  if (err) {
    if (proc_created) {
      close_handle(&parent_write);
      close_handle(&parent_read);
      (void)TerminateProcess(pi.hProcess, 1);
      (void)WaitForSingleObject(pi.hProcess, INFINITE);
      CloseHandle(pi.hProcess);
    } else {
      close_handle(&parent_write);
      close_handle(&parent_read);
    }
    free(w);
    return (int64_t)err;
  }

  ipc_workers[ipc_worker_count++] = w;
  worker_arm_read(w);
  *id_out = w->id;
  return 0;
}

static DWORD send_overlapped_slice(struct win_worker *w, const uint8_t *data,
                                   size_t len, int allow_lazy_read) {
  size_t sent = 0;
  while (sent < len) {
    size_t rem = len - sent;
    DWORD chunk = rem > (size_t)ipc_write_chunk ? (DWORD)ipc_write_chunk
                                                : (DWORD)rem;
    memset(&w->write_ov, 0, sizeof w->write_ov);
    BOOL ok = WriteFile(w->write_pipe, data + sent, chunk, NULL, &w->write_ov);
    int pended = 0;
    if (!ok) {
      DWORD le = GetLastError();
      if (le != ERROR_IO_PENDING) return le;
      pended = 1;
    }
    w->write_pending = 1;
    /* When allow_lazy_read is set (single coalesced small frame) and WriteFile
       completed synchronously in one chunk, keep any fast reply zero-alloc in
       w->body_buf. On pended, multi-chunk, or two-slice large writes, always
       enqueue w's replies and keep read_ov armed so pipes cannot deadlock. */
    struct win_worker *enqueue_target =
        (!allow_lazy_read || pended || sent + (size_t)chunk < len) ? w : NULL;
    /* Wait on IOCP for &w->write_ov while pumping any read/exit completions so
       full-duplex large payloads never deadlock on pipe buffer exhaustion. */
    for (;;) {
      DWORD transferred = 0;
      ULONG_PTR key = 0;
      LPOVERLAPPED ov = NULL;
      BOOL gok = GetQueuedCompletionStatus(g_iocp, &transferred, &key, &ov,
                                           INFINITE);
      if (!gok && !ov) {
        DWORD le = GetLastError();
        /* Cancel pending write without blocking on GetOverlappedResult;
           w->write_pending stays 1 so w is not freed while I/O is in flight. */
        (void)CancelIoEx(w->write_pipe, &w->write_ov);
        return le;
      }
      DWORD io_err = gok ? 0 : GetLastError();
      struct win_worker *target = (struct win_worker *)(uintptr_t)key;
      if (target == w && ov == &w->write_ov) {
        w->write_pending = 0;
        if (io_err != 0) return io_err;
        if (transferred == 0) return ERROR_BROKEN_PIPE;
        sent += (size_t)transferred;
        break;
      }
      handle_iocp_packet(target, ov, transferred, io_err, enqueue_target);
    }
  }
  return 0;
}

int64_t parallel_worker_send_buf(int64_t id, int64_t buf_h) {
  size_t idx;
  if (!find_ipc_worker(id, &idx)) return ERROR_INVALID_PARAMETER;
  struct win_worker *w = ipc_workers[idx];
  if (w->write_pending) return ERROR_BUSY;
  if (w->write_pipe == INVALID_HANDLE_VALUE) return ERROR_BROKEN_PIPE;

  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)buf_h;
  if (b->len > (size_t)max_ipc_frame) return ERROR_BAD_LENGTH;

  /* Ensure w's reply pipe stays armed if a frame is already buffered so
     pipelined or full-duplex writes never deadlock when pipe buffers fill. */
  if (w->body_ready) {
    int qerr = worker_enqueue_ready(w);
    if (qerr) return (int64_t)crt_err_to_win32(qerr);
    worker_arm_read(w);
  }

  /* Fast path: coalesce small frame (<= 4092 B) into a single WriteFile call
     so warm steady-state round-trips perform zero heap allocations. */
  if (b->len <= (size_t)ipc_small_coalesce) {
    uint8_t frame[4 + ipc_small_coalesce];
    parallel_write_u32le_raw(frame, (uint32_t)b->len);
    if (b->len > 0) memcpy(frame + 4, b->data, b->len);
    return (int64_t)send_overlapped_slice(w, frame, 4 + b->len, 1);
  }

  uint8_t hdr[4];
  parallel_write_u32le_raw(hdr, (uint32_t)b->len);
  DWORD err = send_overlapped_slice(w, hdr, 4, 0);
  if (!err && b->len > 0) {
    err = send_overlapped_slice(w, b->data, b->len, 0);
  }
  return (int64_t)err;
}

int64_t parallel_worker_recv_any_buf(int64_t ids_buf_h, int64_t timeout_ms,
                                     int64_t dst_buf_h, int64_t *out_id,
                                     int64_t *out_kind, int64_t *out_status) {
  const struct parallel_buf *ids_b = (const struct parallel_buf *)(intptr_t)ids_buf_h;
  struct parallel_buf *dst_b = (struct parallel_buf *)(intptr_t)dst_buf_h;
  if (ids_b->len % 8 != 0) return ERROR_INVALID_PARAMETER;
  size_t count = ids_b->len / 8;
  if (count == 0) return missing;

  int64_t stack_ids[16];
  int64_t *ids = count <= 16 ? stack_ids : malloc(count * sizeof *ids);
  if (!ids) return ERROR_NOT_ENOUGH_MEMORY;

  for (size_t i = 0; i < count; ++i) {
    ids[i] = (int64_t)parallel_read_u64le_raw(ids_b->data + i * 8);
  }
  for (size_t i = 0; i < count; ++i) {
    size_t idx;
    if (!find_ipc_worker(ids[i], &idx)) {
      if (count > 16) free(ids);
      return ERROR_INVALID_PARAMETER;
    }
  }

  struct win_deadline d = {0};
  if (timeout_ms > 0) {
    DWORD derr = deadline_init(&d, timeout_ms);
    if (derr) {
      if (count > 16) free(ids);
      return (int64_t)derr;
    }
  }

  DWORD err = ensure_iocp();
  int64_t ret = (int64_t)err;
  if (err) goto done;

  /* Bound zero-timeout IOCP packet draining so continuous traffic on other
     workers (or multi-chunk streaming pipes) cannot starve timeout_ms = 0. */
  size_t zero_packets = 0;
  const size_t max_zero_packets = count < 16 ? 64 : count * 4;

  for (;;) {
    /* Pass 1: deliver any already-complete frame (or frame protocol error)
       before reporting exit events, matching POSIX semantics. */
    for (size_t i = 0; i < count; ++i) {
      size_t idx;
      if (!find_ipc_worker(ids[i], &idx)) { ret = ERROR_INVALID_PARAMETER; goto done; }
      int found = 0;
      DWORD perr = worker_pop_frame_to_buf(ipc_workers[idx], dst_b, &found);
      if (perr) { ret = (int64_t)perr; goto done; }
      if (found) {
        *out_id = ids[i];
        *out_kind = 0;
        *out_status = 0;
        ret = 0;
        goto done;
      }
    }

    /* Pass 2: report exit once pipe is completely drained (rx_eof) AND the
       child process has actually exited. */
    for (size_t i = 0; i < count; ++i) {
      size_t idx;
      if (!find_ipc_worker(ids[i], &idx)) { ret = ERROR_INVALID_PARAMETER; goto done; }
      struct win_worker *w = ipc_workers[idx];
      if (w->rx_eof) {
        int reaped = 0;
        DWORD rerr = worker_try_reap(w, &reaped);
        if (rerr) { ret = (int64_t)rerr; goto done; }
        if (reaped) {
          *out_id = ids[i];
          *out_kind = 1;
          *out_status = w->outcome;
          ret = 0;
          goto done;
        }
      }
    }

    DWORD wait_ms = INFINITE;
    if (timeout_ms == 0) {
      if (zero_packets >= max_zero_packets) {
        ret = missing;
        goto done;
      }
      wait_ms = 0;
    } else if (timeout_ms > 0) {
      if (deadline_remaining_ms(&d, &wait_ms) == deadline_expired) {
        ret = missing;
        goto done;
      }
    }

    DWORD transferred = 0;
    ULONG_PTR key = 0;
    LPOVERLAPPED ov = NULL;
    BOOL ok = GetQueuedCompletionStatus(g_iocp, &transferred, &key, &ov, wait_ms);
    if (!ok && !ov) {
      DWORD le = GetLastError();
      if (le == WAIT_TIMEOUT) {
        if (timeout_ms == 0) { ret = missing; goto done; }
        if (timeout_ms > 0) {
          DWORD rem_ms = 0;
          if (deadline_remaining_ms(&d, &rem_ms) == deadline_expired) {
            ret = missing;
            goto done;
          }
        }
        continue;
      }
      ret = (int64_t)le;
      goto done;
    }
    DWORD io_err = ok ? 0 : GetLastError();
    handle_iocp_packet((struct win_worker *)(uintptr_t)key, ov, transferred,
                       io_err, NULL);
    if (timeout_ms == 0) ++zero_packets;
  }

done:
  if (count > 16) free(ids);
  return ret;
}

int64_t parallel_worker_close(int64_t id, int64_t *out_status) {
  size_t idx;
  if (!find_ipc_worker(id, &idx)) return missing;
  struct win_worker *w = ipc_workers[idx];

  /* 1. Mark closing & unregister process wait synchronously first so
        graceful closes don't unnecessarily wake the wait threadpool and
        exit_posted cannot transition 0 -> 1 afterwards. */
  w->closing = 1;
  if (w->wait_handle != NULL) {
    (void)UnregisterWaitEx(w->wait_handle, INVALID_HANDLE_VALUE);
    w->wait_handle = NULL;
  }

  /* 2. Signal EOF on write_pipe and cancel any pending overlapped I/O. */
  if (w->write_pending && w->write_pipe != INVALID_HANDLE_VALUE) {
    (void)CancelIoEx(w->write_pipe, &w->write_ov);
  } else {
    close_handle(&w->write_pipe);
  }
  if (w->read_pending && w->read_pipe != INVALID_HANDLE_VALUE) {
    (void)CancelIoEx(w->read_pipe, &w->read_ov);
  }

  /* 3. Drain g_iocp until w's canceled I/O and any already-posted exit_ov
        have been dequeued, preserving completions for any other live workers. */
  DWORD err = 0;
  while (w->read_pending || w->write_pending ||
         (InterlockedCompareExchange(&w->exit_posted, 0, 0) != 0 &&
          !w->exit_dequeued)) {
    DWORD transferred = 0;
    ULONG_PTR key = 0;
    LPOVERLAPPED ov = NULL;
    BOOL ok = GetQueuedCompletionStatus(g_iocp, &transferred, &key, &ov,
                                        INFINITE);
    if (!ok && !ov) {
      if (!err) err = GetLastError();
      break;
    }
    handle_iocp_packet((struct win_worker *)(uintptr_t)key, ov, transferred,
                       ok ? 0 : GetLastError(), NULL);
  }

  /* 4. Close read_pipe (and any drained write_pipe) BEFORE the 2000ms grace
        wait so workers blocked writing >64 KiB replies receive
        ERROR_BROKEN_PIPE immediately instead of timing out. */
  if (!w->write_pending) close_handle(&w->write_pipe);
  if (!w->read_pending) close_handle(&w->read_pipe);

  /* 5. Graceful 2000ms wait on child exit, then TerminateProcess + wait. */
  if (!w->reaped) {
    DWORD wr = WaitForSingleObject(w->h_proc, 2000);
    if (wr == WAIT_TIMEOUT) {
      (void)TerminateProcess(w->h_proc, 1);
      wr = WaitForSingleObject(w->h_proc, INFINITE);
    }
    if (wr == WAIT_OBJECT_0) {
      DWORD code = 0;
      if (GetExitCodeProcess(w->h_proc, &code)) {
        w->reaped = 1;
        w->outcome = (int64_t)(uint32_t)code;
      } else if (!err) {
        err = GetLastError();
      }
    } else if (!err) {
      err = GetLastError();
    }
  }

  /* 6. Safe teardown: never free w while unreaped or if fatal IOCP corruption
        left an OVERLAPPED/exit packet undrained (matches POSIX Close_failed). */
  int inflight = w->read_pending || w->write_pending ||
                 (InterlockedCompareExchange(&w->exit_posted, 0, 0) != 0 &&
                  !w->exit_dequeued);
  if (!w->reaped || inflight) {
    return (int64_t)(err ? err : ERROR_GEN_FAILURE);
  }

  close_handle(&w->h_proc);
  int64_t outcome = w->outcome;

  free(w->body_buf);
  for (size_t i = 0; i < w->q_len; ++i) {
    free(w->q_frames[(w->q_head + i) % w->q_cap].data);
  }
  free(w->q_frames);
  free(w);

  if (idx + 1 < ipc_worker_count) {
    ipc_workers[idx] = ipc_workers[ipc_worker_count - 1];
  }
  --ipc_worker_count;

  *out_status = outcome;
  return 0;
}

/* ---- Worker-side synchronous framed pipe IPC ---- */

static HANDLE g_worker_req = INVALID_HANDLE_VALUE;
static HANDLE g_worker_rep = INVALID_HANDLE_VALUE;
static int g_worker_handles_init = 0;

static DWORD parse_env_handle(const wchar_t *name, HANDLE *out_h) {
  wchar_t buf[64];
  DWORD n = GetEnvironmentVariableW(name, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
  if (n == 0 || n >= (DWORD)(sizeof(buf) / sizeof(buf[0]))) {
    return ERROR_INVALID_HANDLE;
  }
  uintptr_t val = 0;
  for (DWORD i = 0; i < n; ++i) {
    if (buf[i] < L'0' || buf[i] > L'9') return ERROR_INVALID_PARAMETER;
    uintptr_t digit = (uintptr_t)(buf[i] - L'0');
    if (val > (UINTPTR_MAX - digit) / 10u) return ERROR_ARITHMETIC_OVERFLOW;
    val = val * 10u + digit;
  }
  HANDLE h = (HANDLE)val;
  if (h == NULL || h == INVALID_HANDLE_VALUE) return ERROR_INVALID_HANDLE;
  *out_h = h;
  return 0;
}

static DWORD ensure_worker_ipc_handles(void) {
  if (g_worker_handles_init) {
    return (g_worker_req != INVALID_HANDLE_VALUE &&
            g_worker_rep != INVALID_HANDLE_VALUE)
               ? 0
               : ERROR_INVALID_HANDLE;
  }
  g_worker_handles_init = 1;
  HANDLE req = INVALID_HANDLE_VALUE;
  HANDLE rep = INVALID_HANDLE_VALUE;
  DWORD err = parse_env_handle(L"STAG_PAR_REQ_HANDLE", &req);
  if (!err) err = parse_env_handle(L"STAG_PAR_REP_HANDLE", &rep);
  if (err) return err;
  /* Prevent grandchildren spawned by this worker from inheriting IPC pipes. */
  (void)SetHandleInformation(req, HANDLE_FLAG_INHERIT, 0);
  (void)SetHandleInformation(rep, HANDLE_FLAG_INHERIT, 0);
  g_worker_req = req;
  g_worker_rep = rep;
  return 0;
}

int64_t parallel_worker_ipc_read_buf(int64_t buf_h) {
  DWORD err = ensure_worker_ipc_handles();
  if (err) return (int64_t)err;
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)buf_h;
  b->len = 0;
  uint8_t hdr[4];
  int eof = 0;
  err = read_handle_exact(g_worker_req, hdr, 4, &eof);
  if (err) return (int64_t)err;
  if (eof) return missing;
  uint32_t len = parallel_read_u32le_raw(hdr);
  if (len > (uint32_t)max_ipc_frame) return ERROR_BAD_LENGTH;
  if (len == 0) return 0;
  int rerr = parallel_buf_reserve(b, (size_t)len);
  if (rerr) return (int64_t)crt_err_to_win32(rerr);
  err = read_handle_exact(g_worker_req, b->data, (size_t)len, NULL);
  if (!err) b->len = (size_t)len;
  return (int64_t)err;
}

int64_t parallel_worker_ipc_write_buf(int64_t buf_h) {
  DWORD err = ensure_worker_ipc_handles();
  if (err) return (int64_t)err;
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)buf_h;
  if (b->len > (size_t)max_ipc_frame) return ERROR_BAD_LENGTH;
  if (b->len <= (size_t)ipc_small_coalesce) {
    uint8_t frame[4 + ipc_small_coalesce];
    parallel_write_u32le_raw(frame, (uint32_t)b->len);
    if (b->len > 0) memcpy(frame + 4, b->data, b->len);
    return (int64_t)write_handle_exact(g_worker_rep, frame, 4 + b->len);
  }
  uint8_t hdr[4];
  parallel_write_u32le_raw(hdr, (uint32_t)b->len);
  err = write_handle_exact(g_worker_rep, hdr, 4);
  if (!err && b->len > 0) {
    err = write_handle_exact(g_worker_rep, b->data, b->len);
  }
  return (int64_t)err;
}
