// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "format.hpp"
#include "integrity.hpp"

namespace ext2 {
// Change only empty space. A live tail, a busy handle, an allocation
// collision or a failed read aborts before anything has been published.
class Resizer {
    Volume &v;
    Geometry next;
    Volume work;
    Mutation tx;
    Buffer<> table;
    U32 resizeRoot{};
    U64 free{},unused{};

    int store(U32 n,const Byte *data,Kind role) {
        Page *p;
        EXT_TRY(tx.page(n,p));
        memcpy(p->bytes(),data,v.bs);
        p->kind=role;
        return ok;
    }
    int initialise(U32 i,Byte *d) {
        groupDescriptor(next,i,d);
        Page *p;
        EXT_TRY(tx.page(u32(d),p));
        makeMap(p->bytes(),v.bs,next.span(i)-u16(d+12),next.span(i));
        p->kind=Kind::payload;
        EXT_TRY(tx.page(u32(d+4),p));
        makeMap(p->bytes(),v.bs,0,v.ipg);
        p->kind=Kind::payload;
        for (U32 k=0;k<v.tableBlocks;++k) {
            EXT_TRY(tx.page(u32(d+8)+k,p));
            memset(p->bytes(),0,v.bs);
            p->kind=Kind::payload;
        }
        return ok;
    }

    int reshape(U32 i,Byte *d) {
        U32 base=v.start(i),old=v.span(i),span=next.span(i);
        U32 was=v.prefix(i),prefix=next.prefix(i);
        if (old==span && was==prefix) return ok;
        Page *bm;
        EXT_TRY(tx.page(u32(d),bm));
        Buffer<> bits(v,v.bs);
        if (!bits) return oom;
        memcpy(bits.get(),bm->bytes(),v.bs);
        for (U32 k=old;k<span;++k) assignBit(bits.get(),k,false);
        // Reserve free destinations before releasing the source of any
        // bitmap/table. We cannot reuse a still-live block as scratch.
        U32 fields[]={0,4,8},moved[]={UINT32_MAX,UINT32_MAX,UINT32_MAX};
        for (U32 j=0;j<3;++j) {
            U32 from=u32(d+fields[j])-base, size=j==2 ? v.tableBlocks : 1;
            if (from>=prefix && from+size<=span) continue;
            U32 run=0;
            for (U32 k=prefix;k<span;++k) {
                run=bit(bits.get(),k) ? 0 : run+1;
                if (run==size) { moved[j]=k+1-size; break; }
            }
            if (!run || run<size) return full;
            for (U32 k=0;k<size;++k) assignBit(bits.get(),moved[j]+k);
        }
        for (U32 j=0;j<3;++j) if (moved[j]!=UINT32_MAX) {
            U32 from=u32(d+fields[j]),size=j==2 ? v.tableBlocks : 1;
            for (U32 k=0;k<size;++k) {
                assignBit(bits.get(),from-base+k,false);
                if (j) {
                    Page *src;
                    EXT_TRY(tx.page(from+k,src));
                    EXT_TRY(store(base+moved[j]+k,src->bytes(),Kind::payload));
                }
            }
            put32(d+fields[j],base+moved[j]);
        }
        for (U32 k=prefix;k<was;++k) assignBit(bits.get(),k,false);
        for (U32 k=was;k<prefix;++k) {
            if (bit(bits.get(),k)) return busy;
            assignBit(bits.get(),k);
        }
        for (U32 k=span;k<old;++k) {
            if (bit(bits.get(),k)) return busy;
            assignBit(bits.get(),k);
        }
        U32 count=0;
        for (U32 k=0;k<span;++k) count+=!bit(bits.get(),k);
        put16(d+12,count);
        return store(u32(d),bits.get(),moved[0]!=UINT32_MAX ? Kind::payload : Kind::bitmap);
    }
    int collect() {
        if (!table) return oom;
        if (v.compat & resizeInode) {
            Inode inode;
            EXT_TRY(inode.load(tx,7,true));
            resizeRoot=u32(inode.raw+40+13*4);
            if (resizeRoot>=next.blocks) return busy;
        }
        // Read every descriptor via its original address. Rewriting any
        // descriptor page before the scan finishes could hide an old owner.
        for (U32 i=0;i<work.groups;++i) {
            if (v.cancelled()) return busy;
            Byte *old=nullptr;
            if (i<v.groups) {
                Page *p;
                EXT_TRY(tx.page(v.descriptorBlock(i),p));
                old=p->bytes()+i%(v.bs/32)*32;
            }
            if (i>=next.groups) {
                if (!old || u16(old+14)!=v.ipg ||
                    u16(old+12)!=v.span(i)-v.prefix(i)-2-v.tableBlocks) return busy;
                continue;
            }
            if (next.span(i)<next.prefix(i)+2+next.tableBlocks) return full;
            Byte *d=table.get()+size_t(i)*32;
            if (old) {
                memcpy(d,old,32);
                EXT_TRY(reshape(i,d));
            } else EXT_TRY(initialise(i,d));
            free+=u16(d+12);
            unused+=u16(d+14);
        }
        return ok;
    }
public:
    Resizer(Volume &source,const Geometry &target)
        :v(source),next(target),work(v.host),tx(prepare()),table(v,size_t(next.descriptors)*next.bs) {}
    Volume &prepare() {
        static_cast<Geometry &>(work)=next.blocks>v.blocks ? next : static_cast<Geometry &>(v);
        memcpy(work.super,v.super,1024);
        work.mountState=v.mountState;
        work.mountedWrite=v.mountedWrite;
        return work;
    }
    int run() {
        EXT_TRY(collect());
        if (resizeRoot) {
            U32 pos=6*v.inodeBytes;
            Page *p;
            EXT_TRY(tx.page(u32(table.get()+8)+pos/v.bs,p));
            Byte *inode=p->bytes()+pos%v.bs;
            EXT_TRY(resizeTree(next,v,inode,resizeRoot,[&](U32 block,const Byte *data){
                return store(block,data,Kind::pointer);
            }));
            if (p->kind!=Kind::payload) p->kind=Kind::inode;
        }
        put32(tx.sb,next.inodes); put32(tx.sb+4,next.blocks);
        put32(tx.sb+12,free); put32(tx.sb+16,unused);
        if (next.compat & resizeInode) put16(tx.sb+206,next.reservedGdt);
        if (next.incompat & metaBg) put32(tx.sb+260,next.firstMeta);
        EXT_TRY(writeDescriptors(next,table.get(),[&](U32 n,const Byte *data) {
            return store(n,data,Kind::summary);
        }));
        for (U32 g=1;g<next.groups;++g) if (next.hasSuper(g)) {
            Page *p;
            EXT_TRY(tx.page(next.start(g),p));
            memcpy(p->bytes(),tx.sb,1024);
            if (v.revision) put16(p->bytes()+90,g);
            p->kind=Kind::summary;
        }
        int rc=tx.commit();
        if (rc) { v.poisoned=work.poisoned; return rc; }
        v.release(v.debts);
        v.debts=nullptr;
        static_cast<Geometry &>(v)=next;
        memcpy(v.super,work.super,1024);
        ++v.epoch;
        v.checked=false;
        v.hint=0;
        for (auto *r=v.windows;r;r=r->next) r->discard();
        return ok;
    }
};

inline int resizeVolume(Volume &v,U64 bytes,U32 flags) {
    EXT_TRY(preflight(v));
    if (flags) return unsupported;
    if (v.handles) return busy;
    if (bytes%v.bs || bytes>v.host.volume_bytes || bytes/v.bs>UINT32_MAX ||
        bytes/v.bs<=v.first || bytes/v.bs<u32(v.super+8)) return invalid;
    Geometry next=v;
    next.blocks=bytes/v.bs;
    if (next.blocks==v.blocks) return ok;
    next.groups=ceilDiv(next.blocks-next.first,next.bpg);
    if (next.groups>UINT32_MAX/next.ipg) return unsupported;
    next.inodes=next.groups*next.ipg;
    next.descriptors=ceilDiv(next.groups,next.bs/32);
    if (v.incompat & metaBg) next.firstMeta=least(v.firstMeta,next.descriptors);
    if (v.compat & resizeInode) {
        U32 total=v.descriptors+v.reservedGdt;
        next.reservedGdt=total>next.descriptors ? least(total-next.descriptors,v.bs/4) : 1;
    }
    return Resizer(v,next).run();
}
} // namespace ext2
