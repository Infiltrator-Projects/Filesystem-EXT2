/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef IFS_EXT2_NATIVE_H
#define IFS_EXT2_NATIVE_H
#include <infiltratr/filesystem_module_v2.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Linux statfs units are whole filesystem blocks. Common V2's volume query
 * still reports the physical size and free space in bytes. */
typedef struct {
    uint32_t type, block_bytes, name_max, fsid[2];
    uint32_t blocks, free_blocks, available_blocks, inodes, free_inodes;
} IfsExt2Statfs;

/* Optional EXT2-only suffix to the size-versioned metadata group. Ordinary
 * Common V2 consumers continue to read just the unmodified prefix. No private
 * xattr names, new group bits, exported symbols or on-disk fields are used.
 * Callers authorise requests before dispatching them, as for other operations.
 * Paths select the inode itself, including the final symlink. */
#define IFS_EXT2_NATIVE_TAG UINT32_C(0x32545845)
#define IFS_EXT2_NATIVE_VERSION 1u
#define IFS_EXT2_RESERVATION_DEFAULT 8u
#define IFS_EXT2_RESERVATION_MAX 1027u
typedef struct {
    IfsFsMetadataOpsV2 common;
    uint32_t tag, version;
    /* Concatenated NUL-terminated full names. A null buffer and zero capacity
     * query the exact byte count. A short buffer returns NO_SPACE and remains
     * untouched. Includes the final NUL in the count. */
    int (*list_xattr)(void *volume, const char *path, char *names,
                      uint32_t capacity, uint32_t *required);
    /* EXT2_IOC_GETVERSION and SETVERSION. The generation persists in i_generation. */
    int (*get_generation)(void *volume, const char *path, uint32_t *value);
    int (*set_generation)(void *volume, const char *path, uint32_t value);
    /* EXT2_IOC_GETRSVSZ and SETRSVSZ. Regular files only. Goals belong to
     * the mounted inode, in filesystem blocks. UNSUPPORTED maps to ENOTTY. */
    int (*get_reservation)(void *volume, const char *path, uint32_t *blocks);
    int (*set_reservation)(void *volume, const char *path, uint32_t blocks);
    int (*statfs)(void *volume, IfsExt2Statfs *out);
    /* Linux GETFLAGS exposes the user-visible mask. SETFLAGS type-filters
     * and preserves all structural bits, regardless of the input mask. */
    int (*get_flags)(void *volume, const char *path, uint32_t *flags);
    int (*set_flags)(void *volume, const char *path, uint32_t flags);
} IfsExt2NativeV2;

static inline const IfsExt2NativeV2 *ifs_ext2_native_v2(const IfsFsModuleApiV2 *api)
{
    const IfsFsGroupHeaderV2 *g;
    const IfsExt2NativeV2 *native;
    if (!api || api->abi_version!=IFS_FS_COMMON_ABI_V2 ||
        api->structure_bytes<sizeof(*api) || !ifs_fs_format_id_equal(api->format_id,"ext2"))
        return NULL;
    g=ifs_fs_group_v2(api,IFS_FS_GROUP_METADATA);
    if (!g || g->structure_bytes<sizeof(IfsExt2NativeV2) ||
        !ifs_fs_group_v2_callbacks_valid(g)) return NULL;
    native=(const IfsExt2NativeV2 *)(const void *)g;
    if (native->tag!=IFS_EXT2_NATIVE_TAG || native->version!=IFS_EXT2_NATIVE_VERSION ||
        !native->list_xattr || !native->get_generation || !native->set_generation ||
        !native->get_reservation || !native->set_reservation || !native->statfs ||
        !native->get_flags || !native->set_flags) return NULL;
    return native;
}
#ifdef __cplusplus
}
#endif
#endif
