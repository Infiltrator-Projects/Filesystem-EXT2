// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "namespace.hpp"
namespace ext2 {
// Ownership is reconstructed from references, independently of free counts.
// Repair never guesses the identity of an orphan, an ambiguous pointer, a
// duplicate owner or a missing directory entry.
class Audit {
    struct Ref { U32 parent,seen,links; };
    struct Shared { U32 block,used,total; };
    Volume &v;
    Mutation tx;
    Buffer<> owned;
    Buffer<Ref> refs;
    Buffer<U32> queue,dirs;
    Buffer<Shared> attrs;
    U32 queued{},unique{};
    bool repairing,scrub;
    Buffer<> data;
    int claim(U32 n) {
        if (n<v.first || n>=v.blocks || bit(owned.get(),n)) return corrupt;
        EXT_TRY(Allocator(tx).check(n));
        assignBit(owned.get(),n);
        return ok;
    }
    int tree(U32 n,U32 depth,U64 span,U64 need,U32 &count,bool allowHoles,bool bad=false) {
        if (!n) return need && !allowHoles ? corrupt : ok;
        if (!need && !bad) return corrupt;
        EXT_TRY(claim(n));
        ++count;
        if (!depth) return scrub && !bad ? v.read(v.offset(n),data.get(),v.bs) : ok;
        Page *p;
        EXT_TRY(tx.page(n,p));
        U64 child=span/(v.bs/4);
        for (U32 i=0;i<v.bs;i+=4) {
            U64 part=least(need,child);
            EXT_TRY(tree(u32(p->bytes()+i),depth-1,child,part,count,allowHoles,bad));
            need-=part;
        }
        return ok;
    }
    int inspect(Inode &n,bool bad=false) {
        U32 count=0;
        U32 expected;
        EXT_TRY(Attributes(tx,n).inspect(expected));
        if (n.ea()) {
            U32 i=0;
            while (i<unique && attrs[i].block!=n.ea()) ++i;
            if (i==unique) {
                EXT_TRY(claim(n.ea()));
                attrs[unique++]={n.ea(),0,expected};
            }
            if (++attrs[i].used>expected) return corrupt;
            ++count;
        }
        if (n.type<character && !n.fastLink(v)) {
            U64 left=ceilDiv(n.size(),v.bs),span=1;
            for (U32 i=0;i<15;++i) {
                if (i>=12) span*=v.bs/4;
                U64 need=least(span,left);
                EXT_TRY(tree(u32(n.raw+40+4*i),i>=12 ? i-11 : 0,span,need,count,
                             n.type!=directory,bad));
                left-=need;
            }
            if (left) return corrupt;
        } else if (n.type>=character) {
            U32 first=(n.type==character || n.type==device) ? 2 : 0;
            for (U32 i=first;i<15;++i) if (u32(n.raw+40+i*4)) return corrupt;
        }
        return U64(count)*(v.bs/512)==n.sectors() ? ok : corrupt;
    }
    int reserved() {
        Inode bad;
        EXT_TRY(bad.load(tx,1,true));
        bad.type=file;
        if (bad.sectors()) EXT_TRY(inspect(bad,true));
        // Do not reclaim data attached to a reserved inode with semantics
        // this volume has not negotiated (boot loader, journal, etc.).
        for (U32 k=3;k<v.firstInode;++k) {
            if (k==7 && (v.compat&resizeInode)) continue;
            Inode reservedNode;
            EXT_TRY(reservedNode.load(tx,k,true));
            if (reservedNode.sectors() || reservedNode.ea()) return unsupported;
            for (U32 i=0;i<15;++i) if (u32(reservedNode.raw+40+4*i)) return unsupported;
        }
        if (v.compat&resizeInode) {
            // The resize inode holds a double-indirect root. Its children
            // are reserved descriptor blocks already included in prefix().
            Inode resize;
            EXT_TRY(resize.load(tx,7,true));
            U32 root=u32(resize.raw+40+13*4);
            if (!root) return corrupt;
            EXT_TRY(claim(root));
            Page *table;
            EXT_TRY(tx.page(root,table));
            for (U32 k=0;k<v.bs;k+=4) {
                U32 b=u32(table->bytes()+k);
                if (!b) continue;
                if (b<v.first+1+v.descriptors || b>=v.first+v.prefix(0)) return corrupt;
                Page *row;
                EXT_TRY(tx.page(b,row));
                for (U32 j=0;j<v.bs;j+=4) {
                    U32 copy=u32(row->bytes()+j);
                    if (!copy) continue;
                    if (copy>=v.blocks || !v.hasSuper(v.groupOf(copy)) ||
                        copy-v.start(v.groupOf(copy))!=b-v.first) return corrupt;
                }
            }
        }
        return ok;
    }
    int visit(U32 number) {
        Mutation scan(v);
        Inode dir;
        EXT_TRY(dir.load(scan,number));
        if (dir.type!=directory) return corrupt;
        ++dirs[(number-1)/v.ipg];
        EXT_TRY(inspect(dir));
        Directory d(scan,dir);
        if (dir.flags()&indexed) EXT_TRY(d.index({},nullptr));
        // Directory records stay pinned by scan. Track exact names so an
        // ambiguous directory cannot pass solely on its inode link counts.
        struct Seen { Name name; U32 next; };
        U32 slots=dir.size()/12+1;
        Buffer<Seen> names(v,slots);
        Buffer<U32> heads(v,slots);
        if (!names || !heads) return oom;
        U64 cursor=0;
        U32 self=0,up=0,children=0,used=0;
        Record r;
        for (;;) {
            int rc=d.next(cursor,r);
            if (rc==done) break;
            if (rc) return rc;
            if (r.name.is(".")) {
                if (r.ino!=number || ++self!=1) return corrupt;
                continue;
            }
            if (r.name.is("..")) {
                if (r.ino!=refs[number].parent || ++up!=1) return corrupt;
                continue;
            }
            if (r.ino<v.firstInode || used+1>=slots) return corrupt;
            U32 hash=2166136261u;
            for (U32 j=0;j<r.name.len;++j) hash=(hash^Byte(r.name.p[j]))*16777619u;
            U32 &head=heads[hash%slots];
            for (U32 j=head;j;j=names[j].next) {
                const Name &other=names[j].name;
                if (other.len==r.name.len && !memcmp(other.p,r.name.p,other.len)) return corrupt;
            }
            names[++used]={r.name,head};
            head=used;
            Ref &ref=refs[r.ino];
            Inode child;
            EXT_TRY(child.load(scan,r.ino));
            if (r.type && r.type!=types[child.type]) return corrupt;
            if (child.type==directory) {
                if (ref.parent || queued>=v.inodes) return corrupt;
                ref.parent=number;
                queue[queued++]=r.ino;
                ++children;
            } else {
                if (!ref.seen) {
                    EXT_TRY(inspect(child));
                    ref.links=child.links();
                }
                if (++ref.seen>ref.links) return corrupt;
            }
        }
        return self==1 && up==1 && dir.links()==children+2 ? ok : corrupt;
    }
    int summary(U32 g,U64 &freeBlocks,U64 &freeInodes) {
        Group group;
        EXT_TRY(group.load(tx,g));
        Page *bm,*im;
        EXT_TRY(tx.page(group.map,bm)); EXT_TRY(tx.page(group.imap,im));
        // The unused tail of each on-disk allocation bitmap is reserved.
        auto padding=[&](Page *map,U32 from) {
            for (U32 i=from;i<v.bs*8;++i) if (!bit(map->bytes(),i)) {
                if (!repairing) return corrupt;
                assignBit(map->bytes(),i);
                map->kind=Kind::bitmap;
            }
            return ok;
        };
        EXT_TRY(padding(bm,group.count));
        EXT_TRY(padding(im,v.ipg));
        U32 free=0,unused=0;
        for (U32 i=0;i<group.count;++i) {
            U32 n=group.base+i;
            bool used=group.metadata(v,n) || bit(owned.get(),n);
            bool allocated=bit(bm->bytes(),i);
            if (used!=allocated) {
                if (!repairing || used) return corrupt;
                assignBit(bm->bytes(),i,false);
                bm->kind=Kind::bitmap;
            }
            if (!used) ++free;
        }
        for (U32 i=0;i<v.ipg;++i) {
            U32 n=g*v.ipg+i+1;
            const Ref &ref=refs[n];
            bool used=n<v.firstInode || ref.parent || ref.seen;
            if (ref.seen!=ref.links || bit(im->bytes(),i)!=used) return corrupt;
            if (!used) ++unused;
        }
        if (free!=u16(group.d+12) || unused!=u16(group.d+14) ||
            dirs[g]!=u16(group.d+16)) {
            if (!repairing) return corrupt;
            put16(group.d+12,free); put16(group.d+14,unused); put16(group.d+16,dirs[g]);
            group.descriptor->kind=Kind::summary;
        }
        freeBlocks+=free; freeInodes+=unused;
        return ok;
    }
public:
    Audit(Volume &vol,bool repair,bool deep):v(vol),tx(v),owned(v,ceilDiv(v.blocks,8)),
        refs(v,U64(v.inodes)+1),queue(v,v.inodes),dirs(v,v.groups),attrs(v,v.inodes),
        repairing(repair),scrub(deep),data(v,deep ? v.bs : 1) {}
    int run() {
        if (!owned || !refs || !queue || !dirs || !attrs || !data) return oom;
        if (v.tiny()) return unsupported;
        EXT_TRY(reserved());
        refs[2].parent=2;
        queue[queued++]=2;
        for (U32 i=0;i<queued;++i) {
            if (v.cancelled()) return busy;
            EXT_TRY(visit(queue[i]));
        }
        U32 held=0;
        for (Handle *h=v.handles;h;h=h->next) if (h->unlinked) {
            Ref &ref=refs[h->number];
            if (ref.parent==UINT32_MAX) continue;
            if (ref.parent || ref.seen) return corrupt;
            Inode n;
            EXT_TRY(n.load(tx,h->number));
            if (n.links() || n.type!=file || u32(n.raw+100)!=h->generation) return corrupt;
            EXT_TRY(inspect(n));
            ref.parent=UINT32_MAX;
            ++held;
        }
        if (held!=v.unlinked) return corrupt;
        for (U32 i=0;i<unique;++i) if (attrs[i].used!=attrs[i].total) return corrupt;
        U64 blocks=0,inodes=0;
        for (U32 g=0;g<v.groups;++g) EXT_TRY(summary(g,blocks,inodes));
        if (repairing) {
            put32(tx.sb+12,blocks); put32(tx.sb+16,inodes);
            EXT_TRY(tx.commit());
        } else if (blocks!=u32(tx.sb+12) || inodes!=u32(tx.sb+16)) return corrupt;
        v.checked=true;
        return ok;
    }
};
inline int preflight(Volume &v) {
    EXT_TRY(v.writable());
    return v.checked ? ok : Audit(v,false,false).run();
}
} // namespace ext2
