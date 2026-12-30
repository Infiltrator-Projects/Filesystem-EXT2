// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "integrity.hpp"
#include "format.hpp"
#include "../module/fs_digest.h"

namespace ext2 {
inline int extents(Mutation &tx,Inode &n,U64 first,IfsFsExtentV2 *dst,U32 cap,U32 *out) {
    if (!out || !dst || !cap) return invalid;
    if (n.type>=character || n.fastLink(tx.v)) return unsupported;
    BlockMapper map(tx,n);
    IfsFsExtentV2 run{};
    U32 count=0;
    auto emit=[&]() {
        if (first) --first;
        else dst[count++]=run;
    };
    for (U64 pos=0;pos<n.size();) {
        BlockMapper::Location loc;
        EXT_TRY(map.locate(pos/tx.v.bs,loc));
        U64 length=least(n.size()-pos,loc.run*tx.v.bs), at=tx.v.offset(loc.block);
        U32 flags=loc.block ? 0 : IFS_FS_EXTENT_HOLE;
        if (run.length && run.flags==flags && (flags || run.physical_offset+run.length==at))
            run.length+=length;
        else {
            if (run.length) emit();
            if (count==cap) break;
            run={pos,at,length,flags,0};
        }
        pos+=length;
    }
    if (count<cap && run.length) emit();
    *out=count;
    return count ? ok : done;
}

inline int space(Volume &v,U64 pos,IfsFsAllocationRangeV2 *dst,U32 cap,U32 *out) {
    if (!dst || !cap || !out || pos>v.host.volume_bytes) return invalid;
    U32 count=0;
    Mutation tx(v);
    Group g;
    Page *bm=nullptr;
    while (pos<v.host.volume_bytes) {
        U64 number=pos/v.bs, end=v.host.volume_bytes;
        U32 state=IFS_FS_SPACE_RESERVED;
        if (number<v.blocks) {
            end=v.offset(number+1);
            if (number>=v.first) {
                if (!bm || number-g.base>=g.count) {
                    EXT_TRY(g.load(tx,v.groupOf(number)));
                    EXT_TRY(tx.page(g.map,bm));
                }
                bool used=bit(bm->bytes(),number-g.base);
                if (g.metadata(v,number)) {
                    if (!used) return corrupt;
                } else state=used ? IFS_FS_SPACE_ALLOCATED : IFS_FS_SPACE_FREE;
            }
        }
        if (count && dst[count-1].state==state) dst[count-1].length+=end-pos;
        else {
            if (count==cap) break;
            dst[count++]={pos,end-pos,state,0};
        }
        pos=end;
    }
    *out=count;
    return count ? ok : done;
}
inline int trim(Volume &v,U64 pos,U64 length) {
    if (!length) return invalid;
    if (!v.host.discard) return unsupported;
    if (pos>v.host.volume_bytes || length>v.host.volume_bytes-pos) return invalid;
    EXT_TRY(preflight(v));
    const U64 end=pos+length, align=v.host.physical_sector_bytes>v.bs ? v.host.physical_sector_bytes : v.bs;
    while (pos<end) {
        IfsFsAllocationRangeV2 page[16];
        U32 count=0;
        EXT_TRY(space(v,pos,page,16,&count));
        for (U32 i=0;i<count && pos<end;++i) {
            U64 start=ceilDiv(pos,align)*align;
            pos=least(end,pos+page[i].length);
            U64 stop=pos-pos%align;
            if (page[i].state==IFS_FS_SPACE_FREE && start<stop &&
                v.host.discard(v.host.context,start,stop-start)) return io;
        }
    }
    return v.flush();
}

struct Move {
    Move *next;
    U32 inode,base,blocks,gap;
    U64 size;
    Byte digest[32];
};
struct Plan {
    uintptr_t id;
    Move *first;
    bool executed;
    U32 freeBlocks;
    bool started;
};
inline void releasePlan(Volume &v) {
    if (!v.plan) return;
    while (v.plan->first) {
        Move *p=v.plan->first;
        v.plan->first=p->next;
        v.release(p);
    }
    v.release(v.plan);
    v.plan=nullptr;
}

// Holes stay unallocated. Include logical positions in the checksum so
// exchanging a zero block and a hole cannot pass the comparison.
inline int fingerprint(Mutation &tx,Inode &n,Move &m,bool verify,bool &fragmented) {
    Volume &v=tx.v;
    Buffer<> data(v,v.bs);
    if (!data) return oom;
    FsDigest md;
    fs_digest_start(&md);
    BlockMapper map(tx,n);
    U32 previous=0,count=0;
    for (U64 index=0;index<ceilDiv(n.size(),v.bs);) {
        BlockMapper::Location loc;
        EXT_TRY(map.locate(index,loc));
        if (loc.block) {
            if (previous && previous+1!=loc.block) fragmented=true;
            if (verify && loc.block!=m.base+count) return corrupt;
            previous=loc.block;
            ++count;
            EXT_TRY(v.read(v.offset(loc.block),data.get(),v.bs));
            fs_digest_update(&md,reinterpret_cast<const Byte *>(&index),sizeof(index));
            fs_digest_update(&md,data.get(),v.bs);
        }
        index+=loc.run;
    }
    Byte sum[32];
    fs_digest_finish(&md,sum);
    if (verify)
        return count==m.blocks && m.size==n.size() && !memcmp(sum,m.digest,32) ? ok : corrupt;
    m.blocks=count;
    m.size=n.size();
    memcpy(m.digest,sum,32);
    return ok;
}
inline int consecutive(Mutation &tx,U32 &cursor,Move &m) {
    Volume &v=tx.v;
    U32 run=0;
    while (cursor<v.blocks) {
        Group g;
        EXT_TRY(g.load(tx,v.groupOf(cursor)));
        Page *bm;
        EXT_TRY(tx.page(g.map,bm));
        while (cursor-g.base<g.count) {
            run=bit(bm->bytes(),cursor-g.base) ? 0 : run+1;
            ++cursor;
            if (run==m.blocks+m.gap) { m.base=cursor-run; return ok; }
        }
    }
    return full;
}
inline int buildPlan(Volume &v,U32 policy) {
    EXT_TRY(Audit(v,false,false).run());
    Mutation tx(v);
    U32 cursor=v.first;
    U64 available=u32(v.super+12);
    for (U32 i=0;i<v.groups;++i) {
        Group g;
        EXT_TRY(g.load(tx,i));
        Page *im;
        EXT_TRY(tx.page(g.imap,im));
        for (U32 j=0;j<v.ipg;++j) {
            U32 ino=i*v.ipg+j+1;
            if (ino<v.firstInode || !bit(im->bytes(),j)) continue;
            Mutation scan(v);
            Inode n;
            EXT_TRY(n.load(scan,ino));
            if (n.type!=file || (n.flags()&protectedFlags) || !n.size()) continue;
            Move m{};
            bool fragmented=false;
            EXT_TRY(fingerprint(scan,n,m,false,fragmented));
            if (!m.blocks) continue;
            m.gap=policy ? ceilDiv(m.blocks,10) : 0;
            if (U64(m.blocks)+m.gap>available) return full;
            EXT_TRY(consecutive(tx,cursor,m));
            available-=m.blocks+m.gap;
            m.inode=ino;
            void *p=v.allocate(sizeof(Move));
            if (!p) return oom;
            m.next=v.plan->first;
            v.plan->first=new(p) Move(m);
        }
    }
    return ok;
}
inline int relocate(Volume &v,U64 *out) {
    if (v.readonly()) return denied;
    if (v.plan->started) return busy;
    v.plan->started=true;
    // Moving a volume must not stage a second copy of all its files in RAM.
    // Each batch leaves a valid map. After an error the byte count includes
    // only completed batches. A retry requires a freshly computed plan.
    const U32 batchBlocks=(256*1024)/v.bs;
    for (Move *m=v.plan->first;m;m=m->next) {
        U32 count=0;
        U64 next=0,limit=ceilDiv(m->size,v.bs);
        while (next<limit) {
            Mutation tx(v);
            tx.verifyPayload=true;
            Inode n;
            EXT_TRY(n.load(tx,m->inode));
            if (n.size()!=m->size) return corrupt;
            BlockMapper map(tx,n);
            U64 bytes=0;
            U32 staged=0;
            while (next<limit && staged<batchBlocks) {
                BlockMapper::Location loc;
                EXT_TRY(map.locate(next,loc));
                if (loc.block) {
                    if (count>=m->blocks) return corrupt;
                    EXT_TRY(map.move(next,m->base+count++));
                    bytes+=least(v.bs,n.size()-next*v.bs);
                    ++staged;
                }
                next+=loc.run;
            }
            if (bytes) EXT_TRY(tx.commit());
            *out+=bytes;
        }
        if (count!=m->blocks) return corrupt;
    }
    v.plan->executed=true;
    return ok;
}
inline int verifyMoves(Volume &v) {
    if (!v.plan->executed) return invalid;
    if (v.plan->freeBlocks!=u32(v.super+12)) return corrupt;
    EXT_TRY(Audit(v,false,false).run());
    for (Move *m=v.plan->first;m;m=m->next) {
        Mutation tx(v);
        Inode n;
        bool fragmented=false;
        EXT_TRY(n.load(tx,m->inode));
        EXT_TRY(fingerprint(tx,n,*m,true,fragmented));
        if (fragmented) return corrupt;
        if (m->gap) {
            IfsFsAllocationRangeV2 r;
            U32 count=0;
            EXT_TRY(space(v,v.offset(m->base+m->blocks),&r,1,&count));
            if (count!=1 || r.state!=IFS_FS_SPACE_FREE || r.length<v.offset(m->gap))
                return corrupt;
        }
    }
    return ok;
}


// Keep existing group boundaries and inode numbers. Changes that need to
// relocate an existing group descriptor table require an offline resizer.
inline int resizeVolume(Volume &v,U64 bytes,U32 flags) {
    EXT_TRY(preflight(v));
    if (flags || v.reservedGdt || (v.incompat&metaBg)) return unsupported;
    if (v.handles) return busy;
    if (bytes%v.bs || bytes>v.host.volume_bytes || bytes/v.bs>UINT32_MAX ||
        bytes/v.bs<=v.first || bytes/v.bs<u32(v.super+8)) return invalid;
    Geometry next=v;
    next.blocks=bytes/v.bs;
    if (next.blocks==v.blocks) return ok;
    next.groups=ceilDiv(next.blocks-next.first,next.bpg);
    if (ceilDiv(next.groups,next.bs/32)!=next.descriptors ||
        next.groups>UINT32_MAX/next.ipg) return unsupported;
    next.inodes=next.groups*next.ipg;
    Volume work(v.host);
    static_cast<Geometry &>(work)=next.blocks>v.blocks ? next : static_cast<Geometry &>(v);
    memcpy(work.super,v.super,1024);
    Mutation tx(work);
    U64 free=0,unused=0;
    for (U32 i=0;i<work.groups;++i) {
        Page *page;
        EXT_TRY(tx.page(v.descriptorBlock(i),page));
        Byte *d=page->bytes()+i%(v.bs/32)*32;
        if (i>=next.groups) {
            if (u16(d+14)!=v.ipg || u16(d+12)!=v.span(i)-v.prefix(i)-2-v.tableBlocks)
                return busy;
            memset(d,0,32);
            page->kind=Kind::summary;
            continue;
        }
        U32 span=next.span(i);
        if (span<=v.prefix(i)+v.tableBlocks+2) return full;
        if (i>=v.groups) {
            groupDescriptor(next,i,d);
            Page *p;
            EXT_TRY(tx.page(u32(d),p));
            makeMap(p->bytes(),v.bs,span-u16(d+12),span);
            p->kind=Kind::payload;
            EXT_TRY(tx.page(u32(d+4),p));
            makeMap(p->bytes(),v.bs,0,v.ipg);
            p->kind=Kind::payload;
            for (U32 k=0;k<v.tableBlocks;++k) {
                EXT_TRY(tx.page(u32(d+8)+k,p));
                memset(p->bytes(),0,v.bs);
                p->kind=Kind::payload;
            }
            page->kind=Kind::summary;
        } else if (span!=v.span(i)) {
            Page *bm;
            EXT_TRY(tx.page(u32(d),bm));
            for (U32 j=span;j<v.span(i);++j) {
                if (bit(bm->bytes(),j)) return busy;
                assignBit(bm->bytes(),j);
            }
            for (U32 j=v.span(i);j<span;++j) assignBit(bm->bytes(),j,false);
            bm->kind=Kind::bitmap;
            put16(d+12,u16(d+12)+span-v.span(i));
            page->kind=Kind::summary;
        }
        free+=u16(d+12);
        unused+=u16(d+14);
    }
    put32(tx.sb,next.inodes); put32(tx.sb+4,next.blocks);
    put32(tx.sb+12,free); put32(tx.sb+16,unused);
    for (U32 g=1;g<next.groups;++g) if (next.hasSuper(g)) {
        Page *p;
        EXT_TRY(tx.page(next.start(g),p));
        memcpy(p->bytes(),tx.sb,1024);
        if (v.revision) put16(p->bytes()+90,g);
        p->kind=Kind::summary;
        for (U32 k=0;k<v.descriptors;++k) {
            Page *source;
            EXT_TRY(tx.page(v.first+1+k,source));
            EXT_TRY(tx.page(next.start(g)+1+k,p));
            memcpy(p->bytes(),source->bytes(),v.bs);
            p->kind=Kind::summary;
        }
    }
    int rc=tx.commit();
    if (rc) { v.poisoned=work.poisoned; return rc; }
    static_cast<Geometry &>(v)=next;
    memcpy(v.super,work.super,1024);
    ++v.epoch;
    v.checked=false;
    v.hint=0;
    return ok;
}
} // namespace ext2

