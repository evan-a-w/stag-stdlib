#include "parallel_buf.h"

#include <errno.h>
#include <stdlib.h>

int parallel_copy_text(const uint8_t *data, size_t n, char **out) {
  if (n > 0 && memchr(data, 0, n)) return EINVAL;
  char *s = malloc(n + 1);
  if (!s) return ENOMEM;
  if (n > 0) memcpy(s, data, n);
  s[n] = 0;
  *out = s;
  return 0;
}

int parallel_str_to_cstr(stag_str_t value, char **out) {
  return parallel_copy_text(stag_str_data(value), stag_str_len(value), out);
}

int parallel_cursor_read_u32le(struct parallel_cursor *c, uint32_t *out) {
  if (c->left < 4) return EINVAL;
  *out = parallel_read_u32le_raw(c->p);
  c->p += 4;
  c->left -= 4;
  return 0;
}

int parallel_cursor_read_field(struct parallel_cursor *c, char **out) {
  uint32_t n = 0;
  int err = parallel_cursor_read_u32le(c, &n);
  if (err) return err;
  if ((size_t)n > c->left) return EINVAL;
  err = parallel_copy_text(c->p, (size_t)n, out);
  c->p += (size_t)n;
  c->left -= (size_t)n;
  return err;
}

/* ---- Reusable zero-GC-allocation byte buffers ---- */

int parallel_buf_reserve(struct parallel_buf *b, size_t extra) {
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
  if (parallel_buf_reserve(b, 1)) abort();
  b->data[b->len++] = (uint8_t)(v & 0xff);
}

void parallel_buf_write_u16le(int64_t h, int64_t v) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (parallel_buf_reserve(b, 2)) abort();
  uint16_t u = (uint16_t)v;
  b->data[b->len++] = (uint8_t)(u & 0xffu);
  b->data[b->len++] = (uint8_t)((u >> 8) & 0xffu);
}

void parallel_buf_write_u32le(int64_t h, int64_t v) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (parallel_buf_reserve(b, 4)) abort();
  parallel_write_u32le_raw(b->data + b->len, (uint32_t)v);
  b->len += 4;
}

void parallel_buf_write_i64le(int64_t h, int64_t v) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (parallel_buf_reserve(b, 8)) abort();
  uint64_t u = (uint64_t)v;
  for (int i = 0; i < 8; ++i) b->data[b->len++] = (uint8_t)((u >> (8 * i)) & 0xffu);
}

void parallel_buf_write_uvarint(int64_t h, int64_t v) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  if (parallel_buf_reserve(b, 10)) abort();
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

void parallel_buf_write_bytes(int64_t h, stag_str_t s) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  size_t n = stag_str_len(s);
  if (n == 0) return;
  if (parallel_buf_reserve(b, n)) abort();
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
  return (int64_t)parallel_read_u32le_raw(b->data + (size_t)pos);
}

int64_t parallel_buf_read_i64le(int64_t h, int64_t pos) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  return (int64_t)parallel_read_u64le_raw(b->data + (size_t)pos);
}

stag_str_t parallel_buf_read_bytes(int64_t h, int64_t pos, int64_t len) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  if (len <= 0) return stag_str_new((const uint8_t *)"", 0);
  return stag_str_new(b->data + (size_t)pos, (size_t)len);
}

stag_str_t parallel_buf_to_string(int64_t h) {
  const struct parallel_buf *b = (const struct parallel_buf *)(intptr_t)h;
  if (b->len == 0) return stag_str_new((const uint8_t *)"", 0);
  return stag_str_new(b->data, b->len);
}

void parallel_buf_set_string(int64_t h, stag_str_t s) {
  struct parallel_buf *b = (struct parallel_buf *)(intptr_t)h;
  b->len = 0;
  size_t n = stag_str_len(s);
  if (n == 0) return;
  if (parallel_buf_reserve(b, n)) abort();
  memcpy(b->data, stag_str_data(s), n);
  b->len = n;
}
