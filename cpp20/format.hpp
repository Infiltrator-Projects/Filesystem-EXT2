// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "layout.hpp"
#include "../include/ext2_format.h"
namespace ext2 {
constexpr U64 minimum=16ull<<20, maximum=U64(UINT32_MAX)*4096;
constexpr IfsExt2FormatOptions standard{1,4096,256,1024,0,1,1,1};
constexpr IfsExt2FormatOptions original{0,1024,128,1024,0,0,0,0};

inline int layout(Geometry &g,U64 bytes,const IfsExt2FormatOptions &o,
                  const IfsExt2LayoutOptions &extra={}) {
    if (!power2(o.block_bytes) || o.block_bytes<1024 || o.block_bytes>65536 ||
        !power2(o.inode_bytes) || o.inode_bytes<128 || o.inode_bytes>o.block_bytes ||
        o.inodes_per_group<16 || o.inodes_per_group%8 ||
        o.inodes_per_group%(o.block_bytes/o.inode_bytes) ||
        o.inodes_per_group>least(65535,8*o.block_bytes)) return invalid;
    if ((o.revision|o.sparse_super|o.file_types|o.large_files|o.extended_attributes)>1 ||
        (!o.revision && (o.inode_bytes!=128 || o.sparse_super || o.file_types ||
                         o.large_files || o.extended_attributes))) return unsupported;
    if (extra.meta_bg>1 || extra.directory_index>1 ||
        (extra.blocks_per_group && (extra.blocks_per_group%8 ||
         extra.blocks_per_group>least(8*o.block_bytes,maxGroupBlocks))) ||
        extra.reserved_gdt_blocks>o.block_bytes/4) return invalid;
    if ((!o.revision && (extra.meta_bg || extra.reserved_gdt_blocks || extra.directory_index)) ||
        (extra.reserved_gdt_blocks && (extra.meta_bg || !o.sparse_super))) return unsupported;
    g.bs=o.block_bytes;
    if (bytes%g.bs || bytes/g.bs>UINT32_MAX || bytes/g.bs<128) return unsupported;
    g.blocks=bytes/g.bs; g.first=g.bs==1024;
    g.revision=o.revision; g.inodeBytes=o.inode_bytes;
    g.ipg=o.inodes_per_group; g.firstInode=11;
    g.tableBlocks=g.ipg/(g.bs/g.inodeBytes);
    g.compat=o.extended_attributes ? extAttr : 0;
    g.incompat=o.file_types ? fileType : 0;
    g.roCompat=(o.sparse_super ? sparseSuper : 0)|(o.large_files ? largeFile : 0);
    g.reservedGdt=extra.reserved_gdt_blocks;
    if (extra.meta_bg) g.incompat|=metaBg;
    if (extra.directory_index) g.compat|=dirIndex;
    if (g.reservedGdt) {
        g.compat|=resizeInode;
        if (g.bs>=4096) g.roCompat|=largeFile;
    }
    if (extra.reserved_blocks>g.blocks) return invalid;
    // Short final groups cannot hold a full inode table. Redistribute whole
    // bitmap bytes across groups instead of losing space at the partition end.
    for (g.bpg=extra.blocks_per_group ? extra.blocks_per_group : least(8*g.bs,maxGroupBlocks);g.bpg>g.tableBlocks+4;g.bpg-=8) {
        g.groups=ceilDiv(g.blocks-g.first,g.bpg);
        g.descriptors=ceilDiv(g.groups,g.bs/32);
        if (g.groups>UINT32_MAX/g.ipg || g.prefix(0)+g.tableBlocks+3>g.bpg)
            return unsupported;
        g.inodes=g.groups*g.ipg;
        U32 last=g.groups-1;
        if (g.span(last)>g.prefix(last)+2+g.tableBlocks+(last==0)*(1+U32(g.reservedGdt!=0))) return ok;
        if (extra.blocks_per_group) return full;
    }
    return unsupported;
}

inline void groupDescriptor(const Geometry &g,U32 i,Byte *d) {
    U32 local=g.prefix(i),map=g.start(i)+local;
    memset(d,0,32);
    put32(d,map); put32(d+4,map+1); put32(d+8,map+2);
    put16(d+12,g.span(i)-local-2-g.tableBlocks-(i==0));
    put16(d+14,g.ipg-(i==0 ? 10 : 0));
    put16(d+16,i==0);
}
inline void makeMap(Byte *p,U32 bs,U32 used,U32 limit) {
    memset(p,0xff,bs);
    memset(p,0,limit/8);
    for (U32 i=limit/8*8;i<limit;++i) assignBit(p,i,false);
    for (U32 i=0;i<used;++i) assignBit(p,i);
}

// Only the explicit formatter may retire an old FAT32 identity. Boot code,
// 55 AA or the type string alone cannot establish that this is a FAT32 BPB.
// The old logical sector size can differ from the current host geometry.
inline bool retireFat32(Byte *p,U64 volumeBytes) {
    if (u16(p+510)!=0xaa55 || (p[0]!=0xe9 && !(p[0]==0xeb && p[2]==0x90)) ||
        memcmp(p+82,"FAT32   ",8) || u16(p+17) || u16(p+19) ||
        u16(p+22) || u16(p+42)) return false;
    const U32 sector=u16(p+11),cluster=p[13],reserved=u16(p+14),copies=p[16];
    const U32 sectors=u32(p+32),fat=u32(p+36),root=u32(p+44);
    if (!power2(sector) || sector<512 || sector>4096 ||
        !power2(cluster) || cluster>128 || !reserved || !copies || copies>2 ||
        !fat || U64(sectors)*sector>volumeBytes) return false;
    const U64 first=reserved+U64(copies)*fat;
    if (first>=sectors) return false;
    const U64 clusters=(sectors-first)/cluster;
    if (clusters<65525 || clusters+1>=0x0ffffff0 ||
        U64(fat)*sector/4<clusters+2 || root<2 || root>clusters+1) return false;

    // Zero sectors per cluster invalidates both tag-based and geometry probes.
    // A blank boot payload with a leftover trailer also looks like a DOS
    // partition table. Keep the trailer whenever any boot payload is present.
    p[13]=0;
    for (U32 i=90;i<510;++i) if (p[i]) return true;
    put16(p+510,0);
    return true;
}

inline int format(Volume &v,U32 variant,const char *label,U32 flags) {
    if (v.readonly()) return denied;
    if ((variant && variant!=2) || flags) return unsupported;
    IfsExt2LayoutOptions request{};
    auto &opts=request.format;
    opts=variant ? standard : original;
    if (v.host.structure_bytes>=IFS_FS_HOST_V2_OPTIONS_BYTES && v.host.options_bytes) {
        const void *data; U32 bytes;
        if (ifs_fs_host_options_v2(&v.host,"ext2",&data,&bytes) ||
            (bytes!=sizeof(opts) && bytes!=sizeof(request))) return invalid;
        memcpy(&request,data,bytes);
    }
    U32 length=label ? strnlen(label,17) : 0;
    if (length>16) return invalid;
    if (!opts.revision && length) return unsupported;
    EXT_TRY(layout(v,v.host.volume_bytes,opts,request));
    if (v.host.physical_sector_bytes>v.bs) return unsupported;
    Buffer<> scratch(v,v.bs),gdt(v,size_t(v.descriptors)*v.bs);
    if (!scratch || !gdt) return oom;
    Byte *buf=scratch.get(),*s=v.super;
    if (v.revision) {
        EXT_TRY(ifs_fs_host_random_bytes_v2(&v.host,s+104,16));
        s[110]=(s[110]&15)|64; s[112]=(s[112]&63)|128;
        if (length) memcpy(s+120,label,length);
        if (v.compat&dirIndex) {
            EXT_TRY(ifs_fs_host_random_bytes_v2(&v.host,s+236,16));
            s[252]=1; // Half MD4
        }
        put16(s+206,v.reservedGdt);
        put32(s+84,11); put16(s+88,v.inodeBytes);
        put32(s+92,v.compat); put32(s+96,v.incompat); put32(s+100,v.roCompat);
    }
    U32 now=v.now(),log=0,freeBlocks=0;
    while ((1024u<<log)<v.bs) ++log;
    for (U32 g=0;g<v.groups;++g) {
        Byte *d=gdt.get()+size_t(g)*32;
        groupDescriptor(v,g,d);
        freeBlocks+=u16(d+12);
    }
    if (v.reservedGdt) {
        put16(gdt.get()+12,u16(gdt.get()+12)-1);
        --freeBlocks;
    }
    if (request.reserved_blocks>freeBlocks) return full;
    put32(s+8,request.reserved_blocks);
    put16(s+80,request.reserved_uid); put16(s+82,request.reserved_gid);
    put32(s,v.inodes); put32(s+4,v.blocks);
    put32(s+12,freeBlocks); put32(s+16,v.inodes-10);
    put32(s+20,v.first); put32(s+24,log); put32(s+28,log);
    put32(s+32,v.bpg); put32(s+36,v.bpg); put32(s+40,v.ipg);
    put32(s+48,now); put16(s+54,0xffff); put16(s+56,0xef53);
    put16(s+58,1); put16(s+60,1); put32(s+64,now); put32(s+76,v.revision);
    // Finish preflight before the first destructive write. Never publish the
    // primary while a competing old filesystem can still claim this volume.
    Byte boot[512];
    EXT_TRY(v.read(0,boot,sizeof(boot)));
    const bool retire=retireFat32(boot,v.host.volume_bytes);
    if (v.cancelled()) return busy;
    EXT_TRY(v.write(1024,buf,1024));
    EXT_TRY(v.flush());
    for (U32 g=0;g<v.groups;++g) {
        if (v.cancelled()) return busy;
        Byte *d=gdt.get()+size_t(g)*32;
        makeMap(buf,v.bs,v.span(g)-u16(d+12),v.span(g));
        EXT_TRY(v.write(v.offset(u32(d)),buf,v.bs));
        makeMap(buf,v.bs,g ? 0 : 10,v.ipg);
        EXT_TRY(v.write(v.offset(u32(d+4)),buf,v.bs));
        memset(buf,0,v.bs);
        U32 table=u32(d+8);
        for (U32 i=0;i<v.tableBlocks;++i)
            EXT_TRY(v.write(v.offset(table+i),buf,v.bs));
        if (!g) {
            U32 root=table+v.tableBlocks;
            put16(buf,0040755); put32(buf+4,v.bs);
            put32(buf+8,now); put32(buf+12,now); put32(buf+16,now);
            put16(buf+26,2); put32(buf+28,v.bs/512); put32(buf+40,root);
            EXT_TRY(v.write(v.offset(table)+v.inodeBytes,buf,v.inodeBytes));
            Record::write(v,buf,12,2,directory,{".",1});
            Record::write(v,buf+12,v.bs-12,2,directory,{"..",2});
            EXT_TRY(v.write(v.offset(root),buf,v.bs));
        }
        if (g && v.hasSuper(g) && v.reservedGdt) {
            memset(buf,0,v.bs);
            for (U32 i=0;i<v.reservedGdt;++i)
                EXT_TRY(v.write(v.offset(v.start(g)+1+v.descriptors+i),buf,v.bs));
        }
    }
    auto store=[&](U32 n,const Byte *data) { return v.write(v.offset(n),data,v.bs); };
    if (v.reservedGdt) {
        U32 table=u32(gdt.get()+8);
        memset(buf,0,v.bs);
        put32(buf+8,now); put32(buf+12,now); put32(buf+16,now);
        EXT_TRY(resizeTree(v,v,buf,table+v.tableBlocks+1,store));
        EXT_TRY(v.write(v.offset(table)+6*v.inodeBytes,buf,v.inodeBytes));
    }
    EXT_TRY(writeDescriptors(v,gdt.get(),store));
    EXT_TRY(v.flush());
    for (U32 g=1;g<v.groups;++g) if (v.hasSuper(g)) {
        if (v.revision) put16(s+90,g);
        EXT_TRY(v.write(v.offset(v.start(g)),s,1024));
    }
    put16(s+90,0);
    if (retire) EXT_TRY(v.write(0,boot,sizeof(boot)));
    EXT_TRY(v.flush());
    if (retire) {
        EXT_TRY(v.read(0,buf,sizeof(boot)));
        if (memcmp(boot,buf,sizeof(boot))) return io;
    }
    int rc=v.write(1024,s,1024);
    if (!rc) rc=v.flush();
    if (rc) {
        memset(buf,0,1024);
        (void)v.write(1024,buf,1024);
        (void)v.flush();
        return rc;
    }
    EXT_TRY(v.read(1024,buf,1024));
    return memcmp(s,buf,1024) ? io : ok;
}
inline int profile(IfsFsFormatProfileV2 *p) {
    if (!p || p->structure_bytes<sizeof(*p)) return invalid;
    *p={sizeof(*p),IFS_FS_FORMAT_ACCEPTS_LABEL|IFS_FS_FORMAT_REQUIRE_CHECK,
        2,2,standard.block_bytes,IFS_FS_LAYOUT_MULTI_EXTENT,minimum,1ull<<30,maximum,0};
    return ok;
}
} // namespace ext2
