// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "namespace.hpp"
namespace ext2 {
// Ownership is reconstructed from references, independently of free counts.
// An explicit repair can reconnect intact unreferenced files by inode number.
// Never guess at conflicting owners, missing data or damaged directory trees.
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
    bool repairing,scrub,reconnect;
    U32 rescued{},processed{};
    Buffer<> data;
    int claim(U32 n) {
        if (n<v.first || n>=v.blocks || bit(owned.get(),n)) return corrupt;
        EXT_TRY(Allocator(tx).check(n));
        assignBit(owned.get(),n);
        return ok;
    }
    int tree(U32 n,U32 depth,U64 span,U64 need,U32 &count,bool allowHoles,bool bad=false) {
        if (!n) return need && !allowHoles ? corrupt : ok;
        if (!need) return corrupt;
        EXT_TRY(claim(n));
        // ext2fs_update_bb_inode includes only defective leaf blocks in
        // i_blocks. The index pages still have to be reserved and checked.
        if (!bad || !depth) ++count;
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
            if (++attrs[i].used>1024 || (!repairing && attrs[i].used>expected)) return corrupt;
            ++count;
        }
        if (n.type<character && !n.fastLink(v)) {
            U64 left=bad ? U64(n.sectors())/(v.bs/512) : ceilDiv(n.size(),v.bs),span=1;
            for (U32 i=0;i<15;++i) {
                if (i>=12) span*=v.bs/4;
                U64 need=least(span,left);
                EXT_TRY(tree(u32(n.raw+40+4*i),i>=12 ? i-11 : 0,span,need,count,
                             n.type!=directory && !bad,bad));
                left-=need;
            }
            if (left) return corrupt;
        } else if (n.type>=character) {
            U32 first=(n.type==character || n.type==device) ? 2 : 0;
            for (U32 i=first;i<15;++i) if (u32(n.raw+40+i*4)) return corrupt;
        }
        U64 sectors=U64(count)*(v.bs/512);
        if (sectors!=n.sectors()) {
            if (!repairing || bad || n.number==5 || n.type==link || sectors>UINT32_MAX) return corrupt;
            Inode corrected;
            EXT_TRY(corrected.load(tx,n.number));
            put32(corrected.raw+28,sectors);
            corrected.dirty();
        }
        return ok;
    }
    int reserved() {
        Inode bad;
        EXT_TRY(bad.load(tx,1,true));
        bad.type=file;
        if (bad.ea() || bad.sectors()%(v.bs/512) ||
            u32(bad.raw+4)!=U32(U64(bad.sectors())*512)) return corrupt;
        EXT_TRY(inspect(bad,true));
        // The boot loader may own blocks without a directory entry.
        // Never reinterpret an unrelated reserved inode as a user file.
        for (U32 k=3;k<v.firstInode;++k) {
            if (k==7 && (v.compat&resizeInode)) continue;
            Inode reservedNode;
            EXT_TRY(reservedNode.load(tx,k,true));
            if (k==5) {
                U32 mode=u16(reservedNode.raw)&0170000;
                if (mode==modes[directory]) return corrupt;
                if ((mode && mode!=modes[file]) || (reservedNode.flags()&unknownLayout))
                    return unsupported;
                reservedNode.type=file;
                if (reservedNode.size()>v.maxSize()) return corrupt;
                EXT_TRY(inspect(reservedNode));
                continue;
            }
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
        scan.rebuilding=repairing;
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
            if (r.name.dot()) {
                bool dot=r.name.is(".");
                if (++(dot ? self : up)!=1) return corrupt;
                U32 target=dot ? number : refs[number].parent;
                if (target!=r.ino || (r.type && r.type!=types[directory])) {
                    if (!repairing) return corrupt;
                    Page *p;
                    EXT_TRY(tx.page(r.page->block,p));
                    Byte *entry=p->bytes()+(r.raw-r.page->bytes());
                    put32(entry,target);
                    if (v.incompat&fileType) entry[7]=types[directory];
                    p->kind=Kind::directory;
                }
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
            if (r.type && r.type!=types[child.type]) {
                if (!repairing) return corrupt;
                Page *p;
                EXT_TRY(tx.page(r.page->block,p));
                p->bytes()[r.raw-r.page->bytes()+7]=types[child.type];
                p->kind=Kind::directory;
            }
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
                if (++ref.seen>maxLinks || (!repairing && ref.seen>ref.links)) return corrupt;
            }
        }
        refs[number].seen=children+2;
        refs[number].links=dir.links();
        return self==1 && up==1 && children+2<=maxLinks ? ok : corrupt;
    }
    int descend() {
        while (processed<queued) {
            if (v.cancelled()) return busy;
            EXT_TRY(visit(queue[processed++]));
        }
        return ok;
    }
    // Detach a whole subtree only at its highest missing namespace edge.
    // A second parent or a cycle is ambiguous, so refuse the entire repair.
    int detached() {
        if (!reconnect) return ok;
        for (U32 g=0;g<v.groups;++g) {
            Group group;
            EXT_TRY(group.load(tx,g));
            Page *im;
            EXT_TRY(tx.page(group.imap,im));
            for (U32 i=0;i<v.ipg;++i) {
                U32 number=g*v.ipg+i+1;
                Ref &ref=refs[number];
                if (!bit(im->bytes(),i) || number<v.firstInode || ref.parent || ref.seen) continue;
                Inode n;
                EXT_TRY(n.load(tx,number));
                if (n.type!=directory) continue;
                Directory dir(tx,n);
                Record parent;
                EXT_TRY(dir.find({"..",2},parent));
                if (!refs[parent.ino].parent && parent.ino!=number) continue;
                if (n.flags() & protectedFlags || queued>=v.inodes) return corrupt;
                ref.parent=2;
                queue[queued++]=number;
                EXT_TRY(descend());
                // The front of the BFS queue is no longer in use.
                queue[rescued++]=number;
            }
        }
        // All reachable directories have now been scanned, including the
        // contents of rescued subtrees. Track only the remaining loose files.
        for (U32 g=0;g<v.groups;++g) {
            Group group;
            EXT_TRY(group.load(tx,g));
            Page *im;
            EXT_TRY(tx.page(group.imap,im));
            for (U32 i=0;i<v.ipg;++i) {
                U32 number=g*v.ipg+i+1;
                Ref &ref=refs[number];
                if (!bit(im->bytes(),i) || number<v.firstInode || ref.parent || ref.seen) continue;
                Inode n;
                EXT_TRY(n.load(tx,number));
                if (n.type==directory || (n.flags() & protectedFlags)) return corrupt;
                EXT_TRY(inspect(n));
                ref.seen=1;
                ref.links=n.links();
                queue[rescued++]=number;
            }
        }
        return ok;
    }
    int linkRecovered() {
        if (!rescued) return ok;
        Inode parent;
        int rc=resolve(tx,"/lost+found",parent);
        if (rc==absent) {
            EXT_TRY(addName(tx,"/lost+found",directory));
            EXT_TRY(resolve(tx,"/lost+found",parent));
            EXT_TRY(Attributes(tx,parent).changeMode(0700));
        } else if (rc) return rc;
        if (parent.type!=directory) return corrupt;
        Directory dir(tx,parent);
        for (U32 i=0;i<rescued;++i) {
            U32 number=queue[i];
            char text[11];
            U32 index=sizeof(text),value=number;
            do { text[--index]=char('0'+value%10); value/=10; } while (value);
            text[--index]='#';
            Name leaf{text+index,U32(sizeof(text)-index)};
            Inode child;
            EXT_TRY(child.load(tx,number));
            Record existing;
            rc=dir.find(leaf,existing);
            if (rc!=absent) return rc ? rc : exists;
            EXT_TRY(dir.insert(leaf,child));
            if (child.type==directory) {
                EXT_TRY(Directory(tx,child).replace({"..",2},2,parent));
                EXT_TRY(parent.changeLinks(1));
            }
        }
        return ok;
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
                if (!repairing) return corrupt;
                assignBit(bm->bytes(),i,used);
                bm->kind=Kind::bitmap;
            }
            if (!used) ++free;
        }
        for (U32 i=0;i<v.ipg;++i) {
            U32 n=g*v.ipg+i+1;
            const Ref &ref=refs[n];
            bool used=n<v.firstInode || ref.parent || ref.seen;
            if (ref.seen!=ref.links) {
                if (!repairing || !ref.seen || ref.seen>maxLinks) return corrupt;
                Inode child;
                EXT_TRY(child.load(tx,n));
                put16(child.raw+26,ref.seen);
                child.dirty();
            }
            if (bit(im->bytes(),i)!=used) {
                if (!repairing || !used) return corrupt;
                assignBit(im->bytes(),i);
                im->kind=Kind::bitmap;
            }
            if (!used) ++unused;
        }
        if (free!=u16(group.d+12) || unused!=u16(group.d+14) ||
            dirs[g]!=u16(group.d+16)) {
            if (!repairing && !v.alternate) return corrupt;
            put16(group.d+12,free); put16(group.d+14,unused); put16(group.d+16,dirs[g]);
            group.descriptor->kind=Kind::summary;
        }
        freeBlocks+=free; freeInodes+=unused;
        return ok;
    }
public:
    Audit(Volume &vol,bool repair,bool deep,bool rescue=false):v(vol),tx(v),owned(v,ceilDiv(v.blocks,8)),
        refs(v,U64(v.inodes)+1),queue(v,v.inodes),dirs(v,v.groups),attrs(v,v.inodes),
        repairing(repair),scrub(deep),reconnect(repair && rescue),data(v,deep ? v.bs : 1) {
        tx.rebuilding=repair;
    }
    int run() {
        if (!owned || !refs || !queue || !dirs || !attrs || !data) return oom;
        if (v.tiny()) return unsupported;
        EXT_TRY(reserved());
        refs[2].parent=2;
        queue[queued++]=2;
        EXT_TRY(descend());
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
        EXT_TRY(detached());
        for (U32 i=0;i<unique;++i) if (attrs[i].used!=attrs[i].total) {
            if (!repairing) return corrupt;
            Page *p;
            EXT_TRY(tx.page(attrs[i].block,p));
            put32(p->bytes()+4,attrs[i].used);
            p->kind=Kind::inode;
        }
        U64 blocks=0,inodes=0;
        for (U32 g=0;g<v.groups;++g) EXT_TRY(summary(g,blocks,inodes));
        if (repairing) {
            put32(tx.sb+12,blocks); put32(tx.sb+16,inodes);
            tx.rebuilding=false;
            EXT_TRY(linkRecovered());
            if (v.alternate) {
                if (v.revision) put16(tx.sb+90,0);
                for (U32 i=0;i<v.descriptors;++i) {
                    U32 group=i*(v.bs/32);
                    U32 from=v.descriptorBlock(group),to=v.Geometry::descriptorBlock(group);
                    if (from==to) continue;
                    Page *source,*primary;
                    EXT_TRY(tx.page(from,source));
                    EXT_TRY(tx.page(to,primary));
                    memcpy(primary->bytes(),source->bytes(),v.bs);
                    primary->kind=Kind::summary;
                }
            }
            if (!v.mountedWrite) v.startMount(tx.sb);
            EXT_TRY(tx.commit());
            v.mountedWrite=true;
        } else if (v.alternate) {
            // Backups intentionally do not track day-to-day counter changes.
            put32(v.super+12,blocks);
            put32(v.super+16,inodes);
        } else if (blocks!=u32(tx.sb+12) || inodes!=u32(tx.sb+16)) return corrupt;
        v.checked=true;
        return ok;
    }
};
inline int preflight(Volume &v) {
    EXT_TRY(v.writable());
    if (!v.mountedWrite) return corrupt;
    return v.checked ? ok : Audit(v,false,false).run();
}
} // namespace ext2
