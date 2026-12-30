/* Standalone FFI + real multi-process Windows x64 test suite for
   shm/windows/shm_win32.c & shm/os/shm_access.c. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "../os/shm_access.c"
#include "shm_win32.c"

#include <assert.h>
#include <stdio.h>

struct test_str {
  size_t size;
  uint8_t data[];
};

static struct test_str *allocated[4096];
static size_t used = 0;

stag_str_t stag_str_new(const uint8_t *p, size_t n) {
  struct test_str *b = malloc(sizeof *b + n + 1);
  assert(b && used < sizeof allocated / sizeof *allocated);
  allocated[used++] = b;
  b->size = n;
  if (n > 0 && p) memcpy(b->data, p, n);
  b->data[n] = 0;
  return (stag_str_t)(uintptr_t)b;
}

const uint8_t *stag_str_data(stag_str_t s) {
  return ((const struct test_str *)(uintptr_t)s)->data;
}

size_t stag_str_len(stag_str_t s) {
  return ((const struct test_str *)(uintptr_t)s)->size;
}

static stag_str_t mkstr(const char *s) {
  return stag_str_new((const uint8_t *)s, strlen(s));
}

static int run_child(const char *name_cstr, int64_t byte_len) {
  stag_str_t name = mkstr(name_cstr);
  int64_t rw = 0;
  int64_t ro = 0;

  assert(stag_shm_open(name, byte_len, 1, &rw) == 0);
  assert(stag_shm_open(name, byte_len, 0, &ro) == 0);

  /* Verify open_ro mapped with PAGE_READONLY protection. */
  const struct stag_shm_slab *ro_slab = (const struct stag_shm_slab *)(intptr_t)ro;
  MEMORY_BASIC_INFORMATION mbi;
  assert(VirtualQuery(ro_slab->base, &mbi, sizeof mbi) == sizeof mbi);
  assert(mbi.Protect == PAGE_READONLY);

  /* Verify reading parent-written values via both ro and rw. */
  assert(stag_shm_get_f32(ro, 0) == 12.5f);
  assert(stag_shm_get_f64(ro, 8) == -99.75);
  assert(stag_shm_get_i32(ro, 16) == 424242);
  assert(stag_shm_get_i64(ro, 24) == -123456789012345LL);
  assert(stag_shm_get_u8(ro, 32) == 0xFEu);
  assert(stag_shm_get_u16(ro, 34) == 65535u);
  assert(stag_shm_get_i16(ro, 36) == -32768);
  assert(stag_shm_get_u32(ro, 40) == 4294967295u);
  assert(stag_shm_get_u64(ro, 48) == UINT64_MAX);
  assert(stag_shm_get_i8(ro, 56) == -128);

  stag_str_t parent_msg = stag_shm_copy_to_string(ro, 64, 17);
  assert(stag_str_len(parent_msg) == 17 &&
         memcmp(stag_str_data(parent_msg), "hello-from-parent", 17) == 0);

  /* Mutate a disjoint slice via rw and check overlapping blit + fill. */
  stag_shm_set_f32(rw, 1024, 98.25f);
  stag_shm_set_f64(rw, 1032, 31415.5);
  stag_shm_set_i32(rw, 1040, -7777);
  stag_shm_set_i64(rw, 1048, 9876543210123LL);
  stag_shm_set_u8(rw, 1056, 0xABu);
  stag_shm_copy_from_string(rw, 1100, mkstr("abcdefghij"), 0, 10);
  stag_shm_blit(rw, 1100, rw, 1102, 8); /* "ababcdefgh" */
  stag_shm_fill_u8(rw, 1200, 6, (uint8_t)'W');

  /* Child ro sees child rw mutations immediately. */
  assert(stag_shm_get_f32(ro, 1024) == 98.25f);
  assert(stag_shm_get_i64(ro, 1048) == 9876543210123LL);

  /* unlink_name is a clean no-op on Windows. */
  assert(stag_shm_unlink_name(rw) == 0);

  assert(stag_shm_close(ro) == 0);
  assert(stag_shm_close(rw) == 0);
  return 0;
}

static void test_invalid_and_edge_cases(void) {
  int64_t h = 0;
  stag_str_t name = 0;
  assert(stag_shm_create(0, &h, &name) == ERROR_INVALID_PARAMETER);
  assert(stag_shm_create(-64, &h, &name) == ERROR_INVALID_PARAMETER);
  assert(stag_shm_open(mkstr(""), 64, 1, &h) == ERROR_INVALID_PARAMETER);
  assert(stag_shm_open(mkstr("Local\\"), 64, 1, &h) == ERROR_INVALID_PARAMETER);
  assert(stag_shm_open(mkstr("Global\\foo"), 64, 1, &h) == ERROR_INVALID_PARAMETER);
  assert(stag_shm_open(mkstr("Local\\..\\Global\\foo"), 64, 1, &h) == ERROR_INVALID_PARAMETER);
  assert(stag_shm_open(mkstr("Local\\."), 64, 1, &h) == ERROR_INVALID_PARAMETER);
  assert(stag_shm_open(mkstr("Local\\.."), 64, 1, &h) == ERROR_INVALID_PARAMETER);
  assert(stag_shm_open(mkstr("Local\\a/b"), 64, 1, &h) == ERROR_INVALID_PARAMETER);
  stag_str_t nul_name = stag_str_new((const uint8_t *)"Local\\abc\0def", 13);
  assert(stag_shm_open(nul_name, 64, 1, &h) == ERROR_INVALID_PARAMETER);
  assert(stag_shm_open(mkstr("Local\\stag-shm-missing-000000000000"), 64, 0, &h) == ERROR_FILE_NOT_FOUND);
  assert(stag_shm_open(mkstr("Local\\stag-shm-missing-000000000000"), 0, 0, &h) == ERROR_INVALID_PARAMETER);

  stag_str_t emsg = stag_shm_error(ERROR_FILE_NOT_FOUND);
  assert(stag_str_len(emsg) > 0);
}

static void test_multiprocess_win32_roundtrip_and_handles(void) {
  int64_t parent_h = 0;
  stag_str_t name = 0;
  const int64_t slab_len = 4096;
  assert(stag_shm_create(slab_len, &parent_h, &name) == 0);
  assert(stag_str_len(name) > 15 &&
         memcmp(stag_str_data(name), "Local\\stag-shm-", 15) == 0);

  /* Zero-initialized on creation. */
  for (int64_t i = 0; i < 128; ++i) {
    assert(stag_shm_get_u8(parent_h, i) == 0);
  }

  /* Write all 10 scalar types + string data. */
  stag_shm_set_f32(parent_h, 0, 12.5f);
  stag_shm_set_f64(parent_h, 8, -99.75);
  stag_shm_set_i32(parent_h, 16, 424242);
  stag_shm_set_i64(parent_h, 24, -123456789012345LL);
  stag_shm_set_u8(parent_h, 32, 0xFEu);
  stag_shm_set_u16(parent_h, 34, 65535u);
  stag_shm_set_i16(parent_h, 36, -32768);
  stag_shm_set_u32(parent_h, 40, 4294967295u);
  stag_shm_set_u64(parent_h, 48, UINT64_MAX);
  stag_shm_set_i8(parent_h, 56, -128);
  stag_shm_copy_from_string(parent_h, 64, mkstr("hello-from-parent"), 0, 17);

  /* Oversized open rejected cleanly. */
  int64_t bad_h = 0;
  assert(stag_shm_open(name, slab_len * 2, 0, &bad_h) != 0);

  /* Spawn child .exe opening by token name. */
  wchar_t exe_path[MAX_PATH];
  DWORD exe_len = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
  assert(exe_len > 0 && exe_len < MAX_PATH);

  wchar_t *wname = NULL;
  assert(utf8_to_wide(stag_str_data(name), stag_str_len(name), &wname) == 0);

  wchar_t cmdline[1024];
  int cn = swprintf(cmdline, sizeof cmdline / sizeof cmdline[0],
                    L"\"%ls\" --child \"%ls\" %lld",
                    exe_path, wname, (long long)slab_len);
  assert(cn > 0);
  free(wname);

  STARTUPINFOW si;
  PROCESS_INFORMATION pi;
  ZeroMemory(&si, sizeof si);
  si.cb = sizeof si;
  ZeroMemory(&pi, sizeof pi);

  BOOL ok = CreateProcessW(exe_path, cmdline, NULL, NULL, FALSE, 0,
                           NULL, NULL, &si, &pi);
  assert(ok);
  assert(WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0);
  DWORD exit_code = 1;
  assert(GetExitCodeProcess(pi.hProcess, &exit_code));
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  assert(exit_code == 0);

  /* Verify child's mutations in parent slab. */
  assert(stag_shm_get_f32(parent_h, 1024) == 98.25f);
  assert(stag_shm_get_f64(parent_h, 1032) == 31415.5);
  assert(stag_shm_get_i32(parent_h, 1040) == -7777);
  assert(stag_shm_get_i64(parent_h, 1048) == 9876543210123LL);
  assert(stag_shm_get_u8(parent_h, 1056) == 0xABu);

  stag_str_t blitted = stag_shm_copy_to_string(parent_h, 1100, 10);
  assert(stag_str_len(blitted) == 10 &&
         memcmp(stag_str_data(blitted), "ababcdefgh", 10) == 0);

  stag_str_t filled = stag_shm_copy_to_string(parent_h, 1200, 6);
  assert(stag_str_len(filled) == 6 &&
         memcmp(stag_str_data(filled), "WWWWWW", 6) == 0);

  /* Verify unlink_name no-op + clean close + kernel refcount destruction. */
  assert(stag_shm_unlink_name(parent_h) == 0);
  assert(stag_shm_close(parent_h) == 0);

  /* After all handles closed, named section object no longer exists. */
  int64_t after_h = 0;
  assert(stag_shm_open(name, slab_len, 0, &after_h) != 0);

  /* Verify zero leaked Win32 handles across 64 create+open_rw+open_ro+close
     cycles (192 section handles total; compare steady-state after warm-up). */
  for (int i = 0; i < 4; ++i) {
    int64_t ch = 0, rwh = 0, roh = 0;
    stag_str_t cname = 0;
    assert(stag_shm_create(4096, &ch, &cname) == 0);
    assert(stag_shm_open(cname, 4096, 1, &rwh) == 0);
    assert(stag_shm_open(cname, 4096, 0, &roh) == 0);
    assert(stag_shm_close(roh) == 0);
    assert(stag_shm_close(rwh) == 0);
    assert(stag_shm_close(ch) == 0);
  }
  DWORD handles_before = 0;
  assert(GetProcessHandleCount(GetCurrentProcess(), &handles_before));
  for (int i = 0; i < 64; ++i) {
    int64_t ch = 0, rwh = 0, roh = 0;
    stag_str_t cname = 0;
    assert(stag_shm_create(4096, &ch, &cname) == 0);
    assert(stag_shm_open(cname, 4096, 1, &rwh) == 0);
    assert(stag_shm_open(cname, 4096, 0, &roh) == 0);
    stag_shm_set_i32(rwh, 0, i);
    assert(stag_shm_get_i32(roh, 0) == i);
    assert(stag_shm_close(roh) == 0);
    assert(stag_shm_close(rwh) == 0);
    assert(stag_shm_close(ch) == 0);
  }
  DWORD handles_after = 0;
  assert(GetProcessHandleCount(GetCurrentProcess(), &handles_after));
  /* Allow tiny OS threadpool jitter, never proportional to 192 section handles. */
  assert(handles_after <= handles_before + 2);
}

int main(int argc, char **argv) {
  if (argc == 4 && strcmp(argv[1], "--child") == 0) {
    return run_child(argv[2], (int64_t)_strtoi64(argv[3], NULL, 10));
  }
  test_invalid_and_edge_cases();
  test_multiprocess_win32_roundtrip_and_handles();
  printf("SHM_WIN32_TESTS_OK\n");
  return 0;
}
