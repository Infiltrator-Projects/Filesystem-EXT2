// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "session.hpp"
namespace ext2 {
inline bool isOwner(const Volume &v,const Inode &n) {
    return !v.policy.uid || v.policy.uid==v.readId(n.raw+2,n.raw+120);
}
constexpr U32 visibleFlags=0x0003dfff;
inline int changeFlags(Volume &v,Inode &n,U32 proposed) {
    if (!isOwner(v,n)) return denied;
    U32 value=maskFlags(n.type,proposed)&userFlags;
    if (v.policy.uid && ((value^n.flags())&protectedFlags)) return denied;
    put32(n.raw+32,(n.flags()&~userFlags)|value);
    n.touch(v,false);
    return ok;
}
inline int getFlags(void *id,const char *path,U32 *out) {
    if (!out) return invalid;
    *out=0;
    return lookup(id,path,[&](Mutation &,Inode &n,Name){
        *out=n.flags()&visibleFlags;
        return ok;
    });
}
inline int setFlags(void *id,const char *path,U32 value) {
    return mutate(id,[&](Mutation &tx){
        Inode n;
        EXT_TRY(resolve(tx,path,n));
        return changeFlags(tx.v,n,value);
    });
}
constexpr U32 fields=IFS_FS_METADATA_ALL&~IFS_FS_METADATA_CREATED;
constexpr int64_t second=1000000000;
inline int64_t timestamp(const Byte *p) { return second*int32_t(u32(p)); }
inline int getMetadata(void *id,const char *path,IfsFsMetadataV2 *out) {
    if (!out || out->structure_bytes<sizeof(*out)) return invalid;
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        Byte *p=n.raw;
        *out={sizeof(*out),fields,0,timestamp(p+16),timestamp(p+8),timestamp(p+12),
            u16(p),tx.v.readId(p+2,p+120),tx.v.readId(p+24,p+122),n.flags()};
        return ok;
    });
}
inline int setMetadata(void *id,const char *path,const IfsFsMetadataV2 *in) {
    if (!in || in->structure_bytes<sizeof(*in)) return invalid;
    if (!in->mask || (in->mask&~fields)) return unsupported;
    return mutate(id,[&](Mutation &tx){
        Inode n;
        EXT_TRY(resolve(tx,path,n));
        Byte *p=n.raw;
        U32 mask=in->mask;
        if ((n.flags()&protectedFlags) && mask!=IFS_FS_METADATA_ATTRIBUTES) return denied;
        if (mask&IFS_FS_METADATA_ATTRIBUTES) {
            // Structural flags (e.g. an HTree) belong to the filesystem.
            if (in->attributes & ~(userFlags|n.flags())) return unsupported;
            EXT_TRY(changeFlags(tx.v,n,in->attributes));
        }
        if (mask&IFS_FS_METADATA_MODE) EXT_TRY(Attributes(tx,n).changeMode(in->mode));
        if (mask&IFS_FS_METADATA_OWNER) tx.v.writeId(p+2,p+120,in->owner);
        if (mask&IFS_FS_METADATA_GROUP) tx.v.writeId(p+24,p+122,in->group);
        if (mask&(IFS_FS_METADATA_MODE|IFS_FS_METADATA_OWNER|IFS_FS_METADATA_GROUP))
            n.touch(tx.v,false);
        else n.dirty();
        auto time=[&](U32 offset,int64_t ns) {
            // Native EXT2 stores signed seconds. Round down before the epoch.
            int64_t seconds=ns/second-(ns%second<0);
            if (seconds<INT32_MIN || seconds>INT32_MAX) return invalid;
            put32(p+offset,U32(seconds));
            return ok;
        };
        if (mask&IFS_FS_METADATA_ACCESSED) EXT_TRY(time(8,in->accessed_ns));
        if (mask&IFS_FS_METADATA_CHANGED) EXT_TRY(time(12,in->changed_ns));
        if (mask&IFS_FS_METADATA_MODIFIED) EXT_TRY(time(16,in->modified_ns));
        return ok;
    });
}
inline int symlink(void *id,const char *path,const char *target) {
    return mutate(id,[&](Mutation &tx){return addName(tx,path,link,target);});
}
inline int readlink(void *id,const char *path,char *buf,U32 cap,U32 *count) {
    if (!count) return invalid;
    *count=0;
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        EXT_TRY(readLink(tx,n,buf,cap,count));
        return accessed(tx,n);
    });
}
inline int hardlink(void *id,const char *path,const char *to) {
    return mutate(id,[&](Mutation &tx){
        Inode n;
        EXT_TRY(resolve(tx,path,n));
        return addName(tx,to,n.type,nullptr,&n);
    });
}
inline int getAttr(void *id,const char *path,const char *key,void *buf,U32 cap,U32 *bytes) {
    if (!bytes) return invalid;
    *bytes=0;
    if (!key || (!buf && cap)) return invalid;
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        Value value{};
        IfsFsDeviceNumberV2 dev{};
        if (!strcmp(key,IFS_FS_DEVICE_PROPERTY)) {
            if (n.type!=character && n.type!=device) return unsupported;
            U32 old=u32(n.raw+40),number=u32(n.raw+44);
            if (old) dev={(old>>8)&255,old&255};
            else dev={(number>>8)&4095,(number&255)|((number>>12)&0xfff00)};
            value={reinterpret_cast<const Byte *>(&dev),sizeof(dev)};
        } else {
            Key k;
            EXT_TRY(k.parse(key));
            EXT_TRY(k.access(tx.v));
            EXT_TRY(Attributes(tx,n).find(k,value));
        }
        *bytes=value.size;
        if (cap<value.size) return full;
        if (value.size) memcpy(buf,value.p,value.size);
        return ok;
    });
}
inline int changeAttr(void *id,const char *path,const char *key,const void *buf,
                      U32 len,U32 flags,bool erase=false) {
    if (!key || (len && !buf) || flags>2) return invalid;
    return mutate(id,[&](Mutation &tx){
        Inode n;
        EXT_TRY(resolve(tx,path,n));
        if (n.flags()&protectedFlags) return denied;
        if (!strcmp(key,IFS_FS_DEVICE_PROPERTY)) {
            if (n.type!=character && n.type!=device) return unsupported;
            IfsFsDeviceNumberV2 dev;
            if (!buf || len!=sizeof(dev)) return invalid;
            if (flags==1) return exists;
            memcpy(&dev,buf,len);
            U32 major=dev.major_number,minor=dev.minor_number;
            if (major>4095 || minor>0xfffff) return invalid;
            U32 number=(major<<8)|(minor&255)|((minor&0xfff00)<<12);
            put32(n.raw+40,number<=65535 ? number : 0);
            put32(n.raw+44,number<=65535 ? 0 : number);
            n.touch(tx.v,false);
            return ok;
        }
        Key k;
        EXT_TRY(k.parse(key));
        EXT_TRY(k.access(tx.v));
        return Attributes(tx,n).set(k,{static_cast<const Byte *>(buf),len},flags,erase);
    });
}
inline int setAttr(void *id,const char *path,const char *key,const void *buf,U32 len,U32 flags) {
    return changeAttr(id,path,key,buf,len,flags,!buf && !len);
}
constexpr char accessAcl[]="system.posix_acl_access";
inline int getAcl(void *id,const char *path,void *buf,U32 cap,U32 *bytes) {
    return getAttr(id,path,accessAcl,buf,cap,bytes);
}
inline int setAcl(void *id,const char *path,const void *buf,U32 bytes) {
    if (buf && !bytes) return invalid;
    return changeAttr(id,path,accessAcl,buf,bytes,0,!buf);
}
inline int listAttr(void *id,const char *path,char *names,U32 capacity,U32 *required) {
    if (!required) return invalid;
    *required=0;
    if (!names && capacity) return invalid;
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        return Attributes(tx,n).list(names,capacity,required);
    });
}
inline int getGeneration(void *id,const char *path,U32 *out) {
    if (!out) return invalid;
    *out=0;
    return lookup(id,path,[&](Mutation &,Inode &n,Name){
        *out=u32(n.raw+100);
        return ok;
    });
}
inline int setGeneration(void *id,const char *path,U32 value) {
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        Volume &v=tx.v;
        if (!isOwner(v,n)) return denied;
        EXT_TRY(preflight(v));
        put32(n.raw+100,value);
        n.touch(v,false);
        // An administrative version change does not invalidate descriptors
        // already referring to this inode. Update pins only after durability.
        EXT_TRY(tx.commit(true));
        for (Handle *h=v.handles;h;h=h->next)
            if (h->number==n.number) h->generation=value;
        return ok;
    });
}
inline int getReservation(void *id,const char *path,U32 *out) {
    if (!out) return invalid;
    *out=0;
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        if (n.type!=file || (tx.v.policy.flags&IFS_EXT2_NO_RESERVATION)) return unsupported;
        auto *r=tx.v.window(n.number);
        if (!r) return unsupported;
        *out=r->goal;
        return ok;
    });
}
inline int setReservation(void *id,const char *path,U32 blocks) {
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        Volume &v=tx.v;
        if (n.type!=file || (v.policy.flags&IFS_EXT2_NO_RESERVATION)) return unsupported;
        if (!isOwner(v,n)) return denied;
        EXT_TRY(preflight(v));
        auto *r=v.window(n.number);
        if (!r) {
            void *mem=v.allocate(sizeof(Reservation));
            if (!mem) return oom;
            r=new(mem) Reservation{v.windows,n.number};
            v.windows=r;
        }
        // Linux 2.6.32 copies an int to an unsigned short before clamping.
        r->goal=least(uint16_t(blocks),IFS_EXT2_RESERVATION_MAX);
        r->discard();
        return ok;
    });
}
} // namespace ext2

