/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../module/filesystem_partition_provider_v2.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do {if (!(x)) {fprintf(stderr,"line %d: %s\n",__LINE__,#x);return 1;}} while(0)
static uint8_t image[5u*1048576u], work[524288u];
static unsigned writes, barriers, fault;
static int read_bytes(void *ctx, uint64_t pos, void *out, uint32_t n)
{
    (void)ctx;
    if (pos>sizeof(image) || n>sizeof(image)-pos) return -1;
    memcpy(out,image+pos,n);
    if (fault==1u) ((uint8_t *)out)[0]^=1;
    return 0;
}
static int write_bytes(void *ctx, uint64_t pos, const void *in, uint32_t n)
{
    (void)ctx;
    if (pos>sizeof(image) || n>sizeof(image)-pos || fault==2u) return -1;
    memcpy(image+pos,in,n);
    ++writes;
    return 0;
}
static int sync_image(void *ctx) {(void)ctx; ++barriers; return fault==3u?-1:0;}
static int entropy(void *ctx, void *out, uint32_t n)
{
    (void)ctx;
    for (unsigned i=0;i<n;++i) ((uint8_t*)out)[i]=(uint8_t)(i/16u+1u);
    return fault==4u?-1:0;
}
static int profile(IfsFsFormatProfileV2 *p)
{
    p->minimum_bytes=512; p->recommended_bytes=1048576; p->maximum_bytes=2097152;
    return IFS_FS_OK;
}
static const IfsFsGroupHeaderV2 *groups(uint32_t id,uint32_t low,uint32_t high)
{
    static const IfsFsFormatProfileOpsV2 ops={
        {2,sizeof(ops),IFS_FS_GROUP_FORMAT_PROFILE,0,IFS_FS_FORMAT_PROFILE_DEFAULT},profile};
    return id==IFS_FS_GROUP_FORMAT_PROFILE && low<=2u && high>=2u ? &ops.header:NULL;
}
static const IfsPartitionModuleV2 module={
    {IFS_FS_COMMON_ABI_V2,sizeof(module),"demo",IFS_FS_PROFILE_HOSTED,
     IFS_FS_GROUP_BIT(IFS_FS_GROUP_FORMAT_PROFILE),groups},
    IFS_PARTITION_PROVIDER_V2};
int main(void)
{
    IfsFsModuleApiV2 old=module.base;
    old.structure_bytes=sizeof(old);
    CHECK(!ifs_fs_partition_v2(&old));
    CHECK(ifs_fs_partition_v2(&module.base)==&module);
    CHECK(ifs_pv2_crc((const uint8_t *)"123456789",9)==UINT32_C(0xcbf43926));
    for (uint32_t b=512;b<=65536;b*=2u) {
        IfsPartitionHostV2 host={sizeof(host),IFS_PARTITION_V2_EXCLUSIVE,sizeof(image),b,b,
            NULL,read_bytes,write_bytes,sync_image,entropy,work,sizeof(work),0};
        IfsPartitionV2 slots[2]={{0,1048576,"LD_A"},{0,2097152,"LD_B"}};
        CHECK(!module.plan_partition(&module.base,sizeof(image),b,0,slots));
        CHECK(!module.plan_partition(&module.base,sizeof(image),b,slots[0].offset+slots[0].bytes,slots+1));
        CHECK(slots[0].offset==1048576 && slots[1].offset==2097152);
        memset(image,0x5a,sizeof(image));
        for (fault=1;fault<=4;++fault) {
            writes=0;
            CHECK(module.create_partitions(&host,slots,2)==IFS_FS_IO_ERROR);
            CHECK(writes<=1 && image[0]==0x5a);
        }
        fault=writes=barriers=0;
        slots[1].offset=slots[0].offset;
        CHECK(module.create_partitions(&host,slots,2)!=0);
        slots[1].offset=2097152;
        slots[1].name[3]='A';
        CHECK(module.create_partitions(&host,slots,2)!=0);
        slots[1].name[3]='B';
        host.flags=0;
        CHECK(module.create_partitions(&host,slots,2)!=0);
        host.flags=IFS_PARTITION_V2_EXCLUSIVE;
        CHECK(!writes);
        CHECK(!module.create_partitions(&host,slots,2));
        CHECK(writes==2 && barriers==2 && image[450]==0xee && image[510]==0x55 && image[511]==0xaa);
        CHECK(!memcmp(image+b,"EFI PART",8) && !memcmp(image+sizeof(image)-b,"EFI PART",8));
        CHECK(!memcmp(image+2u*b,image+sizeof(image)-b-(b>16384u?b:16384u),16384));
        CHECK(image[1048576]==0x5a && image[4194303]==0x5a);
        slots[0].bytes=2097152u+b;
        CHECK(module.plan_partition(&module.base,sizeof(image),b,0,slots)!=0);
        slots[0].bytes=1048576;
        CHECK(module.plan_partition(&module.base,sizeof(image),b,UINT64_MAX-b+1u,slots)!=0);
    }
    return 0;
}
