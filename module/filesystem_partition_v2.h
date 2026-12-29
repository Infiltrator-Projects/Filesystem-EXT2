/* SPDX-License-Identifier: GPL-3.0-or-later
 * Optional tail of the single Common V2 module descriptor. No extra export.
 * The application selects and confirms the disk. This filesystem driver
 * supplies both partition operations. No call implies permission to format. */
#ifndef INFILTRATR_FILESYSTEM_PARTITION_V2_H
#define INFILTRATR_FILESYSTEM_PARTITION_V2_H
#include <infiltratr/filesystem_module_v2.h>
#ifdef __cplusplus
extern "C" {
#endif

#define IFS_PARTITION_V2_TAG UINT64_C(0x4946535054563201)
#define IFS_PARTITION_V2_LIMIT 128u
#define IFS_PARTITION_V2_EXCLUSIVE 1u

typedef struct {
    uint64_t offset, bytes;
    char name[37]; /* Unique printable ASCII GPT label, zero terminated. */
} IfsPartitionV2;

/* All offsets are in bytes from the beginning of the confirmed disk.
 * The host must enforce bounds on every transfer, return zero only on
 * complete success, and implement a durable flush. No path crosses the ABI.
 * The workspace is writable, disjoint from arguments and held for one call. */
typedef struct {
    uint32_t structure_bytes, flags;
    uint64_t capacity;
    uint32_t sector, physical_sector;
    void *context;
    int (*read_at)(void *, uint64_t, void *, uint32_t);
    int (*write_at)(void *, uint64_t, const void *, uint32_t);
    int (*flush)(void *);
    int (*random_bytes)(void *, void *, uint32_t);
    unsigned char *workspace;
    uint32_t workspace_bytes;
    uint32_t reserved;
} IfsPartitionHostV2;

typedef struct {
    IfsFsModuleApiV2 base;
    uint64_t partition_tag;
    /* Call the selected module once per slot. The caller supplies its own
     * capacity limit, requested length and name, and the end of the previous
     * slot (zero initially). The module verifies its default format profile.
     * Use the returned offset and length unchanged. */
    int (*plan_partition)(const IfsFsModuleApiV2 *, uint64_t capacity,
        uint32_t sector, uint64_t previous_end, IfsPartitionV2 *slot);
    /* A single selected module validates and writes the whole mixed table.
     * Failure after the first transfer is potentially destructive. Stop and
     * report it. Never retry a write or invoke a formatter on failure. */
    int (*create_partitions)(const IfsPartitionHostV2 *,
        const IfsPartitionV2 *slots, uint32_t count);
} IfsPartitionModuleV2;

static inline const IfsPartitionModuleV2 *
ifs_fs_partition_v2(const IfsFsModuleApiV2 *api)
{
    if (!api || api->abi_version != IFS_FS_COMMON_ABI_V2 ||
        api->structure_bytes < sizeof(IfsPartitionModuleV2) ||
        !(api->group_mask & IFS_FS_GROUP_BIT(IFS_FS_GROUP_FORMAT_PROFILE)) ||
        !api->query_group) return NULL;
    const IfsPartitionModuleV2 *ops = (const IfsPartitionModuleV2 *)api;
    return ops->partition_tag == IFS_PARTITION_V2_TAG && ops->plan_partition &&
           ops->create_partitions ? ops : NULL;
}

/* Space for primary, backup and independent read-back buffers. */
static inline uint32_t ifs_partition_workspace_v2(uint32_t sector)
{
    if (sector < 512u || sector > 65536u || (sector & (sector - 1u))) return 0u;
    return 5u * sector + 3u * (sector > 16384u ? sector : 16384u);
}
#ifdef __cplusplus
}
#endif
#endif
