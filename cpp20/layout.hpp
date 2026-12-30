// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "directory.hpp"

namespace ext2 {
// A conventional group has a full descriptor copy wherever it has a super.
// A META_BG instead stores one descriptor block at the first, second and
// last group in the meta group. Older meta groups retain their original map.
template<class Write>
int writeDescriptors(const Geometry &g,const Byte *table,Write store) {
    U32 per=g.bs/32;
    for (U32 i=0;i<g.groups;++i) {
        if ((g.incompat & metaBg) && i/per>=g.firstMeta) {
            if (i%per<2 || i%per==per-1)
                EXT_TRY(store(g.start(i)+g.hasSuper(i),table+size_t(i/per)*g.bs));
        } else if (g.hasSuper(i)) {
            U32 count=g.incompat & metaBg ? g.firstMeta : g.descriptors;
            for (U32 j=0;j<count;++j)
                EXT_TRY(store(g.start(i)+1+j,table+size_t(j)*g.bs));
        }
    }
    return ok;
}

// Inode 7 is a double-indirect tree. Its primary indirect blocks are the
// GDT reservation after the live descriptors. Each row lists the matching
// reserved blocks in backup groups, in increasing group-number order.
template<class Write>
int resizeTree(const Geometry &g,const Device &device,Byte *inode,U32 root,Write store) {
    U32 fan=g.bs/4;
    if (!root || !g.reservedGdt || g.reservedGdt>fan || g.incompat&metaBg)
        return unsupported;
    Buffer<> index(device,g.bs),row(device,g.bs);
    Buffer<U32> copies(device,fan);
    if (!index || !row || !copies) return oom;
    U32 count=0;
    for (U32 i=1;i<g.groups;++i) if (g.hasSuper(i)) {
        if (count==fan) return full;
        copies[count++]=g.start(i);
    }
    for (U32 i=0;i<g.reservedGdt;++i) {
        U32 relative=1+g.descriptors+i;
        put32(index.get()+4*((relative-1)%fan),g.first+relative);
        for (U32 j=0;j<count;++j) put32(row.get()+4*j,copies[j]+relative);
        EXT_TRY(store(g.first+relative,row.get()));
    }
    EXT_TRY(store(root,index.get()));
    U64 length=(12ull+fan+U64(fan)*fan)*g.bs;
    U64 sectors=(1+U64(g.reservedGdt)*(count+1))*(g.bs/512);
    if (sectors>UINT32_MAX) return full;
    put16(inode,0100600); put32(inode+4,length); put32(inode+108,length>>32);
    put16(inode+26,1); put32(inode+28,sectors);
    put32(inode+40+13*4,root);
    return ok;
}
} // namespace ext2
