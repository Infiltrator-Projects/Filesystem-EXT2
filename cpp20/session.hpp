// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "maintenance.hpp"

namespace ext2 {
// Opaque tokens do not point into host allocations. The registry is locked
// only while changing slot state, never while invoking host services.
struct Slot {
    uintptr_t id;
    Volume *volume;
    bool active;
};
static Slot slots[32];
static bool gate,formatting;
static uintptr_t counter;
inline uintptr_t token() { return __atomic_add_fetch(&counter,1,__ATOMIC_RELAXED); }
struct Guard {
    Guard() { while (__atomic_test_and_set(&gate,__ATOMIC_ACQUIRE)) {} }
    ~Guard() { __atomic_clear(&gate,__ATOMIC_RELEASE); }
};
struct Lease {
    Slot *slot{};
    int enter(void *id) {
        if (!id) return invalid;
        Guard lock;
        for (auto &s:slots) if (s.id==reinterpret_cast<uintptr_t>(id)) {
            if (s.active) return busy;
            s.active=true;
            slot=&s;
            return ok;
        }
        return invalid;
    }
    void forget() {
        Guard lock;
        *slot={};
        slot=nullptr;
    }
    ~Lease() { if (slot) { Guard lock; slot->active=false; } }
};
template<class F> int session(void *id,F fn,bool closing=false) {
    Lease hold;
    EXT_TRY(hold.enter(id));
    Volume &v=*hold.slot->volume;
    if (v.poisoned && !closing) return io;
    return fn(v);
}
template<class F> int mutate(void *id,F fn) {
    return session(id,[&](Volume &v){
        EXT_TRY(preflight(v));
        Mutation tx(v);
        EXT_TRY(fn(tx));
        return tx.commit();
    });
}
template<class F> int lookup(void *id,const char *path,F fn,bool follow=false) {
    return session(id,[&](Volume &v){
        Mutation tx(v);
        Inode n;
        Name name;
        EXT_TRY(resolve(tx,path,n,follow,&name));
        return fn(tx,n,name);
    });
}
inline int probe(const Host *h,U32 *variant) {
    if (!variant) return invalid;
    *variant=0;
    if (!ifs_fs_host_v2_valid(h) || h->volume_bytes<2048) return invalid;
    Volume v(*h);
    EXT_TRY(v.mountPolicy());
    EXT_TRY(v.load());
    *variant=2;
    return ok;
}
inline int initialise(Volume &v,IfsFsVolumeInfoV2 *info) {
    EXT_TRY(v.mountPolicy());
    EXT_TRY(v.load());
    v.mountState=u16(v.super+58);
    if ((v.mountState&~3u) || u32(v.super+232)) return corrupt;
    if (!v.alternate && v.mountState!=1 && v.readonly()) return denied;
    // Never do fallible root lookups after publishing a writable mount.
    {
        Mutation tx(v);
        tx.rebuilding=v.alternate || v.mountState!=1;
        Inode root;
        EXT_TRY(root.load(tx,2));
        if (root.type!=directory) return corrupt;
    }
    if (!v.readonly()) {
        U32 seed=0;
        if (ifs_fs_host_random_bytes_v2(&v.host,&seed,sizeof(seed))!=ok)
            seed=v.now()^u32(v.super+104)^u16(v.super+52);
        v.nextGeneration=seed;
    }
    if (v.alternate || v.mountState!=1) {
        // Restoration and writable admission form one rollback unit.
        EXT_TRY(Audit(v,!v.readonly(),false,v.policy.flags&IFS_EXT2_RECONNECT).run());
        if (!v.readonly()) {
            v.alternate=0;
            v.recovered=true;
        }
    } else if (!v.readonly()) {
        // A damaged image still admits diagnosis and an explicit repair.
        // Do not change even the superblock until ownership is established.
        int rc=v.tiny() ? ok : Audit(v,false,false).run();
        if (rc && rc!=corrupt) return rc;
        if (!rc) {
            if (v.cancelled()) return busy;
            EXT_TRY(v.transition(true));
        }
    }
    return v.describe(info);
}
inline int mount(const Host *h,void **id,IfsFsVolumeInfoV2 *info) {
    if (!id) return invalid;
    *id=nullptr;
    if (!ifs_fs_host_v2_valid(h) || h->volume_bytes<2048 ||
        !info || info->structure_bytes<sizeof(*info)) return invalid;
    Device host(*h);
    void *mem=host.allocate(sizeof(Volume));
    if (!mem) return oom;
    Volume *v=new(mem) Volume(*h);
    Lease hold;
    {
        Guard lock;
        Slot *slot=nullptr;
        bool conflict=formatting;
        for (auto &s:slots) {
            if (!s.id) { slot=&s; continue; }
            if (s.volume->host.context==h->context &&
                (!v->readonly() || !s.volume->readonly())) conflict=true;
        }
        if (!conflict && slot) {
            *slot={token(),v,true};
            hold.slot=slot;
        }
    }
    int rc=hold.slot ? initialise(*v,info) : busy;
    if (rc) {
        if (hold.slot) hold.forget();
        v->~Volume();
        host.release(v);
        return rc;
    }
    *id=reinterpret_cast<void *>(hold.slot->id);
    return ok;
}
inline int unmount(void *id) {
    Lease hold;
    EXT_TRY(hold.enter(id));
    Volume *v=hold.slot->volume;
    if (v->handles || v->plan) return busy;
    if (!v->poisoned && v->mountedWrite) {
        EXT_TRY(v->flush());
        EXT_TRY(v->transition(false));
    }
    Device host(v->host);
    hold.forget();
    v->~Volume();
    host.release(v);
    return ok;
}
inline int mkfs(const Host *h,U32 variant,const char *label,U32 flags) {
    if (!ifs_fs_host_v2_valid(h)) return invalid;
    {
        Guard lock;
        if (formatting) return busy;
        for (auto &s:slots) if (s.id) return busy;
        formatting=true;
    }
    Volume v(*h);
    int rc=format(v,variant,label,flags);
    Guard lock;
    formatting=false;
    return rc;
}
// Linux relatime is the default. Pure access-time updates do not invalidate
// directory cursors or touch ctime. A read-only or clockless host never writes.
inline int accessed(Mutation &tx,Inode &n) {
    Volume &v=tx.v;
    U32 policy=v.policy.flags;
    if (!v.host.realtime_ns || v.readonly() || v.tiny() || v.plan ||
        policy&IFS_EXT2_NOATIME || n.flags()&(noAtime|immutable) ||
        (n.type==directory && (policy&IFS_EXT2_NODIRATIME))) return ok;
    int64_t at=int32_t(u32(n.raw+8)),now=v.now();
    if (now==at) return ok;
    if (!(policy&IFS_EXT2_STRICTATIME) && at>int32_t(u32(n.raw+12)) &&
        at>int32_t(u32(n.raw+16)) && now-at<86400) return ok;
    EXT_TRY(preflight(v));
    put32(n.raw+8,now);
    n.dirty();
    return tx.commit(true);
}
inline int enumerate(Mutation &tx,Inode &dir,U64 &cursor,U32 skip,IfsFsEntryV2 *out) {
    if (dir.type!=directory) return invalid;
    Directory list(tx,dir);
    U64 pos=cursor;
    for (;;) {
        Record r;
        EXT_TRY(list.next(pos,r));
        if (r.name.dot()) continue;
        if (skip) { --skip; continue; }
        Inode n;
        EXT_TRY(n.load(tx,r.ino));
        if (r.type && r.type!=types[n.type]) return corrupt;
        EXT_TRY(fill(out,n,r.name));
        EXT_TRY(accessed(tx,dir));
        cursor=pos;
        return ok;
    }
}
inline int stat(void *id,const char *path,IfsFsEntryV2 *out) {
    return lookup(id,path,[&](Mutation &,Inode &n,Name name){return fill(out,n,name);});
}
inline int list(void *id,const char *path,U32 index,IfsFsEntryV2 *out) {
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        U64 pos=0;
        return enumerate(tx,n,pos,index,out);
    },true);
}
inline int read(void *id,const char *path,U64 pos,void *buf,U32 bytes) {
    return lookup(id,path,[&](Mutation &tx,Inode &n,Name){
        if (n.type!=file) return invalid;
        EXT_TRY(BlockMapper(tx,n).read(pos,buf,bytes));
        return bytes ? accessed(tx,n) : ok;
    },true);
}
inline int write(void *id,const char *path,U64 pos,const void *buf,U32 bytes) {
    if (!buf && bytes) return invalid;
    return session(id,[&](Volume &v){
        if (v.readonly()) return denied;
        if (!v.tiny()) EXT_TRY(preflight(v));
        Mutation tx(v);
        Inode n;
        EXT_TRY(resolve(tx,path,n,true));
        if (n.type!=file) return invalid;
        if (v.tiny() && (pos>n.size() || bytes>n.size()-pos)) return unsupported;
        EXT_TRY(BlockMapper(tx,n).write(pos,buf,bytes));
        return bytes ? tx.commit() : ok;
    });
}
inline int create(void *id,const char *path,U32 type) {
    return mutate(id,[&](Mutation &tx){return addName(tx,path,type);});
}
inline int remove(void *id,const char *path) {
    return mutate(id,[&](Mutation &tx){return unlinkName(tx,path);});
}
inline int rename(void *id,const char *from,const char *to) {
    return mutate(id,[&](Mutation &tx){return renameName(tx,from,to);});
}
inline int truncate(void *id,const char *path,U64 bytes) {
    return mutate(id,[&](Mutation &tx){
        Inode n;
        EXT_TRY(resolve(tx,path,n,true));
        return n.type==file ? BlockMapper(tx,n).resize(bytes) : invalid;
    });
}
inline int openObject(void *id,const char *path,U32 flags,void **out,bool dir) {
    if (!out) return invalid;
    *out=nullptr;
    if (!ifs_fs_open_flags_valid(flags)) return invalid;
    return session(id,[&](Volume &v){
        if (flags&IFS_FS_OPEN_WRITE) EXT_TRY(preflight(v));
        Mutation tx(v);
        Inode n;
        bool created=false;
        MissingLeaf missing;
        int rc=resolve(tx,path,n,!(flags&IFS_FS_OPEN_EXCLUSIVE),nullptr,false,
                       flags&IFS_FS_OPEN_NOFOLLOW,&missing);
        if (rc==absent && missing.len && (flags&IFS_FS_OPEN_CREATE)) {
            Name name{missing.bytes,missing.len};
            EXT_TRY(addAt(tx,missing.parent,name,file));
            EXT_TRY(Directory(tx,missing.parent).lookup(name,n));
            created=true;
        } else if (rc) return rc;
        else if (flags&IFS_FS_OPEN_EXCLUSIVE) return exists;
        if (n.type!=(dir ? directory : file)) return invalid;
        if (flags&IFS_FS_OPEN_WRITE) EXT_TRY(n.mutableData());
        if (flags&IFS_FS_OPEN_TRUNCATE) EXT_TRY(BlockMapper(tx,n).resize(0));
        void *mem=v.allocate(sizeof(Handle));
        if (!mem) return oom;
        if (created || (flags&IFS_FS_OPEN_TRUNCATE)) {
            rc=tx.commit();
            if (rc) { v.release(mem); return rc; }
        }
        v.handles=new(mem) Handle{v.handles,token(),n.number,u32(n.raw+100),flags,v.epoch,0,dir,false};
        *out=reinterpret_cast<void *>(v.handles->id);
        return ok;
    });
}
inline int openFile(void *v,const char *p,U32 flags,void **f) {
    return openObject(v,p,flags,f,false);
}
inline int openDir(void *v,const char *p,void **f) {
    return openObject(v,p,IFS_FS_OPEN_READ,f,true);
}
inline int closeObject(void *id,void *key,bool dir) {
    return session(id,[&](Volume &v){
        for (Handle **p=&v.handles;*p;p=&(*p)->next) {
            Handle *h=*p;
            if (h->id!=reinterpret_cast<uintptr_t>(key) || h->isDir!=dir) continue;
            if (h->unlinked && !v.poisoned) {
                bool last=true;
                for (Handle *other=v.handles;other;other=other->next)
                    if (other!=h && other->number==h->number) last=false;
                if (last) {
                    Mutation tx(v);
                    Inode n;
                    EXT_TRY(n.load(tx,h->number));
                    if (n.links() || n.type!=file || !v.unlinked ||
                        u32(n.raw+100)!=h->generation) return corrupt;
                    EXT_TRY(reclaim(tx,n));
                    tx.closing=true;
                    EXT_TRY(tx.commit());
                }
            }
            if (h->flags&IFS_FS_OPEN_WRITE) v.discardWindow(h->number);
            *p=h->next;
            v.release(h);
            return ok;
        }
        return invalid;
    },true);
}
inline int closeFile(void *id,void *key) { return closeObject(id,key,false); }
inline int closeDir(void *id,void *key) { return closeObject(id,key,true); }
template<class F> int onHandle(void *id,void *key,U32 require,F fn,bool dir=false) {
    return session(id,[&](Volume &v){
        for (Handle *p=v.handles;p;p=p->next) {
            if (p->id!=reinterpret_cast<uintptr_t>(key) || p->isDir!=dir) continue;
            if (require && !(p->flags&require)) return denied;
            if (require==IFS_FS_OPEN_WRITE) EXT_TRY(preflight(v));
            if (dir && p->epoch!=v.epoch) return busy;
            Mutation tx(v);
            Inode n;
            EXT_TRY(n.load(tx,p->number));
            if (u32(n.raw+100)!=p->generation) return invalid;
            return fn(tx,n,*p);
        }
        return invalid;
    });
}
inline int readFile(void *id,void *key,U64 pos,void *buf,U32 cap,U32 *bytes) {
    if (!bytes) return invalid;
    *bytes=0;
    if (!buf && cap) return invalid;
    return onHandle(id,key,IFS_FS_OPEN_READ,[&](Mutation &tx,Inode &n,Handle &){
        if (pos>=n.size()) return ok;
        U32 count=least(cap,n.size()-pos);
        EXT_TRY(BlockMapper(tx,n).read(pos,buf,count));
        if (count) EXT_TRY(accessed(tx,n));
        *bytes=count;
        return ok;
    });
}
inline int writeFile(void *id,void *key,U64 pos,const void *buf,U32 len,U32 *bytes) {
    if (!bytes) return invalid;
    *bytes=0;
    if (!buf && len) return invalid;
    return onHandle(id,key,IFS_FS_OPEN_WRITE,[&](Mutation &tx,Inode &n,Handle &){
        EXT_TRY(BlockMapper(tx,n).write(pos,buf,len));
        if (len) EXT_TRY(tx.commit());
        *bytes=len;
        return ok;
    });
}
inline int resizeFile(void *id,void *key,U64 length) {
    return onHandle(id,key,IFS_FS_OPEN_WRITE,[&](Mutation &tx,Inode &n,Handle &){
        EXT_TRY(BlockMapper(tx,n).resize(length));
        return tx.commit();
    });
}
inline int syncFile(void *id,void *key,U32 flags) {
    if (flags&~IFS_FS_SYNC_ALL) return invalid;
    return onHandle(id,key,0,[](Mutation &tx,Inode &,Handle &){return tx.v.flush();});
}
inline int nextDir(void *id,void *key,IfsFsEntryV2 *out) {
    return onHandle(id,key,IFS_FS_OPEN_READ,[&](Mutation &tx,Inode &n,Handle &h){
        return enumerate(tx,n,h.cursor,0,out);
    },true);
}
} // namespace ext2

