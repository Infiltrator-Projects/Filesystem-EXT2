// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "htree.hpp"
namespace ext2 {
struct Name {
    const char *p{};
    U32 len{};
    bool is(const char *s) const { return strlen(s)==len && !memcmp(p,s,len); }
    bool dot() const { return is(".") || is(".."); }
};
struct Record {
    Byte *raw{};
    Name name{};
    U32 ino{},span{},type{};
    Page *page{};
    int parse(Volume &v, Page *p, U32 pos) {
        if (pos%4 || pos+8>v.bs) return corrupt;
        page=p;
        raw=p->bytes()+pos;
        ino=u32(raw);
        span=u16(raw+4);
        if (v.bs==65536 && span==65535) span=65536;
        U32 n=(v.incompat&fileType) ? raw[6] : u16(raw+6);
        type=(v.incompat&fileType) ? raw[7] : 0;
        if (span<8 || span%4 || span>v.bs-pos || ino>v.inodes ||
            n>255 || align4(8+n)>span) return corrupt;
        name={reinterpret_cast<char *>(raw+8),n};
        if (ino && (!n || type>7 || memchr(name.p,0,n) || memchr(name.p,'/',n))) return corrupt;
        return ok;
    }
    static void write(const Volume &v,Byte *p,U32 space,U32 ino,U32 type,Name name) {
        memset(p,0,space);
        put32(p,ino);
        put16(p+4,space==65536 ? 65535 : space);
        p[6]=name.len;
        if (v.incompat&fileType) p[7]=types[type];
        memcpy(p+8,name.p,name.len);
    }
};

class Directory {
    Mutation &tx;
    Volume &v;
    Inode &dir;
    BlockMapper mapper;
    void changed(Page *page) {
        // As in the classic linear EXT2 writer, drop the optional index
        // flag on mutation. Interior index blocks have unused dirents.
        put32(dir.raw+32,dir.flags() & ~indexed);
        dir.touch(v,true);
        if (page->kind!=Kind::payload) page->kind=Kind::directory;
    }
public:
    Directory(Mutation &m,Inode &d):tx(m),v(m.v),dir(d),mapper(m,d) {}
    int next(U64 &cursor,Record &entry,bool includeEmpty=false) {
        if (dir.type!=directory) return invalid;
        while (cursor<dir.size()) {
            Page *page;
            EXT_TRY(mapper.block(cursor/v.bs,page));
            if (!page) return corrupt;
            EXT_TRY(entry.parse(v,page,cursor%v.bs));
            cursor+=entry.span;
            if (entry.ino || includeEmpty) return ok;
        }
        return done;
    }
    // Use the index for lookups and walk every edge during the ownership
    // audit. Hash intervals narrow the search. The full name decides a hit.
    int index(Name name,Record *result) {
        Page *root;
        EXT_TRY(mapper.block(0,root));
        if (!root || !(v.compat&dirIndex)) return corrupt;
        Byte *header=root->bytes();
        if (u16(header+4)!=12 || u16(header+16)!=v.bs-12 || u32(header+24) ||
            header[29]!=8 || header[31]) return corrupt;
        if (header[28]>5 || header[30]>1) return unsupported;
        DirectoryHash hash(tx.sb,header[28]);
        U32 target=result ? hash.major(name.p,name.len) : 0;
        U32 pages=dir.size()/v.bs;
        Buffer<> seen(v,result ? 1 : ceilDiv(pages,8));
        if (!seen) return oom;
        bool found=false;
        U32 visited=1;
        auto descend=[&](auto &self,Page *p,U32 offset,U32 depth,U64 start,U64 end)->int {
            Byte *entries=p->bytes()+offset;
            U32 limit=u16(entries),count=u16(entries+2);
            if (limit!=(v.bs-offset)/8 || !count || count>limit) return corrupt;
            U64 low=start;
            for (U32 i=0;i<count;++i) {
                U64 high=i+1<count ? u32(entries+8*i+8) : end;
                U32 block=u32(entries+8*i+4);
                if (!block || block>=pages || low>high || high>end ||
                    (low==high && !(low&1))) return corrupt;
                U64 begin=low&~1ull;
                low=high;
                if (result && (target<begin || target>=high)) continue;
                if (!result) {
                    if (bit(seen.get(),block)) return corrupt;
                    assignBit(seen.get(),block);
                    ++visited;
                }
                Page *child;
                EXT_TRY(mapper.block(block,child));
                if (!child) return corrupt;
                if (depth) {
                    Byte *q=child->bytes();
                    if (u32(q) || u16(q+4)!=(v.bs==65536 ? 65535 : v.bs)) return corrupt;
                    EXT_TRY(self(self,child,8,depth-1,begin,high));
                    continue;
                }
                for (U32 pos=0;pos<v.bs;) {
                    Record r;
                    EXT_TRY(r.parse(v,child,pos));
                    pos+=r.span;
                    if (!r.ino) continue;
                    if (r.name.dot()) return corrupt;
                    U32 value=hash.major(r.name.p,r.name.len);
                    if (value<begin || value>=high) return corrupt;
                    if (result && value==target && r.name.len==name.len &&
                        !memcmp(r.name.p,name.p,name.len)) {
                        if (found) return corrupt;
                        *result=r;
                        found=true;
                    }
                }
            }
            return ok;
        };
        EXT_TRY(descend(descend,root,32,header[30],0,1ull<<32));
        if (!result) return visited==pages ? ok : corrupt;
        return found ? ok : absent;
    }

    int find(Name name,Record &entry) {
        if ((dir.flags()&indexed) && !name.dot()) return index(name,&entry);
        U64 pos=0;
        for (;;) {
            int rc=next(pos,entry);
            if (rc) return rc==done ? absent : rc;
            if (name.len==entry.name.len && !memcmp(name.p,entry.name.p,name.len)) return ok;
        }
    }
    int lookup(Name name,Inode &child) {
        Record r;
        EXT_TRY(find(name,r));
        EXT_TRY(child.load(tx,r.ino));
        if (r.type && r.type!=types[child.type]) return corrupt;
        return ok;
    }
    int insert(Name name,const Inode &child) {
        EXT_TRY(dir.mutableData());
        U64 pos=0;
        U32 need=align4(8+name.len);
        Record r;
        for (;;) {
            int rc=next(pos,r,true);
            if (rc==done) break;
            if (rc) return rc;
            U32 used=r.ino ? align4(8+r.name.len) : 0;
            if (r.span-used<need) continue;
            if (used) put16(r.raw+4,used);
            Record::write(v,r.raw+used,r.span-used,child.number,child.type,name);
            changed(r.page);
            return ok;
        }
        if (dir.size()>UINT32_MAX-v.bs) return full;
        Page *page;
        EXT_TRY(mapper.block(dir.size()/v.bs,page,true));
        Record::write(v,page->bytes(),v.bs,child.number,child.type,name);
        dir.length(dir.size()+v.bs);
        changed(page);
        return ok;
    }
    int replace(Name name,U32 expected,const Inode &child) {
        EXT_TRY(dir.mutableData());
        if (dir.flags() & appendOnly) return denied;
        Record r;
        EXT_TRY(find(name,r));
        if (r.ino!=expected) return corrupt;
        put32(r.raw,child.number);
        if (v.incompat&fileType) r.raw[7]=types[child.type];
        changed(r.page);
        return ok;
    }
    int erase(Name name,U32 expected) {
        EXT_TRY(dir.mutableData());
        if (dir.flags() & appendOnly) return denied;
        Record r,prev;
        U64 pos=0;
        for (;;) {
            int rc=next(pos,r,true);
            if (rc) return rc==done ? absent : rc;
            if (r.ino==expected && r.name.len==name.len && !memcmp(r.name.p,name.p,name.len)) {
                memset(r.raw,0,r.span);
                U32 length=r.span;
                Byte *start=r.raw;
                if (prev.page==r.page) { start=prev.raw; length+=prev.span; }
                put16(start+4,length==65536 ? 65535 : length);
                changed(r.page);
                return ok;
            }
            prev=r;
        }
    }
    int empty(U32 parent) {
        U64 pos=0; Record r;
        unsigned self=0,up=0;
        for (;;) {
            int rc=next(pos,r);
            if (rc==done) break;
            if (rc) return rc;
            if (r.name.is(".") && r.ino==dir.number) ++self;
            else if (r.name.is("..") && r.ino==parent) ++up;
            else return busy;
        }
        return self==1 && up==1 && dir.links()==2 ? ok : corrupt;
    }
};

inline int readLink(Mutation &tx,Inode &n,char *out,U32 cap,U32 *bytes) {
    if (n.type!=link || !bytes || !out) return invalid;
    *bytes=0;
    if (n.size()>cap) return full;
    if (n.fastLink(tx.v)) memcpy(out,n.raw+40,n.size());
    else EXT_TRY(BlockMapper(tx,n).read(0,out,n.size()));
    if (memchr(out,0,n.size())) return corrupt;
    *bytes=n.size();
    return ok;
}

// Supply this only to open(CREATE). A dangling final symlink creates its
// target in the resolved directory, even when the target was relative.
struct MissingLeaf {
    Inode parent{};
    char bytes[255]{};
    U32 len{};
};

inline bool trailingSlash(const char *s) {
    size_t len=strlen(s);
    return len && s[len-1]=='/';
}
inline Name basename(const char *path) {
    const char *end=path+strlen(path);
    while (end>path+1 && end[-1]=='/') --end;
    const char *first=end;
    while (first>path && first[-1]!='/') --first;
    return first==end ? Name{"/",1} : Name{first,U32(end-first)};
}

// Use alternate buffers for expanded targets so the firmware stack stays
// bounded. Never return a name that points inside one of these buffers.
inline int resolve(Mutation &tx,const char *path,Inode &result,bool follow=false,
                   Name *leaf=nullptr,bool parent=false,bool noLinks=false,
                   MissingLeaf *missing=nullptr) {
    if (!path || path[0]!='/' || strnlen(path,4096)>=4096) return invalid;
    Inode current;
    EXT_TRY(current.load(tx,2));
    if (current.type!=directory) return corrupt;
    if (leaf) *leaf=basename(path);
    Buffer<> work(tx.v,8192);
    if (!work) return oom;
    const char *p=path;
    unsigned hops=0;
    while (*p) {
        if (current.type!=directory) return absent;
        while (*p=='/') ++p;
        if (!*p) break;
        const char *start=p;
        while (*p && *p!='/') ++p;
        Name name{start,U32(p-start)};
        if (name.len>255) return invalid;
        const char *next=p;
        while (*next=='/') ++next;
        if (parent && !*next) {
            if (name.dot()) return invalid;
            result=current;
            return ok;
        }
        if (name.is(".") || (current.number==2 && name.is(".."))) continue;
        Inode child;
        int rc=Directory(tx,current).lookup(name,child);
        if (rc==absent && missing && !*p) {
            missing->parent=current;
            missing->len=name.len;
            memcpy(missing->bytes,name.p,name.len);
        }
        if (rc) return rc;
        if (child.type==link && noLinks) return denied;
        if (child.type==link && (*p || follow)) {
            if (++hops>40 || !child.size() || child.size()+strlen(p)>=4096) return invalid;
            char *target=reinterpret_cast<char *>(work.get())+4096*(hops&1);
            U32 bytes;
            EXT_TRY(readLink(tx,child,target,4095,&bytes));
            memcpy(target+bytes,p,strlen(p)+1);
            p=target;
            if (*p=='/') EXT_TRY(current.load(tx,2));
            continue;
        }
        current=child;
    }
    if (parent) return invalid;
    result=current;
    return ok;
}
inline int fill(IfsFsEntryV2 *out,const Inode &n,Name name) {
    if (!out || out->structure_bytes<sizeof(*out) || !out->name) return invalid;
    if (name.len>=out->name_capacity) return full;
    memcpy(out->name,name.p,name.len);
    out->name[name.len]=0;
    out->name_bytes=name.len;
    out->size_bytes=n.size();
    out->attributes=u16(n.raw);
    out->type=n.type;
    return ok;
}
} // namespace ext2
