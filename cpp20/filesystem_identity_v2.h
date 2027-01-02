/* SPDX-License-Identifier: GPL-3.0-or-later
 * Common V2 CORE identity extension. Keep this wire definition in sync with
 * Libraries/include/infiltratr/filesystem_identity_v2.h. An SDK pin need
 * not change to consume the optional tail. Existing clients see the exact
 * IfsFsCoreOpsV2 prefix and retain their original, strict probe semantics.
 */
#ifndef INFILTRATR_FILESYSTEM_IDENTITY_V2_H
#define INFILTRATR_FILESYSTEM_IDENTITY_V2_H
#include <infiltratr/filesystem_module_v2.h>

#define IFS_FS_IDENTITY_TAG_V2 UINT64_C(0x4946534944563201)
typedef struct {
    IfsFsCoreOpsV2 base;
    uint64_t identity_tag;
    /* Read-only, stateless. OK identifies the format_id only. It grants
     * no permission to mount, interpret allocation data or modify media.
     * NOT_FOUND is a negative vote. Other statuses are inconclusive. */
    int (*identify)(const IfsFsHostRuntimeV2 *);
} IfsFsIdentityCoreV2;

static inline const IfsFsIdentityCoreV2 *ifs_fs_identity_core_v2(const IfsFsCoreOpsV2 *core)
{
    if (!core || core->header.group_id != IFS_FS_GROUP_CORE ||
        core->header.abi_version != IFS_FS_GROUP_ABI_V2 ||
        core->header.structure_bytes < sizeof(IfsFsIdentityCoreV2))
        return NULL;
    const IfsFsIdentityCoreV2 *id = (const IfsFsIdentityCoreV2 *)core;
    return id->identity_tag == IFS_FS_IDENTITY_TAG_V2 && id->identify ? id : NULL;
}

/* A short medium cannot have a signature at this location. A failed
 * transfer within the medium must stay distinguishable from a non-match. */
static inline int ifs_id_read(const IfsFsHostRuntimeV2 *h, uint64_t at,
                              uint8_t *out, uint32_t bytes)
{
    if (!ifs_fs_host_v2_valid(h) || !(h->capabilities & IFS_FS_HOST_READ_ONLY))
        return IFS_FS_INVALID;
    if (at > h->volume_bytes || bytes > h->volume_bytes - at)
        return IFS_FS_NOT_FOUND;
    return ifs_fs_host_read_bytes_v2(h, at, out, bytes);
}

static inline uint16_t ifs_id_le16(const uint8_t *p)
{ return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static inline uint16_t ifs_id_be16(const uint8_t *p)
{ return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static inline uint32_t ifs_id_le32(const uint8_t *p)
{ return ifs_id_le16(p) | ((uint32_t)ifs_id_le16(p + 2) << 16); }
static inline uint32_t ifs_id_be32(const uint8_t *p)
{ return ((uint32_t)ifs_id_be16(p) << 16) | ifs_id_be16(p + 2); }
static inline int ifs_id_bytes(const uint8_t *p, const char *expected, unsigned n)
{
    for (unsigned i = 0; i < n; ++i)
        if (p[i] != (uint8_t)expected[i]) return 0;
    return 1;
}
#endif
