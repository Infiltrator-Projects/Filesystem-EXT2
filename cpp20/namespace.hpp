// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "attributes.hpp"
namespace ext2 {
// Group choice follows fs/ext2/ialloc.c. The lease serialises bitmap claims.
// Use exact counters from the staged descriptor pages. A full group can
// still accommodate an inode whose data must go elsewhere.
inline int inodeGroup(Mutation &tx,const Inode &parent,bool isDir,U32 &group) {
    Volume &v=tx.v;
    const U32 home=(parent.number-1)/v.ipg, count=v.groups;
    group=home;
    if (!u32(tx.sb+16)) return full;
    if (count==1) return ok;
    Group g;
    auto available=[&]() { return u16(g.d+14) && u16(g.d+12); };
    if (!isDir) {
        EXT_TRY(g.load(tx,home));
        if (available()) return ok;
        group=(U64(home)+parent.number)%count;
        for (U64 step=1;step<count;step*=2) {
            group=(group+step)%count;
            EXT_TRY(g.load(tx,group));
            if (available()) return ok;
        }
        // reserve() performs the final circular search for any free inode.
        group=(home+1)%count;
        return ok;
    }
    const U32 avgInodes=u32(tx.sb+16)/count, avgBlocks=u32(tx.sb+12)/count;
    const bool legacy=v.policy.flags&IFS_EXT2_OLDALLOC;
    const bool top=parent.number==2 || (parent.flags()&topDir);
    if (!legacy && !v.debts) {
        v.debts=static_cast<Byte *>(v.allocate(count));
        if (!v.debts) return oom;
        memset(v.debts,0,count);
    }
    U32 start=home;
    if (!legacy && top) {
        U32 seed=0;
        if (ifs_fs_host_random_bytes_v2(&v.host,&seed,sizeof(seed))!=ok)
            seed=v.nextGeneration;
        start=seed%count;
    }
    U32 best=UINT32_MAX,mostBlocks=0,fewestDirs=v.ipg,dirs=0,alternate=UINT32_MAX;
    for (U32 i=0;i<count;++i) {
        U32 k=legacy ? i : U32((U64(start)+i)%count);
        EXT_TRY(g.load(tx,k));
        const U32 b=u16(g.d+12),n=u16(g.d+14),d=u16(g.d+16);
        dirs+=d;
        if (!n || n<avgInodes) continue;
        if (alternate==UINT32_MAX) alternate=k;
        if (legacy) {
            if (best==UINT32_MAX || b>mostBlocks) { best=k; mostBlocks=b; }
        } else if (top && b>=avgBlocks && d<fewestDirs) {
            best=k; fewestDirs=d;
        }
    }
    if (best!=UINT32_MAX) { group=best; return ok; }
    if (!legacy && !top) {
        // Orlov balances directory density against recent placement debt.
        if (!dirs) dirs=1;
        const U32 perDir=(v.blocks-u32(tx.sb+12))/dirs;
        const U32 maxDirs=dirs/count+v.ipg/16;
        U32 limit=least(255,least(v.ipg/64,v.bpg/(perDir<256 ? 256 : perDir)));
        if (!limit) limit=1;
        for (U32 i=0;i<count;++i) {
            U32 k=(U64(home)+i)%count;
            EXT_TRY(g.load(tx,k));
            if (!u16(g.d+14) || v.debts[k]>=limit || u16(g.d+16)>=maxDirs ||
                u16(g.d+14)+v.ipg/4<avgInodes || u16(g.d+12)+v.bpg/4<avgBlocks)
                continue;
            group=k;
            return ok;
        }
    }
    group=alternate==UINT32_MAX ? start : alternate;
    return ok;
}
inline int addAt(Mutation &tx,Inode &parent,Name name,U32 type,
                 const char *target=nullptr,Inode *alias=nullptr) {
    if (!type || type>socket || (type==link && !target && !alias)) return invalid;
    Volume &v=tx.v;
    Inode child;
    Directory dir(tx,parent);
    Record entry;
    int rc=dir.find(name,entry);
    if (rc!=absent) return rc ? rc : exists;
    if (alias) {
        if (alias->type==directory || (alias->flags()&protectedFlags)) return denied;
        EXT_TRY(alias->changeLinks(1));
        alias->touch(v,false);
        return dir.insert(name,*alias);
    }
    U32 ino,group;
    EXT_TRY(inodeGroup(tx,parent,type==directory,group));
    EXT_TRY(Allocator(tx).reserve(true,group,ino,type==directory));
    tx.debtGroup=(ino-1)/v.ipg;
    tx.directoryClaim=type==directory;
    EXT_TRY(child.load(tx,ino,true));
    Byte *p=child.raw;
    U32 generation=v.freshGeneration(u32(p+100));
    memset(p,0,v.inodeBytes);
    child.type=type;
    U32 mode=type==directory || type==link ? 0777 : type==file ? 0666 : 0600;
    v.writeId(p+2,p+120,v.policy.uid);
    v.writeId(p+24,p+122,v.policy.gid);
    if ((v.policy.flags & IFS_EXT2_GRPID) || (u16(parent.raw)&02000)) {
        v.writeId(p+24,p+122,v.readId(parent.raw+24,parent.raw+122));
        if (type==directory && !(v.policy.flags&IFS_EXT2_GRPID)) mode|=02000;
    }
    put16(p,modes[type]|mode);
    put32(p+32,maskFlags(type,parent.flags() & inheritedFlags));
    put32(p+8,v.now());
    put16(p+26,type==directory ? 2 : 1);
    put32(p+100,generation);
    BlockMapper map(tx,child);
    if (type==directory) {
        EXT_TRY(parent.changeLinks(1));
        Page *data;
        EXT_TRY(map.block(0,data,true));
        Record::write(v,data->bytes(),12,ino,directory,{".",1});
        Record::write(v,data->bytes()+12,v.bs-12,parent.number,directory,{"..",2});
        child.length(v.bs);
    } else if (type==link) {
        U32 n=strnlen(target,v.bs);
        if (!n || n>=v.bs) return invalid;
        if (n<60) { memcpy(p+40,target,n); child.length(n); }
        else EXT_TRY(map.write(0,target,n));
    }
    EXT_TRY(Attributes(tx,child).inherit(parent));
    child.touch(v,true);
    return dir.insert(name,child);
}

inline int addName(Mutation &tx,const char *path,U32 type,
                   const char *target=nullptr,Inode *alias=nullptr) {
    Inode parent;
    Name name;
    EXT_TRY(resolve(tx,path,parent,false,&name,true));
    if (trailingSlash(path) && type!=directory) return invalid;
    return addAt(tx,parent,name,type,target,alias);
}

inline int reclaim(Mutation &tx,Inode &victim) {
    if (victim.type<=link && !victim.fastLink(tx.v))
        EXT_TRY(BlockMapper(tx,victim).resize(0));
    EXT_TRY(Attributes(tx,victim).drop());
    if (victim.sectors()) return corrupt;
    U32 generation=u32(victim.raw+100);
    memset(victim.raw,0,tx.v.inodeBytes);
    put32(victim.raw+20,tx.v.now());
    put32(victim.raw+100,generation);
    victim.table->kind=Kind::retire;
    tx.retired=victim.number;
    return Allocator(tx).freeInode(victim.number,victim.type==directory);
}

// A last unlink and all its reclamation live in the SAME write set. No
// truncate, independent flush or intermediate clean superblock is allowed.
inline int detach(Mutation &tx,Inode &parent,Inode &victim) {
    if (victim.number<tx.v.firstInode || (victim.flags()&protectedFlags)) return denied;
    if (victim.type!=directory && victim.links()>1) {
        EXT_TRY(victim.changeLinks(-1));
        victim.touch(tx.v,false);
        return ok;
    }
    if (tx.v.open(victim.number)) {
        if (victim.type!=file) return busy;
        // Keep the unlinked inode live until the last open file closes.
        // Only the successful commit changes the in-memory handles.
        EXT_TRY(victim.changeLinks(-1));
        victim.touch(tx.v,false);
        tx.orphan=victim.number;
        return ok;
    }
    if (victim.type==directory) {
        EXT_TRY(Directory(tx,victim).empty(parent.number));
        EXT_TRY(parent.changeLinks(-1));
    }
    return reclaim(tx,victim);
}

inline int unlinkName(Mutation &tx,const char *path) {
    Inode parent,child;
    Name leaf;
    EXT_TRY(resolve(tx,path,parent,false,&leaf,true));
    Directory dir(tx,parent);
    EXT_TRY(dir.lookup(leaf,child));
    if (trailingSlash(path) && child.type!=directory) return invalid;
    EXT_TRY(dir.erase(leaf,child.number));
    return detach(tx,parent,child);
}

inline int renameName(Mutation &tx,const char *from,const char *to) {
    Name oldName,newName;
    Inode oldParent,newParent,src,victim;
    EXT_TRY(resolve(tx,from,oldParent,false,&oldName,true));
    EXT_TRY(resolve(tx,to,newParent,false,&newName,true));
    Directory source(tx,oldParent),dest(tx,newParent);
    EXT_TRY(source.lookup(oldName,src));
    if ((trailingSlash(from) || trailingSlash(to)) && src.type!=directory) return invalid;
    if (src.number<tx.v.firstInode || (src.flags()&protectedFlags)) return denied;
    bool moving=src.type==directory && oldParent.number!=newParent.number;
    if (moving) {
        Inode dir=newParent;
        for (U32 depth=0;dir.number!=2;++depth) {
            if (dir.number==src.number) return invalid;
            if (depth>=tx.v.inodes) return corrupt;
            Inode up;
            EXT_TRY(Directory(tx,dir).lookup({"..",2},up));
            dir=up;
        }
    }
    int rc=dest.lookup(newName,victim);
    if (rc==ok) {
        if (victim.number==src.number) return ok;
        if ((victim.type==directory)!=(src.type==directory)) return invalid;
        EXT_TRY(dest.replace(newName,victim.number,src));
        EXT_TRY(detach(tx,newParent,victim));
    } else if (rc==absent) {
        EXT_TRY(dest.insert(newName,src));
    } else return rc;
    EXT_TRY(source.erase(oldName,src.number));
    if (moving) {
        EXT_TRY(Directory(tx,src).replace({"..",2},oldParent.number,newParent));
        EXT_TRY(oldParent.changeLinks(-1));
        EXT_TRY(newParent.changeLinks(1));
    }
    src.touch(tx.v,false);
    return ok;
}
} // namespace ext2
