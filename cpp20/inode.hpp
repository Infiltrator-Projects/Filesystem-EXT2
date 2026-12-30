// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "mutation.hpp"
namespace ext2 {
constexpr U32 file=IFS_FS_ENTRY_FILE, directory=IFS_FS_ENTRY_DIRECTORY;
constexpr U32 link=IFS_FS_ENTRY_LINK, character=IFS_FS_ENTRY_CHAR_DEVICE;
constexpr U32 device=IFS_FS_ENTRY_BLOCK_DEVICE, fifo=IFS_FS_ENTRY_FIFO, socket=IFS_FS_ENTRY_SOCKET;
constexpr U32 modes[]{0,0100000,0040000,0120000,0020000,0060000,0010000,0140000};
constexpr Byte types[]{0,1,2,7,3,4,5,6};
// Linux 2.6.32 ext2_mask_flags, EXT2_FL_INHERITED and FS_FL_USER_MODIFIABLE.
// A compression preference on an ordinary inode does not imply compressed data.
constexpr U32 noDump=0x40, noAtime=0x80, dirSync=0x10000, topDir=0x20000;
constexpr U32 inheritedFlags=0x1c6ff, userFlags=0x380ff;
constexpr U32 maskFlags(U32 type,U32 flags) {
    if (type==directory) return flags;
    if (type==file) return flags & ~(dirSync|topDir);
    return flags & (noDump|noAtime);
}
struct Inode {
    U32 number{}, type{};
    Page *table{};
    Byte *raw{};
    int load(Mutation &tx,U32 n,bool fresh=false) {
        const auto &v=tx.v;
        if (!n || n>v.inodes) return corrupt;
        Group g;
        EXT_TRY(g.load(tx,(n-1)/v.ipg));
        U32 i=(n-1)%v.ipg;
        if (!v.tiny() && !tx.rebuilding) {
            Page *imap;
            EXT_TRY(tx.page(g.imap,imap));
            if (!bit(imap->bytes(),i)) return corrupt;
        }
        U64 pos=U64(i)*v.inodeBytes;
        EXT_TRY(tx.page(g.table+pos/v.bs,table));
        number=n;
        raw=table->bytes()+pos%v.bs;
        type=0;
        if (fresh) return ok;
        for (U32 k=1;k<=socket;++k)
            if ((u16(raw)&0170000)==modes[k]) { type=k; break; }
        if (!type || (!links() && !tx.rebuilding && !v.open(n,true)) || u32(raw+20)) return corrupt;
        if (flags() & unknownLayout) return unsupported;
        if (type==file && size()>v.maxSize()) return corrupt;
        if (type==directory && (!size() || size()%v.bs)) return corrupt;
        if (type==link && (!size() || size()>=v.bs)) return corrupt;
        if (type>=character && size()) return corrupt;
        return ok;
    }
    U32 links() const { return u16(raw+26); }
    U32 flags() const { return u32(raw+32); }
    U32 ea() const { return u32(raw+104); }
    U32 sectors() const { return u32(raw+28); }
    U64 size() const { return u32(raw+4) | (type==file ? U64(u32(raw+108))<<32 : 0); }
    bool fastLink(const Volume &v) const {
        return type==link && size()<=60 && sectors()==(ea() ? v.bs/512 : 0);
    }
    void dirty() {
        if (table->kind!=Kind::retire) table->kind=Kind::inode;
    }
    void length(U64 n) {
        put32(raw+4,n);
        if (type==file) put32(raw+108,n>>32);
        dirty();
    }
    void touch(const Volume &v,bool data) {
        if (U32 t=v.now()) {
            put32(raw+12,t);
            if (data) put32(raw+16,t);
        }
        dirty();
    }
    int changeLinks(int delta) {
        if (delta>0 && links()>=maxLinks) return full;
        if (delta<0 && !links()) return corrupt;
        put16(raw+26,links()+delta);
        dirty();
        return ok;
    }
    int account(const Volume &v,bool take) {
        U32 unit=v.bs/512;
        if (take ? sectors()>UINT32_MAX-unit : sectors()<unit) return take ? full : corrupt;
        put32(raw+28,take ? sectors()+unit : sectors()-unit);
        dirty();
        return ok;
    }
    int mutableData() const {
        if (flags() & immutable) return denied;
        if (u32(raw+112)) return unsupported;
        return ok;
    }
};

// One path decomposition for reads, hole discovery, allocation and moves.
// A missing indirect pointer represents its whole subtree, even at level 3.
class BlockMapper {
    Mutation &tx;
    Volume &v;
    Inode &node;
    Allocator allocator;
    U32 fan;
    int add(Byte *slot,Page *owner) {
        U32 n;
        EXT_TRY(allocator.reserve(false,(node.number-1)/v.ipg,n,false,node.type==file ? node.number : 0));
        Page *p;
        EXT_TRY(tx.page(n,p));
        memset(p->bytes(),0,v.bs);
        p->kind=Kind::payload;
        put32(slot,n);
        mark(owner);
        return node.account(v,true);
    }
    void mark(Page *owner) {
        if (owner==node.table) node.dirty();
        else if (owner->kind!=Kind::payload) owner->kind=Kind::pointer;
    }
    int prune(Byte *slot,Page *owner,U32 depth,U64 span,U64 retain) {
        U32 n=u32(slot);
        if (!n || retain>=span) return ok;
        EXT_TRY(allocator.check(n));
        if (depth) {
            Page *index;
            EXT_TRY(tx.page(n,index));
            U64 step=span/fan;
            bool live=false;
            for (U32 i=0;i<fan;++i) {
                Byte *child=index->bytes()+4*i;
                if (u32(child)) {
                    U64 start=i*step;
                    EXT_TRY(prune(child,index,depth-1,step,retain>start ? retain-start : 0));
                    live |= u32(child)!=0;
                }
            }
            if (live) return ok;
            index->kind=Kind::clean;
        }
        EXT_TRY(allocator.exact(n,false));
        EXT_TRY(node.account(v,false));
        put32(slot,0);
        mark(owner);
        return ok;
    }
public:
    BlockMapper(Mutation &m,Inode &i):tx(m),v(m.v),node(i),allocator(m),fan(v.bs/4) {}
    struct Location {
        U32 block{};
        U64 run{1};
        Byte *slot{};
        Page *owner{};
    };
    int locate(U64 logical,Location &out,bool create=false) {
        U32 depth=0,index=0;
        U64 span=1;
        if (logical<12) { index=logical; logical=0; }
        else {
            logical-=12;
            span=fan;
            depth=1;
            while (logical>=span && depth<3) { logical-=span; span*=fan; ++depth; }
            if (logical>=span) return unsupported;
            index=11+depth;
        }
        Page *owner=node.table;
        Byte *slot=node.raw+40+4*index;
        for (;;) {
            if (!u32(slot) && create) EXT_TRY(add(slot,owner));
            U32 n=u32(slot);
            if (!n) { out={0,span-logical,slot,owner}; return ok; }
            EXT_TRY(allocator.check(n));
            if (!depth) { out={n,1,slot,owner}; return ok; }
            EXT_TRY(tx.page(n,owner));
            span/=fan;
            slot=owner->bytes()+4*(logical/span);
            logical%=span;
            --depth;
        }
    }
    int block(U64 index,Page *&p,bool create=false) {
        Location loc;
        EXT_TRY(locate(index,loc,create));
        if (!loc.block) { p=nullptr; return ok; }
        return tx.page(loc.block,p);
    }
    int read(U64 pos,void *output,U32 bytes) {
        if ((!output && bytes) || pos>node.size() || bytes>node.size()-pos) return invalid;
        Byte *to=static_cast<Byte *>(output);
        while (bytes) {
            if (v.cancelled()) return busy;
            Location loc;
            EXT_TRY(locate(pos/v.bs,loc));
            U32 count=least(bytes,loc.run*v.bs-pos%v.bs);
            if (!loc.block) memset(to,0,count);
            else EXT_TRY(v.read(v.offset(loc.block)+pos%v.bs,to,count));
            pos+=count; to+=count; bytes-=count;
        }
        return ok;
    }
    int zeroTail(U64 pos) {
        if (!(pos%v.bs)) return ok;
        Page *p;
        EXT_TRY(block(pos/v.bs,p));
        if (p) {
            memset(p->bytes()+pos%v.bs,0,v.bs-pos%v.bs);
            p->kind=Kind::payload;
        }
        return ok;
    }
    int write(U64 pos,const void *input,U32 count) {
        EXT_TRY(node.mutableData());
        if ((node.flags()&appendOnly) && pos!=node.size()) return denied;
        U64 limit=v.maxSize(true);
        if (pos>limit || count>limit-pos) return unsupported;
        if (!count) return ok;
        if (node.type==file) EXT_TRY(tx.fileSize(pos+count));
        if (pos>node.size()) EXT_TRY(zeroTail(node.size()));
        auto *from=static_cast<const Byte *>(input);
        while (count) {
            Page *p;
            EXT_TRY(block(pos/v.bs,p,true));
            U32 take=least(count,v.bs-pos%v.bs);
            memcpy(p->bytes()+pos%v.bs,from,take);
            p->kind=Kind::payload;
            count-=take; pos+=take; from+=take;
        }
        if (pos>node.size()) node.length(pos);
        node.touch(v,true);
        return ok;
    }
    int resize(U64 bytes) {
        EXT_TRY(node.mutableData());
        if (node.flags()&appendOnly) return denied;
        if (bytes>v.maxSize(true)) return unsupported;
        if (node.type==file) EXT_TRY(tx.fileSize(bytes));
        if (bytes==node.size()) return ok;
        EXT_TRY(zeroTail(least(bytes,node.size())));
        if (bytes<node.size()) {
            if (node.type==file) tx.truncated=node.number;
            U64 keep=ceilDiv(bytes,v.bs), span=1;
            for (U32 i=0;i<15;++i) {
                if (i>=12) span*=fan;
                EXT_TRY(prune(node.raw+40+4*i,node.table,i<12 ? 0 : i-11,span,keep));
                keep-=least(keep,span);
            }
        }
        node.length(bytes);
        node.touch(v,true);
        return ok;
    }
    int move(U64 logical,U32 target) {
        Location loc;
        EXT_TRY(locate(logical,loc));
        if (!loc.block) return corrupt;
        EXT_TRY(allocator.exact(target,true));
        Page *dest;
        EXT_TRY(tx.page(target,dest));
        EXT_TRY(v.read(v.offset(loc.block),dest->bytes(),v.bs));
        dest->kind=Kind::payload;
        EXT_TRY(allocator.exact(loc.block,false));
        put32(loc.slot,target);
        mark(loc.owner);
        return ok;
    }
};
} // namespace ext2
