// SPDX-License-Identifier: GPL-3.0-or-later
#include "metadata.hpp"
#include "../module/filesystem_partition_provider_v2.h"

#include "filesystem_identity_v2.h"
namespace ext2 {
static int query(void *id,IfsFsVolumeInfoV2 *out) {
    return session(id,[&](Volume &v){return v.describe(out);});
}
// Linux 2.6.32 ext2_statfs uses an estimate for reporting overhead.
// Allocation uses real bitmap ownership, including reserved GDT pages.
static int statfs(void *id,IfsExt2Statfs *out) {
    if (!out) return invalid;
    return session(id,[&](Volume &v){
        Mutation tx(v);
        U64 overhead=v.first+U64(v.groups)*(2+v.tableBlocks),blocks=0,inodes=0;
        for (U32 i=0;i<v.groups;++i) {
            Group g;
            EXT_TRY(g.load(tx,i));
            if (v.hasSuper(i)) overhead+=1+v.descriptors;
            blocks+=u16(g.d+12);
            inodes+=u16(g.d+14);
        }
        if (v.policy.flags&IFS_EXT2_MINIX_DF) overhead=0;
        if (overhead>v.blocks || blocks>v.blocks || inodes>v.inodes) return corrupt;
        U32 reserved=u32(v.super+8);
        *out={0xef53,v.bs,255,{u32(v.super+104)^u32(v.super+112),
              u32(v.super+108)^u32(v.super+116)},U32(v.blocks-overhead),U32(blocks),
              blocks>reserved ? U32(blocks-reserved) : 0,v.inodes,U32(inodes)};
        return ok;
    });
}
static int label(void *id,char *dst,U32 cap,U32 *bytes) {
    if (!bytes || !dst) return invalid;
    *bytes=0;
    return session(id,[&](Volume &v){
        const char *s=reinterpret_cast<char *>(v.super+120);
        U32 len=strnlen(s,16);
        if (cap<=len) return full;
        memcpy(dst,s,len);
        dst[len]=0;
        *bytes=len;
        return ok;
    });
}
static int setLabel(void *id,const char *s) {
    if (!s || strnlen(s,17)>16) return invalid;
    return mutate(id,[&](Mutation &tx){
        if (!tx.v.revision) return unsupported;
        memset(tx.sb+120,0,16);
        memcpy(tx.sb+120,s,strlen(s));
        // Match the label on every native copy. In sparse groups the
        // first block may instead be a live bitmap.
        for (U32 g=1;g<tx.v.groups;++g) if (tx.v.hasSuper(g)) {
            Page *copy;
            EXT_TRY(tx.page(tx.v.start(g),copy));
            Byte *sb=copy->bytes();
            if (u16(sb+56)!=0xef53 || memcmp(sb+104,tx.sb+104,16)) return corrupt;
            memcpy(sb+120,tx.sb+120,16);
            copy->kind=Kind::summary;
        }
        return ok;
    });
}
static int sync(void *id) { return session(id,[](Volume &v){return v.flush();}); }
static int resize(void *id,U64 bytes,U32 flags) {
    return session(id,[&](Volume &v){return resizeVolume(v,bytes,flags);});
}
static int diagnose(void *id,U32 flags,U64 *out,bool deep,bool fix) {
    if (!out || flags) return invalid;
    *out=0;
    return session(id,[&](Volume &v){
        if (fix) EXT_TRY(v.writable());
        v.checked=false;
        int rc=Audit(v,false,deep).run();
        if (rc!=corrupt) return rc;
        if (fix) {
            EXT_TRY(Audit(v,true,false,true).run());
            v.checked=false;
            EXT_TRY(Audit(v,false,false).run());
        }
        *out=1;
        return ok;
    });
}
static int check(void *id,U32 flags,U64 *out) { return diagnose(id,flags,out,false,false); }
static int repair(void *id,U32 flags,U64 *out) { return diagnose(id,flags,out,false,true); }
static int scrub(void *id,U32 flags,U64 *out) { return diagnose(id,flags,out,true,false); }
static int discard(void *id,U64 pos,U64 len) {
    return session(id,[&](Volume &v){return trim(v,pos,len);});
}
static int allocation(void *id,U64 pos,IfsFsAllocationRangeV2 *out,U32 cap,U32 *count) {
    if (!count) return invalid;
    *count=0;
    return session(id,[&](Volume &v){return space(v,pos,out,cap,count);});
}
static int mapFile(void *id,const char *path,U64 first,IfsFsExtentV2 *out,U32 cap,U32 *count) {
    if (!count) return invalid;
    *count=0;
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        return extents(tx,n,first,out,cap,count);
    });
}
static int plan(void *id,const char *path,U32 policy,void **out) {
    if (!out) return invalid;
    *out=nullptr;
    if (!path || strcmp(path,"/") || (policy && policy!=10)) return unsupported;
    return session(id,[&](Volume &v){
        if (v.plan || v.handles) return busy;
        void *mem=v.allocate(sizeof(Plan));
        if (!mem) return oom;
        v.plan=new(mem) Plan{token(),nullptr,false,u32(v.super+12),false};
        int rc=buildPlan(v,policy);
        if (rc) releasePlan(v);
        else *out=reinterpret_cast<void *>(v.plan->id);
        return rc;
    });
}
static bool matches(Volume &v,void *p) {
    return v.plan && v.plan->id==reinterpret_cast<uintptr_t>(p);
}
static int execute(void *id,void *p,U64 *bytes) {
    if (!bytes) return invalid;
    *bytes=0;
    return session(id,[&](Volume &v){return matches(v,p) ? relocate(v,bytes) : invalid;});
}
static int verify(void *id,void *p) {
    return session(id,[&](Volume &v){return matches(v,p) ? verifyMoves(v) : invalid;});
}
static int recover(void *id,U32 flags,U64 *count) {
    if (!count || flags) return invalid;
    *count=0;
    return session(id,[&](Volume &v){
        *count=v.recovered;
        v.recovered=false;
        return ok;
    });
}
static void release(void *id,void *p) {
    session(id,[&](Volume &v){
        if (matches(v,p)) releasePlan(v);
        return ok;
    },true);
}
static int partition(const IfsFsModuleApiV2 *api,U64 capacity,U32 sector,U64 end,
                     IfsPartitionV2 *s) {
    if (!s) return invalid;
    if (sector>standard.block_bytes) return unsupported;
    Geometry g;
    EXT_TRY(ifs_provider_plan_partition_v2(api,capacity,sector,end,s));
    return layout(g,s->bytes,standard);
}
static int identify_format_v2(const IfsFsHostRuntimeV2 *h)
{
    uint8_t b[104];
    int rc = ifs_id_read(h, 1024u, b, sizeof b);
    if (rc) return rc;
    if (ifs_id_le16(b+56) != 0xef53u) return IFS_FS_NOT_FOUND;
    const uint32_t compat = ifs_id_le32(b+92);
    const uint32_t incompat = ifs_id_le32(b+96), ro = ifs_id_le32(b+100);
    /* Extents, 64-bit descriptors, flex groups, checksum seed and the
     * other ext4-only features distinguish the shared ext superblock.
     * NEEDS_RECOVERY is a state bit, never a format discriminator. */
    const int modern = (incompat & 0x3f7c0u) || (ro & 0x1b778u) || (compat & 0x1e00u);
    return !(compat & 4u) && !modern ? IFS_FS_OK : IFS_FS_NOT_FOUND;
}

static const IfsFsIdentityCoreV2 core{
    {
        {2,sizeof(core),IFS_FS_GROUP_CORE,0,IFS_FS_CORE_ALL},
            probe,mount,unmount,stat,list,read,write,create,remove,rename,truncate
    },
    IFS_FS_IDENTITY_TAG_V2, identify_format_v2
};
static const IfsFsHandlesV2 handles{{2,sizeof(handles),IFS_FS_GROUP_HANDLES,0,IFS_FS_HANDLE_ALL},
    openFile,closeFile,readFile,writeFile,resizeFile,syncFile,openDir,nextDir,closeDir};
static const IfsExt2NativeV2 meta{
    {{2,sizeof(meta),IFS_FS_GROUP_METADATA,0,IFS_FS_META_ALL},
     getMetadata,setMetadata,symlink,readlink,hardlink,getAttr,setAttr,getAcl,setAcl},
    IFS_EXT2_NATIVE_TAG,IFS_EXT2_NATIVE_VERSION,
    listAttr,getGeneration,setGeneration,getReservation,setReservation,statfs,getFlags,setFlags};
static const IfsFsVolumeOpsV2 vol{{2,sizeof(vol),IFS_FS_GROUP_VOLUME,0,IFS_FS_VOLUME_ALL},
    query,label,setLabel,sync,resize,check,repair,scrub,discard,mkfs};
static const IfsFsDefragOpsV2 defrag{{2,sizeof(defrag),IFS_FS_GROUP_DEFRAG,0,IFS_FS_DEFRAG_ALL},
    mapFile,plan,execute,verify,recover,release};
static const IfsFsAllocationOpsV2 ranges{
    {2,sizeof(ranges),IFS_FS_GROUP_ALLOCATION,0,IFS_FS_ALLOCATION_ALL},allocation};
static const IfsFsFormatProfileOpsV2 defaults{
    {2,sizeof(defaults),IFS_FS_GROUP_FORMAT_PROFILE,0,IFS_FS_FORMAT_PROFILE_DEFAULT},profile};
static const IfsFsGroupHeaderV2 *group(U32 id,U32 low,U32 high) {
    if (low>2 || high<2) return nullptr;
    switch (id) {
        case IFS_FS_GROUP_CORE: return &core.base.header;
        case IFS_FS_GROUP_HANDLES: return &handles.header;
        case IFS_FS_GROUP_METADATA: return &meta.common.header;
        case IFS_FS_GROUP_VOLUME: return &vol.header;
        case IFS_FS_GROUP_DEFRAG: return &defrag.header;
        case IFS_FS_GROUP_ALLOCATION: return &ranges.header;
        case IFS_FS_GROUP_FORMAT_PROFILE: return &defaults.header;
        default: return nullptr;
    }
}
constexpr U64 mask=IFS_FS_GROUP_ALL&~(IFS_FS_GROUP_BIT(IFS_FS_GROUP_STREAMS)|
                                      IFS_FS_GROUP_BIT(IFS_FS_GROUP_SNAPSHOTS));
static const IfsPartitionModuleV2 descriptor{
    {2,sizeof(IfsPartitionModuleV2),"ext2",
     IFS_FS_PROFILE_HOSTED|IFS_FS_PROFILE_FREESTANDING|IFS_FS_PROFILE_FIRMWARE,mask,group},
    IFS_PARTITION_V2_TAG,partition,ifs_provider_create_partitions_v2};
__attribute__((used,retain,section(".ifsmeta"))) static const char tag[]="IFS-MODULE:ext2:common2";
} // namespace ext2

extern "C" __attribute__((visibility("default")))
const IfsFsModuleApiV2 *infiltrator_filesystem_api_v2() {
    return &ext2::descriptor.base;
}

