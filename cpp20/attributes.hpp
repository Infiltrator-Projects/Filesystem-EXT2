// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "directory.hpp"
namespace ext2 {
struct Key {
    U32 index;
    Name name;
    int parse(const char *s) {
        if (!s) return invalid;
        if (!strcmp(s,"system.posix_acl_access")) { *this={2,{"",0}}; return ok; }
        if (!strcmp(s,"system.posix_acl_default")) { *this={3,{"",0}}; return ok; }
        struct Prefix { U32 id; const char *text; };
        constexpr Prefix prefixes[]{{1,"user."},{4,"trusted."},{6,"security."}};
        for (auto prefix : prefixes) {
            size_t len=strlen(prefix.text);
            if (strncmp(s,prefix.text,len)) continue;
            *this={prefix.id,{s+len,U32(strnlen(s+len,256))}};
            return name.len && name.len<256 ? ok : invalid;
        }
        return unsupported;
    }
    int access(const Volume &v) const {
        if (index==1 && (v.policy.flags&IFS_EXT2_NO_USER_XATTR)) return unsupported;
        if ((index==2 || index==3) && (v.policy.flags&IFS_EXT2_NO_ACL)) return unsupported;
        if (index==4 && v.policy.uid) return denied;
        return ok;
    }
    const char *prefix() const {
        switch (index) {
        case 1: return "user.";
        case 2: return "system.posix_acl_access";
        case 3: return "system.posix_acl_default";
        case 4: return "trusted.";
        case 6: return "security.";
        default: return nullptr;
        }
    }
    int compare(Key other) const {
        if (other.index!=index) return int(index)-int(other.index);
        if (other.name.len!=name.len) return int(name.len)-int(other.name.len);
        return memcmp(name.p,other.name.p,name.len);
    }
};
constexpr Key accessKey{2,{"",0}}, defaultKey{3,{"",0}};
struct Value { const Byte *p; U32 size; };

// Linux EXT2 ACL version 1 uses short entries for classes and long ones
// for named users/groups. The mask, when present, supplies the group bits.
struct Acl {
    U32 owner{},group{},mask{},other{};
    int decode(Value val) {
        if (val.size<16 || u32(val.p)!=1) return invalid;
        U32 last=0,previous=0;
        bool named=false;
        for (U32 i=4;i<val.size;) {
            if (val.size-i<4) return invalid;
            U32 tag=u16(val.p+i);
            if (u16(val.p+i+2)>7 || tag<last) return invalid;
            switch (tag) {
            case 1: if (last) return invalid; owner=i; break;
            case 2: case 8: {
                if (!owner || (tag==8 && !group) || val.size-i<8) return invalid;
                U32 id=u32(val.p+i+4);
                if (id==UINT32_MAX || (last==tag && id<=previous)) return invalid;
                previous=id; named=true; i+=4; break;
            }
            case 4: if (!owner || group) return invalid; group=i; break;
            case 16: if (!group || mask) return invalid; mask=i; break;
            case 32: if (!group || (named && !mask) || val.size-i!=4) return invalid;
                other=i; break;
            default: return invalid;
            }
            i+=4;
            last=tag;
        }
        return other ? ok : invalid;
    }
    U32 mode(const Byte *p) const {
        return (u16(p+owner+2)<<6) | (u16(p+(mask ? mask : group)+2)<<3) | u16(p+other+2);
    }
    void chmod(Byte *p,U32 mode,bool inherit) const {
        auto set=[&](U32 pos,U32 shift) {
            U32 perm=(mode>>shift)&7;
            if (inherit) perm&=u16(p+pos+2);
            put16(p+pos+2,perm);
        };
        set(owner,6); set(mask ? mask : group,3); set(other,0);
    }
};

class Attributes {
    Mutation &tx;
    Inode &node;
    Volume &v;
    Page *page{};
    static constexpr U32 magic=0xea020000;
    static U32 hash(Key k,Value val,bool sign=false) {
        U32 h=0;
        for (U32 i=0;i<k.name.len;++i) {
            Byte c=k.name.p[i];
            h=(h<<5)^(h>>27)^(sign ? U32(int8_t(c)) : U32(c));
        }
        for (U32 i=0;i<val.size;i+=4) {
            U32 word=0;
            for (U32 j=0;j<4 && i+j<val.size;++j) word|=U32(val.p[i+j])<<(8*j);
            h=(h<<16)^(h>>16)^word;
        }
        return h;
    }
    // Sharing is optional on a cache miss. A hint can outlive a rollback,
    // unlink or resize, so it cannot by itself establish ownership.
    int candidate(const Byte *image,U32 digest,U32 &block) {
        block=0;
        if (!digest) return ok;
        auto hint=v.hints[digest%32];
        if (!hint.inode || hint.inode==node.number || hint.inode>v.inodes ||
            hint.block>=v.blocks || hint.block==node.ea()) return ok;
        Group g;
        EXT_TRY(g.load(tx,(hint.inode-1)/v.ipg));
        Page *bitmap;
        EXT_TRY(tx.page(g.imap,bitmap));
        if (!bit(bitmap->bytes(),(hint.inode-1)%v.ipg)) return ok;
        Inode other;
        EXT_TRY(other.load(tx,hint.inode,true));
        if (u32(other.raw+100)!=hint.generation || other.ea()!=hint.block) return ok;
        EXT_TRY(Allocator(tx).check(hint.block));
        Page *p;
        EXT_TRY(tx.page(hint.block,p));
        U32 count=u32(p->bytes()+4);
        if (u32(p->bytes())!=magic || !count || count>=1024 ||
            memcmp(image+8,p->bytes()+8,v.bs-8)) return ok;
        put32(p->bytes()+4,count+1);
        p->kind=Kind::pointer;
        block=hint.block;
        return ok;
    }
    int save(Byte *image) {
        U32 digest=u32(image+12),block;
        EXT_TRY(candidate(image,digest,block));
        if (!block && node.ea() && page && u32(page->bytes()+4)==1) {
            // An unshared block can be updated even on a full filesystem.
            memcpy(page->bytes(),image,v.bs);
            page->kind=Kind::payload;
        } else {
            if (!block) {
                EXT_TRY(Allocator(tx).reserve(false,(node.number-1)/v.ipg,block));
                Page *fresh;
                EXT_TRY(tx.page(block,fresh));
                memcpy(fresh->bytes(),image,v.bs);
                fresh->kind=Kind::payload;
            }
            EXT_TRY(drop());
            put32(node.raw+104,block);
            EXT_TRY(node.account(v,true));
        }
        if (digest) v.hints[digest%32]={node.number,node.ea(),u32(node.raw+100)};
        put32(tx.sb+92,u32(tx.sb+92)|extAttr);
        return ok;
    }
    // Some tools place small values after i_extra_isize. Offsets in that
    // area are relative to the first entry. External offsets start at the
    // block header. The kernel-compatible writer uses external storage.
    int body(U32 &start) const {
        start=0;
        if (v.inodeBytes==128) return ok;
        U32 extra=u16(node.raw+128);
        if (extra%4 || extra>v.inodeBytes-128) return corrupt;
        U32 pos=128+extra;
        if (pos+4<=v.inodeBytes && u32(node.raw+pos)==magic) {
            if (!(u32(tx.sb+92)&extAttr) || pos+8>v.inodeBytes) return corrupt;
            start=pos;
        }
        return ok;
    }
    struct Item { Key key; Value value; };
    template<class F> int walk(F visit) {
        U32 start;
        EXT_TRY(body(start));
        if (!start) return walkExternal(visit);
        U32 bytes=v.inodeBytes-start-4,limit=bytes;
        Byte *p=node.raw+start+4;
        U32 max=(bytes+v.bs)/16;
        Buffer<Item> list(v,max);
        if (!list) return oom;
        U32 count=0;
        auto add=[&](Key key,Value val) {
            if (count==max) return corrupt;
            U32 i=count;
            while (i && list[i-1].key.compare(key)>0) { list[i]=list[i-1]; --i; }
            if (i && !list[i-1].key.compare(key)) return corrupt;
            list[i]={key,val};
            ++count;
            return ok;
        };
        for (U32 at=0;;) {
            if (at+4>limit) return corrupt;
            Byte *e=p+at;
            if (!u32(e)) break;
            if (at+16>limit || !e[1] || u32(e+4)) return corrupt;
            U32 off=u16(e+2),len=u32(e+8);
            if (off%4 || off>bytes || len>bytes-off) return corrupt;
            if (len) {
                limit=least(limit,off);
                for (U32 i=0;i<count;++i) {
                    Value x=list[i].value;
                    if (x.size && x.p<p+off+len && p+off<x.p+x.size) return corrupt;
                }
            }
            at+=align4(16+e[0]);
            if (at+4>limit) return corrupt;
            Key k{e[1],{reinterpret_cast<const char *>(e+16),e[0]}};
            Value val{p+off,len};
            if (k.index==2 || k.index==3) {
                Acl acl;
                if (k.name.len || acl.decode(val)) return corrupt;
            }
            EXT_TRY(add(k,val));
        }
        EXT_TRY(walkExternal(add));
        for (U32 i=0;i<count;++i) EXT_TRY(visit(list[i].key,list[i].value));
        return ok;
    }

    template<class F> int walkExternal(F visit) {
        if (!node.ea()) return ok;
        if (!(u32(tx.sb+92)&extAttr) || node.sectors()<v.bs/512) return corrupt;
        EXT_TRY(Allocator(tx).check(node.ea()));
        EXT_TRY(tx.page(node.ea(),page));
        Byte *p=page->bytes();
        if (u32(p)!=magic || !u32(p+4) || u32(p+4)>1024 || u32(p+8)!=1) return corrupt;
        U32 minValue=v.bs, combined=0;
        bool shared=true;
        Key previous{};
        for (U32 at=32;at+4<=minValue;) {
            Byte *e=p+at;
            if (!u32(e)) {
                if (u32(p+12) && u32(p+12)!=(shared ? combined : 0)) return corrupt;
                return ok;
            }
            if (at+16>minValue || u32(e+4)) return corrupt;
            U32 off=u16(e+2),len=u32(e+8);
            if (off%4 || off>v.bs || len>v.bs-off) return corrupt;
            if (len) {
                minValue=least(minValue,off);
                for (U32 i=32;i<at;i+=align4(16+p[i])) {
                    U32 a=u16(p+i+2),n=u32(p+i+8);
                    if (n && a<off+len && off<a+n) return corrupt;
                }
            }
            at+=align4(16+e[0]);
            if (at+4>minValue) return corrupt;
            Key key{e[1],{reinterpret_cast<char *>(e+16),e[0]}};
            if (!key.index || (previous.index && previous.compare(key)>=0)) return corrupt;
            previous=key;
            Value value{p+off,len};
            U32 h=u32(e+12);
            if (h && hash(key,value)!=h && hash(key,value,true)!=h) return corrupt;
            if (!h) shared=false;
            combined=(combined<<16)^(combined>>16)^h;
            if (key.index==2 || key.index==3) {
                Acl acl;
                if (key.name.len || acl.decode(value)) return corrupt;
            }
            EXT_TRY(visit(key,value));
        }
        return corrupt;
    }
public:
    Attributes(Mutation &m,Inode &i):tx(m),node(i),v(m.v) {}
    int inspect(U32 &references) {
        EXT_TRY(walk([](Key,Value){return ok;}));
        references=page ? u32(page->bytes()+4) : 0;
        return ok;
    }
    int list(char *names,U32 capacity,U32 *required) {
        // Both inode-body and external records pass through the same bounds,
        // duplicate and namespace checks. Unknown indexes have no Linux name.
        U32 bytes=0;
        auto visit=[&](Key key,Value) {
            const char *prefix=key.prefix();
            if (!prefix || key.access(v)!=ok) return ok;
            if ((key.index!=2 && key.index!=3 && !key.name.len) ||
                memchr(key.name.p,0,key.name.len)) return corrupt;
            bytes+=strlen(prefix)+key.name.len+1;
            return ok;
        };
        EXT_TRY(walk(visit));
        *required=bytes;
        if (!capacity || !bytes) return ok;
        if (capacity<bytes) return full;
        U32 pos=0;
        EXT_TRY(walk([&](Key key,Value) {
            const char *prefix=key.prefix();
            if (!prefix || key.access(v)!=ok) return ok;
            U32 length=strlen(prefix);
            if (length+key.name.len+1>bytes-pos) return corrupt;
            memcpy(names+pos,prefix,length);
            pos+=length;
            if (key.name.len) memcpy(names+pos,key.name.p,key.name.len);
            pos+=key.name.len;
            names[pos++]=0;
            return ok;
        }));
        return pos==bytes ? ok : corrupt;
    }
    int find(Key k,Value &value) {
        int result=absent;
        EXT_TRY(walk([&](Key x,Value y) {
            if (!x.compare(k)) { value=y; result=ok; }
            return ok;
        }));
        return result;
    }
    int drop() {
        if (!node.ea()) return ok;
        U32 refs;
        EXT_TRY(inspect(refs));
        if (refs==1) {
            EXT_TRY(Allocator(tx).exact(node.ea(),false));
            page->kind=Kind::clean;
        } else {
            put32(page->bytes()+4,refs-1);
            page->kind=Kind::retire;
        }
        put32(node.raw+104,0);
        return node.account(v,false);
    }
    int set(Key key,Value value,U32 flags=0,bool remove=false) {
        EXT_TRY(tx.dynamicRevision());
        if (flags>2 || (value.size && !value.p) || (remove && flags==1)) return invalid;
        if (value.size>v.bs) return full;
        if (key.index==1 && node.type!=file && node.type!=directory) return denied;
        if ((key.index==2 || key.index==3) && node.type==link) return unsupported;
        if (key.index==3 && node.type!=directory) return denied;
        if (!remove && (key.index==2 || key.index==3)) {
            Acl acl;
            EXT_TRY(acl.decode(value));
            if (key.index==2) {
                put16(node.raw,(u16(node.raw)&~0777u)|acl.mode(value.p));
                // A three-class access ACL is represented entirely by i_mode.
                if (!acl.mask) { node.touch(v,false); remove=true; }
            }
        }
        U32 inlineStart;
        EXT_TRY(body(inlineStart));
        Buffer<> image(v,v.bs);
        if (!image) return oom;
        U32 at=32,tail=v.bs,combined=0;
        bool share=true,found=false,added=false;
        auto emit=[&](Key k,Value val) {
            U32 next=at+align4(16+k.name.len);
            if (next+4+align4(val.size)>tail) return full;
            tail-=align4(val.size);
            Byte *e=image.get()+at;
            e[0]=k.name.len; e[1]=k.index;
            put16(e+2,val.size ? tail : 0);
            put32(e+8,val.size);
            U32 h=hash(k,val);
            if (!h) share=false;
            combined=(combined<<16)^(combined>>16)^h;
            put32(e+12,h);
            if (k.name.len) memcpy(e+16,k.name.p,k.name.len);
            if (val.size) memcpy(image.get()+tail,val.p,val.size);
            at=next;
            return ok;
        };
        EXT_TRY(walk([&](Key k,Value val) {
            int order=k.compare(key);
            if (!remove && !added && order>=0) { EXT_TRY(emit(key,value)); added=true; }
            if (!order) { found=true; return ok; }
            return emit(k,val);
        }));
        if (found && flags==1) return exists;
        if (!found && flags==2) return absent;
        if (remove && !found) return ok;
        if (!remove && !added) EXT_TRY(emit(key,value));
        if (at>32) {
            put32(image.get(),magic); put32(image.get()+4,1);
            put32(image.get()+8,1); put32(image.get()+12,share ? combined : 0);
            EXT_TRY(save(image.get()));
        } else EXT_TRY(drop());
        if (inlineStart) memset(node.raw+inlineStart,0,v.inodeBytes-inlineStart);
        node.touch(v,false);
        return ok;
    }
    int changeMode(U32 mode) {
        Value value{};
        int rc=v.policy.flags&IFS_EXT2_NO_ACL ? absent : find(accessKey,value);
        if (rc!=absent) {
            if (rc) return rc;
            Buffer<> copy(v,value.size);
            if (!copy) return oom;
            memcpy(copy.get(),value.p,value.size);
            Acl acl;
            EXT_TRY(acl.decode(value));
            acl.chmod(copy.get(),mode,false);
            EXT_TRY(set(accessKey,{copy.get(),value.size}));
        }
        put16(node.raw,(u16(node.raw)&0170000)|(mode&07777));
        node.dirty();
        return ok;
    }
    int inherit(Inode &parent) {
        if (node.type==link) return ok;
        Value val{};
        int rc=v.policy.flags&IFS_EXT2_NO_ACL ? absent : Attributes(tx,parent).find(defaultKey,val);
        if (rc==absent) {
            put16(node.raw,u16(node.raw)&~v.policy.umask);
            return ok;
        }
        if (rc) return rc;
        Acl acl;
        EXT_TRY(acl.decode(val));
        Buffer<> copy(v,val.size);
        if (!copy) return oom;
        memcpy(copy.get(),val.p,val.size);
        acl.chmod(copy.get(),u16(node.raw),true);
        EXT_TRY(set(accessKey,{copy.get(),val.size}));
        if (node.type==directory) EXT_TRY(set(defaultKey,val));
        return ok;
    }
};
} // namespace ext2
