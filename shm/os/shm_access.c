#include "shm_internal.h"

#include <string.h>

/* All bounds, closed-slab, and writability checks are performed in Stag before
   calling these [@@noalloc] helpers. Using memcpy avoids both strict-aliasing
   UB and unaligned pointer UB while compiling to a single load/store at -O2. */

uint8_t stag_shm_get_u8(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  return s->base[(size_t)byte_off];
}

void stag_shm_set_u8(int64_t handle, int64_t byte_off, uint8_t v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  s->base[(size_t)byte_off] = v;
}

int8_t stag_shm_get_i8(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  int8_t v = 0;
  memcpy(&v, s->base + (size_t)byte_off, sizeof v);
  return v;
}

void stag_shm_set_i8(int64_t handle, int64_t byte_off, int8_t v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memcpy(s->base + (size_t)byte_off, &v, sizeof v);
}

uint16_t stag_shm_get_u16(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  uint16_t v = 0;
  memcpy(&v, s->base + (size_t)byte_off, sizeof v);
  return v;
}

void stag_shm_set_u16(int64_t handle, int64_t byte_off, uint16_t v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memcpy(s->base + (size_t)byte_off, &v, sizeof v);
}

int16_t stag_shm_get_i16(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  int16_t v = 0;
  memcpy(&v, s->base + (size_t)byte_off, sizeof v);
  return v;
}

void stag_shm_set_i16(int64_t handle, int64_t byte_off, int16_t v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memcpy(s->base + (size_t)byte_off, &v, sizeof v);
}

uint32_t stag_shm_get_u32(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  uint32_t v = 0;
  memcpy(&v, s->base + (size_t)byte_off, sizeof v);
  return v;
}

void stag_shm_set_u32(int64_t handle, int64_t byte_off, uint32_t v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memcpy(s->base + (size_t)byte_off, &v, sizeof v);
}

int32_t stag_shm_get_i32(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  int32_t v = 0;
  memcpy(&v, s->base + (size_t)byte_off, sizeof v);
  return v;
}

void stag_shm_set_i32(int64_t handle, int64_t byte_off, int32_t v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memcpy(s->base + (size_t)byte_off, &v, sizeof v);
}

uint64_t stag_shm_get_u64(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  uint64_t v = 0;
  memcpy(&v, s->base + (size_t)byte_off, sizeof v);
  return v;
}

void stag_shm_set_u64(int64_t handle, int64_t byte_off, uint64_t v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memcpy(s->base + (size_t)byte_off, &v, sizeof v);
}

int64_t stag_shm_get_i64(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  int64_t v = 0;
  memcpy(&v, s->base + (size_t)byte_off, sizeof v);
  return v;
}

void stag_shm_set_i64(int64_t handle, int64_t byte_off, int64_t v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memcpy(s->base + (size_t)byte_off, &v, sizeof v);
}

float stag_shm_get_f32(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  float v = 0.0f;
  memcpy(&v, s->base + (size_t)byte_off, sizeof v);
  return v;
}

void stag_shm_set_f32(int64_t handle, int64_t byte_off, float v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memcpy(s->base + (size_t)byte_off, &v, sizeof v);
}

double stag_shm_get_f64(int64_t handle, int64_t byte_off) {
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  double v = 0.0;
  memcpy(&v, s->base + (size_t)byte_off, sizeof v);
  return v;
}

void stag_shm_set_f64(int64_t handle, int64_t byte_off, double v) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memcpy(s->base + (size_t)byte_off, &v, sizeof v);
}

void stag_shm_fill_zero(int64_t handle, int64_t byte_off, int64_t len) {
  if (len <= 0) return;
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memset(s->base + (size_t)byte_off, 0, (size_t)len);
}

void stag_shm_fill_u8(int64_t handle, int64_t byte_off, int64_t len, uint8_t v) {
  if (len <= 0) return;
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  memset(s->base + (size_t)byte_off, (int)v, (size_t)len);
}

void stag_shm_blit(int64_t src_handle, int64_t src_off,
                   int64_t dst_handle, int64_t dst_off, int64_t len) {
  if (len <= 0) return;
  const struct stag_shm_slab *src = (const struct stag_shm_slab *)(intptr_t)src_handle;
  struct stag_shm_slab *dst = (struct stag_shm_slab *)(intptr_t)dst_handle;
  memmove(dst->base + (size_t)dst_off, src->base + (size_t)src_off, (size_t)len);
}

void stag_shm_copy_from_string(int64_t handle, int64_t byte_off,
                               stag_str_t src, int64_t src_off, int64_t len) {
  if (len <= 0) return;
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  const uint8_t *data = stag_str_data(src);
  memcpy(s->base + (size_t)byte_off, data + (size_t)src_off, (size_t)len);
}

stag_str_t stag_shm_copy_to_string(int64_t handle, int64_t byte_off, int64_t len) {
  if (len <= 0) return stag_str_new((const uint8_t *)"", 0);
  const struct stag_shm_slab *s = (const struct stag_shm_slab *)(intptr_t)handle;
  return stag_str_new(s->base + (size_t)byte_off, (size_t)len);
}
