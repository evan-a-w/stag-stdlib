#ifndef STAG_SHM_INTERNAL_H
#define STAG_SHM_INTERNAL_H

#include <stag_ffi.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

struct stag_shm_slab {
  uint8_t *base;
  size_t byte_len;
  int writable;
  int is_creator;
  int name_unlinked;
  char *name;
#ifdef _WIN32
  HANDLE mapping;
#else
  uint64_t registry_id;
#endif
};

/* Platform lifecycle (implemented in shm_posix.c / shm_win32.c) */
stag_str_t stag_shm_error(int64_t code);
int64_t stag_shm_create(int64_t byte_len, int64_t *out_handle, stag_str_t *out_name);
int64_t stag_shm_open(stag_str_t name, int64_t byte_len, int64_t writable, int64_t *out_handle);
int64_t stag_shm_unlink_name(int64_t handle);
int64_t stag_shm_close(int64_t handle);

/* Shared [@@noalloc] unboxed accessors & bulk ops (implemented in shm_access.c) */
uint8_t stag_shm_get_u8(int64_t handle, int64_t byte_off);
void stag_shm_set_u8(int64_t handle, int64_t byte_off, uint8_t v);
int8_t stag_shm_get_i8(int64_t handle, int64_t byte_off);
void stag_shm_set_i8(int64_t handle, int64_t byte_off, int8_t v);
uint16_t stag_shm_get_u16(int64_t handle, int64_t byte_off);
void stag_shm_set_u16(int64_t handle, int64_t byte_off, uint16_t v);
int16_t stag_shm_get_i16(int64_t handle, int64_t byte_off);
void stag_shm_set_i16(int64_t handle, int64_t byte_off, int16_t v);
uint32_t stag_shm_get_u32(int64_t handle, int64_t byte_off);
void stag_shm_set_u32(int64_t handle, int64_t byte_off, uint32_t v);
int32_t stag_shm_get_i32(int64_t handle, int64_t byte_off);
void stag_shm_set_i32(int64_t handle, int64_t byte_off, int32_t v);
uint64_t stag_shm_get_u64(int64_t handle, int64_t byte_off);
void stag_shm_set_u64(int64_t handle, int64_t byte_off, uint64_t v);
int64_t stag_shm_get_i64(int64_t handle, int64_t byte_off);
void stag_shm_set_i64(int64_t handle, int64_t byte_off, int64_t v);
float stag_shm_get_f32(int64_t handle, int64_t byte_off);
void stag_shm_set_f32(int64_t handle, int64_t byte_off, float v);
double stag_shm_get_f64(int64_t handle, int64_t byte_off);
void stag_shm_set_f64(int64_t handle, int64_t byte_off, double v);

void stag_shm_fill_zero(int64_t handle, int64_t byte_off, int64_t len);
void stag_shm_fill_u8(int64_t handle, int64_t byte_off, int64_t len, uint8_t v);
void stag_shm_blit(int64_t src_handle, int64_t src_off, int64_t dst_handle, int64_t dst_off, int64_t len);
void stag_shm_copy_from_string(int64_t handle, int64_t byte_off, stag_str_t src, int64_t src_off, int64_t len);
stag_str_t stag_shm_copy_to_string(int64_t handle, int64_t byte_off, int64_t len);

#endif
