/* Standalone FFI + multi-process test suite for shm/posix/shm_posix.c & shm/os/shm_access.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "../os/shm_access.c"
#include "shm_posix.c"

#include <assert.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>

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

static void test_invalid_and_edge_cases(void) {
  int64_t h = 0;
  stag_str_t name = 0;
  assert(stag_shm_create(0, &h, &name) == EINVAL);
  assert(stag_shm_create(-16, &h, &name) == EINVAL);

  assert(stag_shm_open(mkstr(""), 64, 1, &h) == EINVAL);
  assert(stag_shm_open(mkstr("no-leading-slash"), 64, 1, &h) == EINVAL);
  assert(stag_shm_open(mkstr("/bad/nested"), 64, 1, &h) == EINVAL);
  assert(stag_shm_open(mkstr("/."), 64, 1, &h) == EINVAL);
  assert(stag_shm_open(mkstr("/.."), 64, 1, &h) == EINVAL);
  stag_str_t nul_name = stag_str_new((const uint8_t *)"/s-ab\0cd", 8);
  assert(stag_shm_open(nul_name, 64, 1, &h) == EINVAL);
  assert(stag_shm_open(mkstr("/s-definitely-missing-0000"), 64, 0, &h) == ENOENT);
  assert(stag_shm_open(mkstr("/s-definitely-missing-0000"), 0, 0, &h) == EINVAL);

  /* Error string helper works cleanly. */
  stag_str_t emsg = stag_shm_error(ENOENT);
  assert(stag_str_len(emsg) > 0);
}

static void test_scalars_and_bulk_ops(void) {
  int64_t h = 0;
  stag_str_t name = 0;
  assert(stag_shm_create(512, &h, &name) == 0);
  assert(stag_str_len(name) <= 25);
  assert(stag_str_data(name)[0] == '/');

  /* Zero-initialized on creation. */
  for (int64_t i = 0; i < 512; ++i) {
    assert(stag_shm_get_u8(h, i) == 0);
  }

  /* All 10 scalar types including unaligned raw offsets & extreme values. */
  stag_shm_set_u8(h, 0, 255u);
  stag_shm_set_i8(h, 1, -128);
  stag_shm_set_u16(h, 3, 65535u);
  stag_shm_set_i16(h, 5, -32768);
  stag_shm_set_u32(h, 9, 4294967295u);
  stag_shm_set_i32(h, 13, INT32_MIN);
  stag_shm_set_u64(h, 19, UINT64_MAX);
  stag_shm_set_i64(h, 27, INT64_MIN);
  stag_shm_set_f32(h, 37, 3.5f);
  stag_shm_set_f64(h, 43, -12.25);

  assert(stag_shm_get_u8(h, 0) == 255u);
  assert(stag_shm_get_i8(h, 1) == -128);
  assert(stag_shm_get_u16(h, 3) == 65535u);
  assert(stag_shm_get_i16(h, 5) == -32768);
  assert(stag_shm_get_u32(h, 9) == 4294967295u);
  assert(stag_shm_get_i32(h, 13) == INT32_MIN);
  assert(stag_shm_get_u64(h, 19) == UINT64_MAX);
  assert(stag_shm_get_i64(h, 27) == INT64_MIN);
  assert(stag_shm_get_f32(h, 37) == 3.5f);
  assert(stag_shm_get_f64(h, 43) == -12.25);

  /* Bulk ops: fill_u8, fill_zero, overlapping forward & backward blit, strings. */
  stag_shm_fill_u8(h, 100, 10, (uint8_t)'X');
  stag_str_t s1 = stag_shm_copy_to_string(h, 100, 10);
  assert(stag_str_len(s1) == 10 && memcmp(stag_str_data(s1), "XXXXXXXXXX", 10) == 0);

  stag_shm_fill_zero(h, 102, 4);
  assert(stag_shm_get_u8(h, 101) == (uint8_t)'X');
  assert(stag_shm_get_u8(h, 102) == 0);
  assert(stag_shm_get_u8(h, 105) == 0);
  assert(stag_shm_get_u8(h, 106) == (uint8_t)'X');

  /* Zero-length bulk ops are safe no-ops. */
  stag_shm_fill_zero(h, 0, 0);
  stag_shm_fill_u8(h, 0, 0, 99u);
  stag_shm_blit(h, 0, h, 0, 0);
  stag_shm_copy_from_string(h, 0, mkstr("abc"), 0, 0);
  stag_str_t empty = stag_shm_copy_to_string(h, 0, 0);
  assert(stag_str_len(empty) == 0);

  /* Overlapping forward & backward blit. */
  stag_shm_copy_from_string(h, 200, mkstr("abcdefghij"), 0, 10);
  stag_shm_blit(h, 200, h, 202, 8);
  stag_str_t fwd = stag_shm_copy_to_string(h, 200, 10);
  assert(stag_str_len(fwd) == 10 && memcmp(stag_str_data(fwd), "ababcdefgh", 10) == 0);

  stag_shm_blit(h, 202, h, 200, 8);
  stag_str_t bwd = stag_shm_copy_to_string(h, 200, 10);
  assert(stag_str_len(bwd) == 10 && memcmp(stag_str_data(bwd), "abcdefghgh", 10) == 0);

  /* Oversized open rejected (exceeds 4 KiB & 16 KiB OS page sizes; prevents SIGBUS). */
  int64_t bad_h = 0;
  assert(stag_shm_open(name, 131072, 0, &bad_h) == EINVAL);

  assert(stag_shm_close(h) == 0);
  /* Name unlinked on creator close. */
  assert(stag_shm_open(name, 512, 0, &bad_h) == ENOENT);
}

static void test_multiprocess_roundtrip_and_unlink_seal(void) {
  int64_t parent_h = 0;
  stag_str_t name = 0;
  assert(stag_shm_create(4096, &parent_h, &name) == 0);

  stag_shm_set_f32(parent_h, 0, 12.5f);
  stag_shm_set_f64(parent_h, 8, -99.75);
  stag_shm_set_i32(parent_h, 16, 424242);
  stag_shm_set_i64(parent_h, 24, -123456789012345LL);
  stag_shm_copy_from_string(parent_h, 64, mkstr("hello-from-parent"), 0, 17);

  pid_t child = fork();
  assert(child >= 0);
  if (child == 0) {
    int64_t rw = 0, ro = 0;
    assert(stag_shm_open(name, 4096, 1, &rw) == 0);
    assert(stag_shm_open(name, 4096, 0, &ro) == 0);

    assert(stag_shm_get_f32(ro, 0) == 12.5f);
    assert(stag_shm_get_f64(ro, 8) == -99.75);
    assert(stag_shm_get_i32(ro, 16) == 424242);
    assert(stag_shm_get_i64(ro, 24) == -123456789012345LL);
    stag_str_t got = stag_shm_copy_to_string(ro, 64, 17);
    assert(stag_str_len(got) == 17 && memcmp(stag_str_data(got), "hello-from-parent", 17) == 0);

    /* Mutate disjoint region in child. */
    stag_shm_set_f32(rw, 1024, 98.25f);
    stag_shm_set_i64(rw, 1032, 777888999LL);
    stag_shm_copy_from_string(rw, 1040, mkstr("child-ok!"), 0, 9);

    /* Verify visible through ro immediately. */
    assert(stag_shm_get_f32(ro, 1024) == 98.25f);
    assert(stag_shm_get_i64(ro, 1032) == 777888999LL);

    assert(stag_shm_close(ro) == 0);
    assert(stag_shm_close(rw) == 0);
    _exit(0);
  }

  int status = 0;
  assert(waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

  /* Parent observes child mutations directly without copies. */
  assert(stag_shm_get_f32(parent_h, 1024) == 98.25f);
  assert(stag_shm_get_i64(parent_h, 1032) == 777888999LL);
  stag_str_t child_msg = stag_shm_copy_to_string(parent_h, 1040, 9);
  assert(stag_str_len(child_msg) == 9 && memcmp(stag_str_data(child_msg), "child-ok!", 9) == 0);

  /* Open a sibling handle, then seal via unlink_name: further opens fail,
     existing mappings stay coherent. */
  int64_t sibling = 0;
  assert(stag_shm_open(name, 4096, 1, &sibling) == 0);
  assert(stag_shm_unlink_name(parent_h) == 0);
  assert(stag_shm_unlink_name(parent_h) == 0); /* idempotent */

  int64_t blocked = 0;
  assert(stag_shm_open(name, 4096, 0, &blocked) == ENOENT);

  stag_shm_set_i32(sibling, 2048, 55555);
  assert(stag_shm_get_i32(parent_h, 2048) == 55555);

  assert(stag_shm_close(sibling) == 0);
  assert(stag_shm_close(parent_h) == 0);
}

static void test_open_ro_prot_read_hardware_fault(void) {
  int64_t parent_h = 0;
  stag_str_t name = 0;
  assert(stag_shm_create(4096, &parent_h, &name) == 0);
  stag_shm_set_u8(parent_h, 0, 0x5Au);

  pid_t child = fork();
  assert(child >= 0);
  if (child == 0) {
    int64_t ro = 0;
    assert(stag_shm_open(name, 4096, 0, &ro) == 0);
    assert(stag_shm_get_u8(ro, 0) == 0x5Au);
    /* Attempting raw write to PROT_READ mapping MUST trigger SIGSEGV (or SIGBUS). */
    stag_shm_set_u8(ro, 0, 0xAAu);
    _exit(0);
  }

  int status = 0;
  assert(waitpid(child, &status, 0) == child);
  assert(WIFSIGNALED(status) && (WTERMSIG(status) == SIGSEGV || WTERMSIG(status) == SIGBUS));
  /* Parent's byte must remain untouched. */
  assert(stag_shm_get_u8(parent_h, 0) == 0x5Au);
  assert(stag_shm_close(parent_h) == 0);
}

static void test_atexit_cleanup_no_leaks(void) {
  int pipefd[2];
  assert(pipe(pipefd) == 0);

  pid_t child = fork();
  assert(child >= 0);
  if (child == 0) {
    close(pipefd[0]);
    int64_t h = 0;
    stag_str_t name = 0;
    assert(stag_shm_create(4096, &h, &name) == 0);
    const uint8_t *s = stag_str_data(name);
    size_t n = stag_str_len(name);
    ssize_t w = write(pipefd[1], s, n);
    assert(w == (ssize_t)n);
    close(pipefd[1]);
    /* Intentionally DO NOT call stag_shm_close; normal exit(0) triggers atexit cleanup! */
    exit(0);
  }

  close(pipefd[1]);
  char leaked_name[64];
  ssize_t r = read(pipefd[0], leaked_name, sizeof leaked_name - 1);
  close(pipefd[0]);
  assert(r > 0);
  leaked_name[r] = '\0';

  int status = 0;
  assert(waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

  /* Confirm atexit unlinked the child's slab name! */
  int64_t probe = 0;
  assert(stag_shm_open(mkstr(leaked_name), 4096, 0, &probe) == ENOENT);
}

int main(void) {
  test_invalid_and_edge_cases();
  test_scalars_and_bulk_ops();
  test_multiprocess_roundtrip_and_unlink_seal();
  test_open_ro_prot_read_hardware_fault();
  test_atexit_cleanup_no_leaks();
  printf("SHM_POSIX_TESTS_OK\n");
  return 0;
}
