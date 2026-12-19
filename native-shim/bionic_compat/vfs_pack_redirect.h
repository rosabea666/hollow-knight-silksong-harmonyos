#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Registers HarmonyOS HSP resourceDir roots (`pack_dirs[i]/aa/...`) so any
 * Bionic POSIX file/stat/dir call targeting `<files_dir>/aa/...` transparently
 * resolves to the backing HSP file without relying on cross-container symlinks.
 */
void b_vfs_register_packs(const char* files_dir, const char* const* pack_dirs, size_t num_packs);

/**
 * Resolves `in_path` into `out_buf` if it matches `<files_dir>/aa/...` and a
 * matching file (or directory when `allow_dir != 0`) exists in the pack index.
 * Returns `out_buf` when redirected, or `in_path` otherwise.
 */
const char* b_vfs_resolve_path(const char* in_path, char* out_buf, size_t out_sz, int allow_dir);

size_t b_vfs_get_file_count(void);
size_t b_vfs_get_override_count(void);

#ifdef __cplusplus
}
#endif
