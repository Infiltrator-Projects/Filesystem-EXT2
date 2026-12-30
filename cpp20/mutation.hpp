// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "device.hpp"

namespace ext2 {
// Pages belong to one operation. Their addresses stay stable across lookups.
// All allocations, reads and tree validation precede the first disk write.
enum class Kind : Byte { clean, payload, bitmap, pointer, inode, directory, retire, summary };
struct Page {
    Page *next, *collision;
    U32 block;
    Kind kind;
    bool attempted;
    Byte *bytes() { return reinterpret_cast<Byte *>(this+1); }
    Byte *before(U32 bs) { return bytes()+bs; }
};

class Mutation {
    static constexpr U32 buckets=127;
    Page *index[buckets]{};
    Page *list{};
    Byte saved[1024]{};
    Reservation *current{},*fresh{};
    Reservation pending{};
    int send(Page &p, const Byte *data) {
        p.attempted=true;
        return v.write(v.offset(p.block),data,v.bs);
    }
    int stage(Kind role) {
        bool wrote=false;
        for (Page *p=list; p; p=p->next) {
            if (p->kind!=role) continue;
            EXT_TRY(send(*p,p->bytes()));
            wrote=true;
        }
        return wrote ? v.flush() : ok;
    }
    int state(Byte *s, U32 value) {
        put16(s+58,value);
        EXT_TRY(v.write(1024,s,1024));
        return v.flush();
    }
    int publish(Byte *work) {
        // EXT2 has no intent log. Keep the primary in ERROR_FS until the last
        // barrier. The union retains every old owner during pointer changes.
        memcpy(work,saved,1024);
        EXT_TRY(state(work,2));
        EXT_TRY(stage(Kind::payload));
        if (verifyPayload) {
            for (Page *p=list;p;p=p->next) if (p->kind==Kind::payload) {
                EXT_TRY(v.read(v.offset(p->block),work,v.bs));
                if (memcmp(work,p->bytes(),v.bs)) return io;
            }
        }
        bool maps=false;
        for (Page *p=list; p; p=p->next) {
            if (p->kind!=Kind::bitmap) continue;
            for (U32 i=0;i<v.bs;++i) work[i]=p->bytes()[i]|p->before(v.bs)[i];
            EXT_TRY(send(*p,work));
            maps=true;
        }
        if (maps) EXT_TRY(v.flush());
        EXT_TRY(stage(Kind::pointer));
        EXT_TRY(stage(Kind::inode));
        EXT_TRY(stage(Kind::directory));
        EXT_TRY(stage(Kind::retire));
        EXT_TRY(stage(Kind::bitmap));
        EXT_TRY(stage(Kind::summary));
        v.superTime(sb,48);
        EXT_TRY(state(sb,2));
        // A durable operation ends with the mount still active. Only the
        // final unmount is allowed to restore the saved valid bit.
        return state(sb,v.mountState&2u);
    }
    void undo(Byte *work) {
        // A failing flush has an indeterminate persistence result. Mark the
        // disk again before undo and never bless a partial restoration.
        memcpy(work,saved,1024);
        bool bad=state(work,2)!=ok;
        for (Page *p=list; p; p=p->next)
            if (p->attempted && send(*p,p->before(v.bs))) bad=true;
        if (v.flush()) bad=true;
        if (!bad && state(saved,u16(saved+58))) bad=true;
        if (bad) {
            v.poisoned=true;
            (void)state(work,2);
        }
    }
public:
    Volume &v;
    Byte sb[1024]{};
    U32 hint,orphan{},truncated{},retired{};
    U32 debtGroup{UINT32_MAX};
    bool directoryClaim{};
    // Only a regular file's mapping uses a reservation. Keep speculative
    // changes local to this transaction until its last barrier succeeds.
    int reservation(U32 number,Reservation *&out) {
        out=nullptr;
        if (!number || (v.policy.flags&IFS_EXT2_NO_RESERVATION)) return ok;
        if (!pending.inode) {
            current=v.window(number);
            if (current) pending=*current;
            else {
                void *mem=v.allocate(sizeof(Reservation));
                if (!mem) return oom;
                fresh=new(mem) Reservation{};
                pending.inode=number;
            }
        }
        if (pending.inode!=number) return invalid;
        if (pending.goal) out=&pending;
        return ok;
    }
    // Used only while reconstructing ownership. A complete, non-overlapping
    // namespace must be proved before any corrected maps can be committed.
    bool rebuilding{};
    bool closing{},verifyPayload{};
    explicit Mutation(Volume &volume) : v(volume),hint(v.hint) {
        memcpy(saved,v.super,1024);
        memcpy(sb,saved,1024);
    }
    Mutation(const Mutation &)=delete;
    ~Mutation() {
        v.release(fresh);
        while (list) {
            Page *p=list;
            list=p->next;
            v.release(p);
        }
    }
    int page(U32 block, Page *&out) {
        if (block>=v.blocks) return corrupt;
        Page *&head=index[block%buckets];
        for (Page *p=head;p;p=p->collision)
            if (p->block==block) { out=p; return ok; }
        if (v.cancelled()) return busy;
        void *mem=v.allocate(sizeof(Page)+2*v.bs);
        if (!mem) return oom;
        auto *p=new(mem) Page{list,head,block,Kind::clean,false};
        list=head=p;
        EXT_TRY(v.read(v.offset(block),p->bytes(),v.bs));
        memcpy(p->before(v.bs),p->bytes(),v.bs);
        out=p;
        return ok;
    }
    int dynamicRevision() {
        if (v.revision || u32(sb+76)) return ok;
        if (!(v.policy.flags & IFS_EXT2_UPGRADE_REV0)) return unsupported;
        put32(sb+76,1);
        put32(sb+84,v.firstInode);
        put16(sb+88,v.inodeBytes);
        return ok;
    }
    int fileSize(U64 size) {
        if (size<=0x7fffffff || (u32(sb+100)&largeFile)) return ok;
        EXT_TRY(dynamicRevision());
        put32(sb+100,u32(sb+100)|largeFile);
        return ok;
    }
    int commit(bool accessOnly=false) {
        if (v.readonly()) return denied;
        if (v.poisoned) return io;
        if (v.cancelled()) return busy;
        Buffer<> scratch(v,v.bs);
        if (!scratch) return oom;
        // A revision upgrade or first large file / EA changes the way
        // existing inodes are interpreted. Replicas must retain this change
        // across recovery even though their free counts normally lag.
        if (!v.alternate && (v.revision!=u32(sb+76) || v.compat!=u32(sb+92) ||
                             v.roCompat!=u32(sb+100))) {
            for (U32 g=1;g<v.groups;++g) if (v.hasSuper(g)) {
                Page *copy;
                EXT_TRY(page(v.start(g),copy));
                Byte *p=copy->bytes();
                if (u16(p+56)!=0xef53 || u32(p+4)!=v.blocks ||
                    (v.revision && memcmp(p+104,sb+104,16))) return corrupt;
                memcpy(p,sb,1024);
                put16(p+90,g);
                copy->kind=Kind::summary;
            }
        }
        // The backup is the source for restoration. Undo must re-create
        // exactly the primary bytes present before the attempt, even if bad.
        if (v.alternate) EXT_TRY(v.read(1024,saved,1024));
        int rc=publish(scratch.get());
        if (rc) { undo(scratch.get()); return rc; }
        memcpy(v.super,sb,1024);
        v.revision=u32(sb+76);
        v.compat=u32(sb+92);
        v.roCompat=u32(sb+100);
        v.hint=hint;
        if (v.debts && debtGroup<v.groups) {
            Byte &debt=v.debts[debtGroup];
            if (directoryClaim) { if (debt<255) ++debt; }
            else if (debt) --debt;
        }
        if (current) *current=pending;
        if (fresh) {
            pending.next=v.windows;
            *fresh=pending;
            v.windows=fresh;
            fresh=nullptr;
        }
        if (truncated) v.discardWindow(truncated);
        if (retired) v.discardWindow(retired,true);
        if (orphan) {
            ++v.unlinked;
            for (Handle *f=v.handles;f;f=f->next)
                if (f->number==orphan) f->unlinked=true;
        }
        if (closing) --v.unlinked;
        if (!accessOnly) ++v.epoch;
        return ok;
    }
};

struct Group {
    Page *descriptor{};
    Byte *d{};
    U32 number{},base{},count{},map{},imap{},table{},prefix{};
    int load(Mutation &tx,U32 g) {
        const Volume &v=tx.v;
        if (g>=v.groups) return corrupt;
        number=g; base=v.start(g); count=v.span(g); prefix=v.prefix(g);
        EXT_TRY(tx.page(v.descriptorBlock(g),descriptor));
        d=descriptor->bytes()+g%(v.bs/32)*32;
        map=u32(d); imap=u32(d+4); table=u32(d+8);
        auto inside=[&](U32 n) { return n>=base && n-base>=prefix && n-base<count; };
        if (!inside(map) || !inside(imap) || !inside(table) || map==imap ||
            v.tableBlocks>count-(table-base) || map-table<v.tableBlocks ||
            imap-table<v.tableBlocks) return corrupt;
        return ok;
    }
    bool metadata(const Volume &v,U32 n) const {
        return n-base<prefix || n==map || n==imap || n-table<v.tableBlocks;
    }
    int change(U32 offset,int delta,U32 max) {
        U32 value=u16(d+offset);
        if ((delta<0 && !value) || (delta>0 && (value>=max || value>=65535))) return corrupt;
        put16(d+offset,value+delta);
        descriptor->kind=Kind::summary;
        return ok;
    }
};

struct Allocator {
    Mutation &tx;
    Volume &v;
    explicit Allocator(Mutation &m):tx(m),v(m.v) {}
    int check(U32 n) {
        if (!n || n<v.first || n>=v.blocks) return corrupt;
        Group g;
        EXT_TRY(g.load(tx,v.groupOf(n)));
        if (g.metadata(v,n)) return corrupt;
        Page *p;
        EXT_TRY(tx.page(g.map,p));
        return tx.rebuilding || bit(p->bytes(),n-g.base) ? ok : corrupt;
    }
    int toggle(Group &g, bool inode, U32 k, bool take, bool directory=false) {
        if (k >= (inode ? v.ipg : g.count)) return corrupt;
        if (inode ? U64(g.number)*v.ipg+k+1<v.firstInode : g.metadata(v,g.base+k))
            return corrupt;
        Page *p;
        EXT_TRY(tx.page(inode ? g.imap : g.map,p));
        if (bit(p->bytes(),k)==take) return corrupt;
        Byte *total=tx.sb+(inode ? 16 : 12);
        U32 old=u32(total);
        if (take ? !old : old>=(inode ? v.inodes : v.blocks)) return corrupt;
        EXT_TRY(g.change(inode ? 14 : 12,take ? -1 : 1,inode ? v.ipg : g.count));
        if (directory) EXT_TRY(g.change(16,take ? 1 : -1,v.ipg));
        assignBit(p->bytes(),k,take);
        p->kind=Kind::bitmap;
        put32(total,old+(take ? -1 : 1));
        return ok;
    }
    int exact(U32 n,bool take) {
        if (n<v.first || n>=v.blocks) return corrupt;
        Group g;
        EXT_TRY(g.load(tx,v.groupOf(n)));
        return toggle(g,false,n-g.base,take);
    }
    int freeInode(U32 n,bool directory) {
        Group g;
        EXT_TRY(g.load(tx,(n-1)/v.ipg));
        return toggle(g,true,(n-1)%v.ipg,false,directory);
    }
    int takeBlock(Group &g,U32 bitIndex,U32 &number) {
        EXT_TRY(toggle(g,false,bitIndex,true));
        number=g.base+bitIndex;
        tx.hint=number+1;
        return ok;
    }
    int prefer(Reservation &r,U32 near,U32 &number) {
        // Allocate within the current window first. A bitmap recheck is
        // essential because allocation without a reservation can use it.
        if (r.cursor<r.end) {
            Group g;
            EXT_TRY(g.load(tx,v.groupOf(r.cursor)));
            Page *map;
            EXT_TRY(tx.page(g.map,map));
            while (r.cursor<r.end) {
                U32 k=r.cursor++-g.base;
                if (bit(map->bytes(),k)) continue;
                ++r.hits;
                return takeBlock(g,k,number);
            }
        }
        if (r.hits>(r.end-r.begin)/2)
            r.goal=least(2*r.goal,IFS_EXT2_RESERVATION_MAX);
        U32 start=r.end && r.end<v.blocks ? v.groupOf(r.end) : near;
        U32 next=r.end ? r.end : tx.hint;
        r.discard();
        for (U32 i=0;i<v.groups;++i) {
            Group g;
            EXT_TRY(g.load(tx,(start+i)%v.groups));
            if (!u16(g.d+12)) continue;
            Page *map;
            EXT_TRY(tx.page(g.map,map));
            U32 initial=next-g.base<g.count ? next-g.base : 0;
            for (U32 j=0;j<g.count;++j) {
                U32 k=(initial+j)%g.count;
                if (bit(map->bytes(),k)) continue;
                U32 first=g.base+k,last=least(U64(first)+r.goal,U64(g.base)+g.count);
                bool overlaps=false;
                for (auto *other=v.windows;other;other=other->next) {
                    if (other->inode==r.inode || !other->end) continue;
                    if (other->begin<=first && first<other->end) {
                        overlaps=true;
                        break;
                    }
                    if (first<other->begin && other->begin<last) last=other->begin;
                }
                if (overlaps) continue;
                r.begin=first; r.end=last; r.cursor=first+1; r.hits=1;
                return takeBlock(g,k,number);
            }
        }
        // A preference cannot strand the last free space.
        return absent;
    }
    int reserve(bool inode, U32 near, U32 &number, bool directory=false,U32 owner=0) {
        if (!inode && !v.privilegedBlocks() && u32(tx.sb+12)<=u32(tx.sb+8)) return full;
        if (owner) {
            Reservation *r;
            EXT_TRY(tx.reservation(owner,r));
            if (r) {
                int rc=prefer(*r,near,number);
                if (rc!=absent) return rc;
            }
        }
        U32 start=near;
        if (!inode && tx.hint>=v.first && tx.hint<v.blocks &&
            v.groupOf(tx.hint)==near) start=v.groupOf(tx.hint);
        for (U32 i=0;i<v.groups;++i) {
            Group g;
            EXT_TRY(g.load(tx,(start+i)%v.groups));
            if (!u16(g.d+(inode ? 14 : 12))) continue;
            Page *p;
            EXT_TRY(tx.page(inode ? g.imap : g.map,p));
            U32 count=inode ? v.ipg : g.count;
            U32 initial=!inode && tx.hint-g.base<count ? tx.hint-g.base : 0;
            for (U32 j=0;j<count;++j) {
                U32 k=(initial+j)%count;
                if (bit(p->bytes(),k)) continue;
                EXT_TRY(toggle(g,inode,k,true,directory));
                number=inode ? g.number*v.ipg+k+1 : g.base+k;
                if (!inode) tx.hint=number+1;
                return ok;
            }
            return corrupt;
        }
        return full;
    }
};
} // namespace ext2
