/* SPDX-License-Identifier: GPL-3.0-or-later
 * This driver owns its partition planner and GPT writer. Only its existing
 * module entry is exported. The caller supplies bounded I/O on the disk.
 */
#ifndef INFILTRATR_PARTITION_PROVIDER_V2_H
#define INFILTRATR_PARTITION_PROVIDER_V2_H
#include "filesystem_partition_v2.h"

static inline void ifs_pv2_put(uint8_t *dst, uint64_t v, unsigned bytes)
{
    for (unsigned i=0; i<bytes; ++i) {
        dst[i]=(uint8_t)v;
        v >>= 8u;
    }
}

static inline uint32_t ifs_pv2_crc(const uint8_t *data, uint32_t n)
{
    uint32_t c=UINT32_MAX;
    for (uint32_t i=0; i<n; ++i) {
        c ^= data[i];
        for (unsigned bit=0; bit<8u; ++bit)
            c=(c>>1u)^((c&1u)?UINT32_C(0xedb88320):0u);
    }
    return ~c;
}

static inline int ifs_pv2_equal(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i=0; i<n; ++i) if (a[i]!=b[i]) return 0;
    return 1;
}

static inline int ifs_pv2_position(uint64_t capacity, uint32_t sector,
    uint64_t end, const IfsPartitionV2 *slot, uint64_t *start)
{
    const uint64_t align=UINT64_C(1048576);
    if (!ifs_partition_workspace_v2(sector) || capacity%sector ||
        !slot || !slot->bytes || slot->bytes%sector || end%sector ||
        capacity<2u*align || !slot->name[0]) return IFS_FS_INVALID;
    size_t n=0;
    for (; n<sizeof(slot->name) && slot->name[n]; ++n) {
        unsigned char ch=(unsigned char)slot->name[n];
        if (ch<32u || ch>126u) return IFS_FS_INVALID;
    }
    if (n==sizeof(slot->name)) return IFS_FS_INVALID;
    const uint64_t limit=capacity-sector-(sector>16384u?sector:16384u);
    const uint64_t pad=end?(align-end%align)%align:align;
    if (end>limit || pad>limit-end || slot->bytes>limit-end-pad)
        return IFS_FS_NO_SPACE;
    *start=end+pad;
    return IFS_FS_OK;
}

static inline int ifs_provider_plan_partition_v2(const IfsFsModuleApiV2 *api,
    uint64_t capacity, uint32_t sector, uint64_t previous_end, IfsPartitionV2 *slot)
{
    if (!slot || !ifs_fs_partition_v2(api)) return IFS_FS_INVALID;
    const IfsFsFormatProfileOpsV2 *ops=(const IfsFsFormatProfileOpsV2 *)
        ifs_fs_group_v2(api,IFS_FS_GROUP_FORMAT_PROFILE);
#ifdef __cplusplus
    IfsFsFormatProfileV2 p{};
#else
    IfsFsFormatProfileV2 p={0};
#endif
    p.structure_bytes=sizeof(p);
    if (!ops || !ops->get_default || ops->get_default(&p)!=IFS_FS_OK ||
        !ifs_fs_format_profile_v2_valid(&p)) return IFS_FS_UNSUPPORTED;
    if (slot->bytes<p.minimum_bytes || (p.maximum_bytes && slot->bytes>p.maximum_bytes) ||
        (p.exact_block_bytes && slot->bytes%p.exact_block_bytes))
        return IFS_FS_INVALID;
    return ifs_pv2_position(capacity,sector,previous_end,slot,&slot->offset);
}

static inline void ifs_pv2_header(uint8_t *out, const uint8_t *id,
    uint32_t sector, uint64_t last, uint32_t crc, int backup)
{
    const uint64_t blocks=sector>16384u?1u:16384u/sector;
    ifs_pv2_put(out,UINT64_C(0x5452415020494645),8u); /* EFI PART */
    ifs_pv2_put(out+8,UINT32_C(0x10000),4u);
    ifs_pv2_put(out+12,92u,4u);
    ifs_pv2_put(out+24,backup?last:1u,8u);
    ifs_pv2_put(out+32,backup?1u:last,8u);
    ifs_pv2_put(out+40,2u+blocks,8u);
    ifs_pv2_put(out+48,last-blocks-1u,8u);
    for (unsigned j=0;j<16u;++j) out[56u+j]=id[j];
    ifs_pv2_put(out+72,backup?last-blocks:2u,8u);
    ifs_pv2_put(out+80,IFS_PARTITION_V2_LIMIT,4u);
    ifs_pv2_put(out+84,128u,4u);
    ifs_pv2_put(out+88,crc,4u);
    ifs_pv2_put(out+16,ifs_pv2_crc(out,92u),4u);
}

static inline int ifs_pv2_readback(const IfsPartitionHostV2 *host, uint64_t off,
    const uint8_t *expected, uint32_t n, uint8_t *actual)
{
    return host->read_at(host->context,off,actual,n)==0 &&
        ifs_pv2_equal(expected,actual,n);
}

static inline int ifs_provider_create_partitions_v2(const IfsPartitionHostV2 *host,
    const IfsPartitionV2 *slots, uint32_t count)
{
    if (!host || host->structure_bytes<sizeof(*host) || host->reserved ||
        host->flags!=IFS_PARTITION_V2_EXCLUSIVE || !host->read_at ||
        !host->write_at || !host->flush || !host->random_bytes || !host->workspace ||
        !slots || !count || count>IFS_PARTITION_V2_LIMIT) return IFS_FS_INVALID;
    const uint32_t sector=host->sector, work=ifs_partition_workspace_v2(sector);
    if (!work || host->workspace_bytes<work || host->physical_sector<sector ||
        !ifs_partition_workspace_v2(host->physical_sector)) return IFS_FS_INVALID;
    uint64_t end=0;
    for (uint32_t i=0; i<count; ++i) {
        uint64_t start=0;
        int rc=ifs_pv2_position(host->capacity,sector,end,&slots[i],&start);
        if (rc) return rc;
        if (start!=slots[i].offset) return IFS_FS_INVALID;
        for (uint32_t j=0; j<i; ++j) {
            unsigned k=0;
            while (slots[i].name[k] && slots[i].name[k]==slots[j].name[k]) ++k;
            if (slots[i].name[k]==slots[j].name[k]) return IFS_FS_EXISTS;
        }
        end=start+slots[i].bytes;
    }
    const uint32_t table=sector>16384u?sector:16384u;
    const uint32_t tail_size=table+sector, head_size=tail_size+sector;
    const uint64_t last=host->capacity/sector-1u;
    const uint64_t tail_at=host->capacity-tail_size;
    uint8_t *head=host->workspace, *entries=head+2u*sector;
    uint8_t *tail=head+head_size, *scratch=tail+tail_size;
    for (uint32_t i=0; i<head_size+tail_size; ++i) head[i]=0;
    /* Scratch holds the disk and partition identifiers until readback. */
    if (host->random_bytes(host->context,scratch,16u*(count+1u))) return IFS_FS_IO_ERROR;
    for (uint32_t i=0; i<=count; ++i) {
        uint8_t *guid=scratch+16u*i;
        guid[7]=(uint8_t)((guid[7]&15u)|64u);
        guid[8]=(uint8_t)((guid[8]&63u)|128u);
        for (uint32_t j=0; j<i; ++j)
            if (ifs_pv2_equal(guid,scratch+16u*j,16u)) return IFS_FS_INVALID;
    }
    head[448]=2u;
    head[450]=0xee;
    head[451]=head[452]=head[453]=0xff;
    ifs_pv2_put(head+454,1u,4u);
    ifs_pv2_put(head+458,last>UINT32_MAX?UINT32_MAX:last,4u);
    head[510]=0x55;
    head[511]=0xaa;
    for (uint32_t i=0; i<count; ++i) {
        const IfsPartitionV2 *s=&slots[i];
        uint8_t *e=entries+128u*i;
        /* Preserve the existing test-media data partition type. */
        ifs_pv2_put(e,UINT64_C(0x477284830fc63daf),8u);
        ifs_pv2_put(e+8,UINT64_C(0xe47d47d8693d798e),8u);
        for (unsigned j=0; j<16u; ++j) e[16u+j]=scratch[16u*(i+1u)+j];
        ifs_pv2_put(e+32,s->offset/sector,8u);
        ifs_pv2_put(e+40,(s->offset+s->bytes)/sector-1u,8u);
        for (unsigned j=0; s->name[j]; ++j) e[56u+2u*j]=(uint8_t)s->name[j];
    }
    uint32_t crc=ifs_pv2_crc(entries,16384u);
    ifs_pv2_header(head+sector,scratch,sector,last,crc,0);
    for (uint32_t i=0; i<table; ++i) tail[i]=entries[i];
    ifs_pv2_header(tail+table,scratch,sector,last,crc,1);
    /* The old primary remains untouched until the backup survives a barrier
     * and byte comparison. Verify both after publishing the primary. */
    if (host->write_at(host->context,tail_at,tail,tail_size) ||
        host->flush(host->context) ||
        !ifs_pv2_readback(host,tail_at,tail,tail_size,scratch) ||
        host->write_at(host->context,0u,head,head_size) ||
        host->flush(host->context) ||
        !ifs_pv2_readback(host,0u,head,head_size,scratch) ||
        !ifs_pv2_readback(host,tail_at,tail,tail_size,scratch))
        return IFS_FS_IO_ERROR;
    return IFS_FS_OK;
}

#define IFS_PARTITION_PROVIDER_V2 \
    IFS_PARTITION_V2_TAG, ifs_provider_plan_partition_v2, ifs_provider_create_partitions_v2
#endif
