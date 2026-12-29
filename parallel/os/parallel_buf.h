#ifndef STAG_PARALLEL_BUF_H
#define STAG_PARALLEL_BUF_H

#include <stag_ffi.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
  PARALLEL_MISSING = -1,
  PARALLEL_MAX_IPC_FRAME = 256 * 1024 * 1024
};

struct parallel_buf {
  uint8_t *data;
  size_t len;
  size_t cap;
};

struct parallel_cursor {
  const uint8_t *p;
  size_t left;
};

static inline void parallel_write_u32le_raw(uint8_t out[4], uint32_t v) {
  out[0] = (uint8_t)(v & 0xffu);
  out[1] = (uint8_t)((v >> 8) & 0xffu);
  out[2] = (uint8_t)((v >> 16) & 0xffu);
  out[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t parallel_read_u32le_raw(const uint8_t in[4]) {
  return (uint32_t)in[0]
       | ((uint32_t)in[1] << 8)
       | ((uint32_t)in[2] << 16)
       | ((uint32_t)in[3] << 24);
}

static inline uint64_t parallel_read_u64le_raw(const uint8_t in[8]) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) {
    v |= (uint64_t)in[i] << (8 * i);
  }
  return v;
}

static inline stag_str_t parallel_make_str(const char *s) {
  return stag_str_new((const uint8_t *)s, strlen(s));
}

int parallel_copy_text(const uint8_t *data, size_t n, char **out);
int parallel_str_to_cstr(stag_str_t value, char **out);
int parallel_cursor_read_u32le(struct parallel_cursor *c, uint32_t *out);
int parallel_cursor_read_field(struct parallel_cursor *c, char **out);
int parallel_buf_reserve(struct parallel_buf *b, size_t extra);

/* FFI buffer primitives */
int64_t parallel_buf_create(int64_t initial_cap);
void parallel_buf_free(int64_t h);
void parallel_buf_clear(int64_t h);
int64_t parallel_buf_len(int64_t h);
void parallel_buf_write_u8(int64_t h, int64_t v);
void parallel_buf_write_u16le(int64_t h, int64_t v);
void parallel_buf_write_u32le(int64_t h, int64_t v);
void parallel_buf_write_i64le(int64_t h, int64_t v);
void parallel_buf_write_uvarint(int64_t h, int64_t v);
void parallel_buf_write_svarint(int64_t h, int64_t v);
void parallel_buf_write_bytes(int64_t h, stag_str_t s);
int64_t parallel_buf_read_u8(int64_t h, int64_t pos);
int64_t parallel_buf_read_u16le(int64_t h, int64_t pos);
int64_t parallel_buf_read_u32le(int64_t h, int64_t pos);
int64_t parallel_buf_read_i64le(int64_t h, int64_t pos);
stag_str_t parallel_buf_read_bytes(int64_t h, int64_t pos, int64_t len);
stag_str_t parallel_buf_to_string(int64_t h);
void parallel_buf_set_string(int64_t h, stag_str_t s);

#endif
