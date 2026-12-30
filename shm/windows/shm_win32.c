#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include "../os/shm_internal.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ---- UTF-8 <-> UTF-16 helpers ---- */

static DWORD utf8_to_wide(const uint8_t *src, size_t src_len,
                          wchar_t **out_w) {
  if (src_len == 0 || src_len > (size_t)INT_MAX) return ERROR_INVALID_PARAMETER;
  if (memchr(src, 0, src_len) != NULL) return ERROR_INVALID_PARAMETER;
  int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                 (const char *)src, (int)src_len, NULL, 0);
  if (need <= 0) return GetLastError();
  wchar_t *w = malloc(((size_t)need + 1) * sizeof(wchar_t));
  if (!w) return ERROR_NOT_ENOUGH_MEMORY;
  int got = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                (const char *)src, (int)src_len, w, need);
  if (got <= 0) {
    DWORD err = GetLastError();
    free(w);
    return err;
  }
  w[got] = L'\0';
  *out_w = w;
  return 0;
}

static DWORD wide_to_utf8(const wchar_t *src, size_t src_len,
                          char **out_u8, size_t *out_len) {
  if (src_len == 0) {
    char *s = malloc(1);
    if (!s) return ERROR_NOT_ENOUGH_MEMORY;
    s[0] = '\0';
    *out_u8 = s;
    *out_len = 0;
    return 0;
  }
  if (src_len > (size_t)INT_MAX) return ERROR_INVALID_PARAMETER;
  int need = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                 src, (int)src_len, NULL, 0, NULL, NULL);
  if (need <= 0) return GetLastError();
  char *s = malloc((size_t)need + 1);
  if (!s) return ERROR_NOT_ENOUGH_MEMORY;
  int got = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                src, (int)src_len, s, need, NULL, NULL);
  if (got <= 0) {
    DWORD err = GetLastError();
    free(s);
    return err;
  }
  s[got] = '\0';
  *out_u8 = s;
  *out_len = (size_t)got;
  return 0;
}

/* ---- CSPRNG name generation ("Local\\stag-shm-" + 24 hex chars) ---- */

static DWORD generate_win32_shm_name(char utf8_out[40], wchar_t wide_out[40]) {
  static const char hex[] = "0123456789abcdef";
  static const char prefix[] = "Local\\stag-shm-";
  uint8_t rnd[12];
  NTSTATUS st = BCryptGenRandom(NULL, rnd, (ULONG)sizeof rnd,
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (st < 0) return ERROR_GEN_FAILURE;

  size_t pos = 0;
  for (size_t i = 0; i < sizeof prefix - 1; ++i) {
    utf8_out[pos] = prefix[i];
    wide_out[pos] = (wchar_t)prefix[i];
    ++pos;
  }
  for (size_t i = 0; i < sizeof rnd; ++i) {
    char hi = hex[(rnd[i] >> 4) & 0xfu];
    char lo = hex[rnd[i] & 0xfu];
    utf8_out[pos] = hi;
    wide_out[pos] = (wchar_t)hi;
    ++pos;
    utf8_out[pos] = lo;
    wide_out[pos] = (wchar_t)lo;
    ++pos;
  }
  utf8_out[pos] = '\0';
  wide_out[pos] = L'\0';
  return 0;
}

/* ---- Platform FFI entry points ---- */

stag_str_t stag_shm_error(int64_t code) {
  DWORD err = (DWORD)code;
  LPWSTR wmsg = NULL;
  DWORD n = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      NULL, err, 0, (LPWSTR)&wmsg, 0, NULL);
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
      stag_str_t res = stag_str_new((const uint8_t *)u8, u8_len);
      free(u8);
      return res;
    }
    free(u8);
  }
  char fallback[64];
  int flen = snprintf(fallback, sizeof fallback, "Win32 error %lu",
                      (unsigned long)err);
  if (flen < 0) return stag_str_new((const uint8_t *)"Win32 error", 11);
  return stag_str_new((const uint8_t *)fallback, (size_t)flen);
}

int64_t stag_shm_create(int64_t byte_len, int64_t *out_handle, stag_str_t *out_name) {
  if (byte_len <= 0) return ERROR_INVALID_PARAMETER;
  if ((uint64_t)byte_len > (uint64_t)SIZE_MAX) return ERROR_INVALID_PARAMETER;

  DWORD size_hi = (DWORD)((uint64_t)byte_len >> 32);
  DWORD size_lo = (DWORD)((uint64_t)byte_len & 0xFFFFFFFFu);

  char utf8_name[40];
  wchar_t wide_name[40];
  HANDLE mapping = NULL;
  for (int attempt = 0; attempt < 32; ++attempt) {
    DWORD gerr = generate_win32_shm_name(utf8_name, wide_name);
    if (gerr) return (int64_t)gerr;
    SetLastError(0);
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                  size_hi, size_lo, wide_name);
    if (!h) return (int64_t)GetLastError();
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
      CloseHandle(h);
      continue;
    }
    mapping = h;
    break;
  }
  if (!mapping) return ERROR_ALREADY_EXISTS;

  void *view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)byte_len);
  if (!view) {
    DWORD err = GetLastError();
    CloseHandle(mapping);
    return (int64_t)err;
  }

  struct stag_shm_slab *slab = calloc(1, sizeof *slab);
  if (!slab) {
    UnmapViewOfFile(view);
    CloseHandle(mapping);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  slab->base = (uint8_t *)view;
  slab->byte_len = (size_t)byte_len;
  slab->writable = 1;
  slab->is_creator = 1;
  slab->name_unlinked = 0;
  slab->name = NULL;
  slab->mapping = mapping;

  *out_handle = (int64_t)(intptr_t)slab;
  *out_name = stag_str_new((const uint8_t *)utf8_name, strlen(utf8_name));
  return 0;
}

int64_t stag_shm_open(stag_str_t name, int64_t byte_len, int64_t writable, int64_t *out_handle) {
  if (byte_len <= 0) return ERROR_INVALID_PARAMETER;
  if ((uint64_t)byte_len > (uint64_t)SIZE_MAX) return ERROR_INVALID_PARAMETER;

  const uint8_t *raw = stag_str_data(name);
  size_t n = stag_str_len(name);
  static const char prefix[] = "Local\\";
  const size_t prefix_len = sizeof prefix - 1;
  if (n <= prefix_len || n > 255) return ERROR_INVALID_PARAMETER;
  if (memchr(raw, 0, n) != NULL) return ERROR_INVALID_PARAMETER;
  if (memcmp(raw, prefix, prefix_len) != 0) return ERROR_INVALID_PARAMETER;
  const uint8_t *tail = raw + prefix_len;
  size_t tail_len = n - prefix_len;
  if (memchr(tail, '\\', tail_len) != NULL || memchr(tail, '/', tail_len) != NULL) {
    return ERROR_INVALID_PARAMETER;
  }
  if ((tail_len == 1 && tail[0] == '.') ||
      (tail_len == 2 && tail[0] == '.' && tail[1] == '.')) {
    return ERROR_INVALID_PARAMETER;
  }

  wchar_t *wname = NULL;
  DWORD werr = utf8_to_wide(raw, n, &wname);
  if (werr) return (int64_t)werr;

  DWORD access = writable ? FILE_MAP_ALL_ACCESS : FILE_MAP_READ;
  HANDLE mapping = OpenFileMappingW(access, FALSE, wname);
  DWORD open_err = mapping ? 0 : GetLastError();
  free(wname);
  if (!mapping) return (int64_t)(open_err ? open_err : ERROR_FILE_NOT_FOUND);

  void *view = MapViewOfFile(mapping, access, 0, 0, (SIZE_T)byte_len);
  if (!view) {
    DWORD err = GetLastError();
    CloseHandle(mapping);
    return (int64_t)(err ? err : ERROR_ACCESS_DENIED);
  }

  MEMORY_BASIC_INFORMATION mbi;
  if (VirtualQuery(view, &mbi, sizeof mbi) != sizeof mbi ||
      mbi.RegionSize < (SIZE_T)byte_len) {
    UnmapViewOfFile(view);
    CloseHandle(mapping);
    return ERROR_INVALID_PARAMETER;
  }

  struct stag_shm_slab *slab = calloc(1, sizeof *slab);
  if (!slab) {
    UnmapViewOfFile(view);
    CloseHandle(mapping);
    return ERROR_NOT_ENOUGH_MEMORY;
  }

  slab->base = (uint8_t *)view;
  slab->byte_len = (size_t)byte_len;
  slab->writable = writable ? 1 : 0;
  slab->is_creator = 0;
  slab->name_unlinked = 1;
  slab->name = NULL;
  slab->mapping = mapping;

  *out_handle = (int64_t)(intptr_t)slab;
  return 0;
}

int64_t stag_shm_unlink_name(int64_t handle) {
  /* Windows kernel refcounts named section objects automatically and removes
     the name as soon as all mapping handles are closed. */
  (void)handle;
  return 0;
}

int64_t stag_shm_close(int64_t handle) {
  struct stag_shm_slab *s = (struct stag_shm_slab *)(intptr_t)handle;
  if (!s) return 0;
  DWORD err = 0;
  if (s->base && !UnmapViewOfFile(s->base)) {
    err = GetLastError();
  }
  if (s->mapping && !CloseHandle(s->mapping) && !err) {
    err = GetLastError();
  }
  free(s);
  return (int64_t)err;
}
