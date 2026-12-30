// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "subject.hpp"
#include <set>
inline void directoryStream(){
    Disk d(Image(16*MiB));auto opts=profile(1,1024,128,1);
    d.options(opts);d.format();d.open();d.create("/many",2);
    std::set<string> names;
    for(U i=0;i<512;i++){
        string name=std::to_string(i)+string(120,'X');
        d.create(("/many/"+name).c_str());names.insert(name);
    }
    d.remount();U ino=d.im.find("many");
    NEED(d.im.nth(ino,12) && d.im.at(d.im.inode(ino)+88));
    void *stream=nullptr;OK(mod->fd->open_dir(d.v,"/many",&stream));
    for(;;){
        char buf[256]{};IfsFsEntryV2 e{};e.structure_bytes=sizeof e;
        e.name=buf;e.name_capacity=sizeof buf;
        int rc=mod->fd->next_dir(d.v,stream,&e);if(rc==IFS_FS_END)break;
        NEED(!rc && e.name_bytes && e.name_bytes<sizeof buf);
        string k(buf,e.name_bytes);
        if(k=="." || k=="..")continue;
        NEED(names.erase(k)==1 && e.type==1 && d.im.find(k,ino));
    }
    OK(mod->fd->close_dir(d.v,stream));NEED(names.empty());d.scrub();d.close();
}
inline void lifecycle(){
    bool matched=true;
    for(U rev:{0,1}){
        Disk d(specimen(rev));auto &a=d.im;
        a.h(SB+52,5);a.put(SB+44,1600000000);
        auto initial=a.b;d.readonly();d.open();d.close();NEED(initial==a.b);
        d.writable();d.open();
        U count=a.half(SB+52),stamp=a.at(SB+44),state=a.half(SB+58);
        d.create("/new");OK(mod->vol->sync(d.v));U after=a.half(SB+58);
        d.now+=20;d.close();
        std::cout<<"MOUNT rev="<<rev<<" mounts="<<count<<" mtime="<<stamp
            <<" states(open/write/close)="<<state<<"/"<<after<<"/"<<a.half(SB+58)<<"\n";
        matched &= count==6 && stamp==1700000000 && !state && !after &&
                   a.half(SB+58)==1 && a.half(SB+52)==6 && a.at(SB+44)==stamp;
    }
    NEED(matched);
}
inline void mountTransitions(){
    for(auto kind:{Disk::Write,Disk::Barrier}){
        Disk d(specimen(1));auto initial=d.im.b;
        d.inject=kind;d.failAt=1;
        NEED(d.attempt()==IFS_FS_IO_ERROR && !d.v && !d.live && d.im.b==initial);
        d.inject=Disk::None;d.open();auto active=d.im.b;
        d.inject=kind;d.failAt=d.hits[kind]+(kind==Disk::Barrier?2:1);
        NEED(mod->fs->unmount(d.v)==IFS_FS_IO_ERROR && d.im.b==active);
        d.inject=Disk::None;d.close();NEED(d.im.half(SB+58)==1);
    }
    for(U state:{0,1,2,3}){
        Disk d(specimen(1));auto &a=d.im;
        a.h(SB+52,65535);a.h(SB+54,state&1?0:65535);a.h(SB+58,state);
        a.put(SB+44,123);
        d.open();NEED(!a.half(SB+52) && a.half(SB+54)==(state&1?20:65535));
        NEED(a.at(SB+44)==(state&1?d.now:123) && a.half(SB+58)==(state&2));
        d.write("/hello",0,"Y");NEED(a.half(SB+58)==(state&2));
        d.now+=91;d.close();NEED(a.half(SB+58)==state && a.at(SB+48)==d.now);
    }
}
#include <ext2_native.h>
struct Unbound { string what; };
inline const IfsExt2NativeV2 *nativeOperations(){
    auto *p=ifs_ext2_native_v2(mod->api);
    if(!p)throw Unbound{"no EXT2 native metadata operations on this provider"};
    NEED(&p->common==mod->meta);
    return p;
}
inline std::vector<string> listed(Disk &d,const char *path){
    auto list=nativeOperations()->list_xattr;
    U n=~0u,m=~0u;
    OK(list(d.v,path,nullptr,0,&n));NEED(n<=1024*1024);
    std::vector<char> buf(n+1,'#');
    if(n>1){
        NEED(list(d.v,path,buf.data(),n-1,&m)==IFS_FS_NO_SPACE && m==n);
        NEED(std::count(buf.begin(),buf.end(),'#')==n+1);
    }
    OK(list(d.v,path,buf.data(),n,&m));NEED(m==n && buf[n]=='#');
    std::vector<string> out;
    for(U i=0;i<n;){
        auto p=std::find(buf.begin()+i,buf.begin()+n,0);
        NEED(p!=buf.begin()+i && p!=buf.begin()+n);
        out.emplace_back(buf.begin()+i,p);i=U(p-buf.begin())+1;
    }
    std::sort(out.begin(),out.end());return out;
}
inline void enumeration(){
    Disk d(specimen(1));d.open();auto op=nativeOperations();
    NEED(listed(d,"/hello").empty());
    d.attr("/hello","user.first","a");d.attr("/hello","user.second","b");
    d.remount();d.expectAttr("/hello","user.second","b");
    NEED(listed(d,"/hello")==std::vector<string>({"user.first","user.second"}));
    OK(mod->meta->hardlink(d.v,"/hello","/other"));
    OK(mod->meta->set_xattr(d.v,"/other","user.first",nullptr,0,2));
    d.attr("/other","trusted.hidden","x");d.attr("/other","security.label","z");
    d.attr("/hello","user.\x80","");
    d.create("/group",2);
    Bytes acl{1,0,0,0,1,0,7,0,2,0,4,0,42,0,0,0,4,0,5,0,16,0,5,0,32,0,0,0};
    OK(mod->meta->set_xattr(d.v,"/group","system.posix_acl_default",acl.data(),acl.size(),1));
    OK(mod->meta->set_acl(d.v,"/group",acl.data(),acl.size()));
    d.remount();U n=99;
    NEED(op->list_xattr(d.v,"/other",nullptr,1,&n)==IFS_FS_INVALID && n==0);
    NEED(op->list_xattr(d.v,"/other",nullptr,0,nullptr)==IFS_FS_INVALID);
    NEED(listed(d,"/hello")==std::vector<string>({"security.label","trusted.hidden","user.second","user.\x80"}));
    NEED(listed(d,"/group")==std::vector<string>({"system.posix_acl_access","system.posix_acl_default"}));
    d.scrub();d.close();
    IfsExt2MountOptions opts{};opts.uid=222;d.options(opts);d.readonly();d.open();
    NEED(listed(d,"/other")==std::vector<string>({"security.label","user.second","user.\x80"}));
    NEED(mod->meta->get_xattr(d.v,"/hello","trusted.hidden",nullptr,0,&n)==IFS_FS_ACCESS);
    opts.flags=IFS_EXT2_NO_USER_XATTR|IFS_EXT2_NO_ACL;d.remount();
    NEED(listed(d,"/other")==std::vector<string>({"security.label"}) && listed(d,"/group").empty());
    NEED(mod->meta->get_xattr(d.v,"/hello","user.second",nullptr,0,&n)==IFS_FS_UNSUPPORTED);
    NEED(mod->meta->get_acl(d.v,"/group",nullptr,0,&n)==IFS_FS_UNSUPPORTED);
    d.close();opts.uid=0;opts.flags=IFS_EXT2_DISK_DEFAULTS;d.open();
    NEED(listed(d,"/hello")==std::vector<string>({"security.label","trusted.hidden"}));
    NEED(listed(d,"/group").empty());d.close();
    d.im.put(SB+256,12);d.open();NEED(listed(d,"/hello").size()==4 && listed(d,"/group").size()==2);
    d.close();
}
inline void generation(){
    Disk d(specimen(1));L p=d.im.inode(11)+100;d.im.put(p,1234567);
    d.open();d.write("/hello",0,"Y");d.remount();NEED(d.im.at(p)==1234567);
    auto op=nativeOperations();U n=0;
    OK(op->get_generation(d.v,"/hello",&n));NEED(n==1234567);
    OK(mod->meta->hardlink(d.v,"/hello","/alias"));
    void *h=nullptr;OK(mod->fd->open(d.v,"/hello",IFS_FS_OPEN_READ,&h));
    U mtime=d.im.at(p-84);
    for(U target:{0u,~0u,0x13579bdfu}){
        d.now+=2;OK(op->set_generation(d.v,"/alias",target));
        OK(op->get_generation(d.v,"/hello",&n));
        NEED(n==target && d.im.at(p)==target && d.im.at(p-88)==d.now && d.im.at(p-84)==mtime);
        char c=0;OK(mod->fd->pread(d.v,h,0,&c,1,&n));NEED(n==1 && c=='Y');
    }
    auto before=d.im.b;d.inject=Disk::Barrier;d.failAt=d.hits[Disk::Barrier]+2;
    NEED(op->set_generation(d.v,"/hello",2)==IFS_FS_IO_ERROR && d.im.b==before);
    d.inject=Disk::None;char c=0;OK(mod->fd->pread(d.v,h,0,&c,1,&n));NEED(c=='Y');
    OK(mod->fd->close(d.v,h));d.remount();
    OK(op->get_generation(d.v,"/hello",&n));NEED(n==0x13579bdf && d.im.at(p)==n);
    d.create("/one");U number=d.im.find("one"),gen=0;
    OK(op->get_generation(d.v,"/one",&gen));NEED(gen);
    OK(mod->fs->remove(d.v,"/one"));d.create("/two");
    OK(op->get_generation(d.v,"/two",&n));NEED(number==d.im.find("two") && n!=gen);
    d.close();d.readonly();d.open();
    NEED(op->set_generation(d.v,"/alias",0)==IFS_FS_ACCESS);d.close();
    IfsExt2MountOptions opts{};opts.uid=222;d.options(opts);d.writable();d.open();
    NEED(op->set_generation(d.v,"/alias",0)==IFS_FS_ACCESS);
    d.create("/mine");OK(op->set_generation(d.v,"/mine",15));d.close();
}
inline void reservations(){
    Disk d(specimen(1));d.open();auto op=nativeOperations();U n=0;
    NEED(op->get_reservation(d.v,"/hello",&n)==IFS_FS_UNSUPPORTED);
    NEED(op->set_reservation(d.v,"/",3)==IFS_FS_UNSUPPORTED);
    d.write("/hello",1024,"R");
    OK(op->get_reservation(d.v,"/hello",&n));NEED(n==8);
    U writes=d.hits[Disk::Write];
    for(U target:{32,8192,0,65536,65537}){
        OK(op->set_reservation(d.v,"/hello",target));
        OK(op->get_reservation(d.v,"/hello",&n));
        NEED(n==std::min(target&65535u,1027u) && d.hits[Disk::Write]==writes);
    }
    d.create("/x");d.create("/y");OK(mod->meta->hardlink(d.v,"/x","/link"));
    OK(op->set_reservation(d.v,"/link",4));OK(op->set_reservation(d.v,"/y",8));
    U free=d.im.at(SB+12),x=d.im.find("x"),y=d.im.find("y");
    for(U i=0;i<4;i++){
        d.write("/x",1024*i,"x");d.write("/y",1024*i,"y");
        NEED(d.im.nth(x,i)==d.im.nth(x,0)+i && d.im.nth(y,i)==d.im.nth(y,0)+i);
    }
    NEED(d.im.nth(x,3)<d.im.nth(y,0) && d.im.at(SB+12)==free-8);
    d.inject=Disk::Barrier;d.failAt=d.hits[Disk::Barrier]+2;
    NEED(mod->fs->write(d.v,"/x",4096,"z",1)==IFS_FS_IO_ERROR);
    d.inject=Disk::None;
    OK(op->get_reservation(d.v,"/link",&n));NEED(n==4 && d.im.at(SB+12)==free-8);
    d.write("/x",4096,"z");OK(op->get_reservation(d.v,"/link",&n));NEED(n==8);
    OK(mod->fs->truncate(d.v,"/x",0));OK(mod->fs->remove(d.v,"/x"));
    OK(op->get_reservation(d.v,"/link",&n));NEED(n==8);
    OK(mod->fs->remove(d.v,"/link"));d.create("/reused");
    NEED(d.im.find("reused")==x && op->get_reservation(d.v,"/reused",&n)==IFS_FS_UNSUPPORTED);
    d.scrub();d.remount();NEED(op->get_reservation(d.v,"/y",&n)==IFS_FS_UNSUPPORTED);
    d.close();IfsExt2MountOptions opts{};opts.uid=222;d.options(opts);d.open();
    NEED(op->set_reservation(d.v,"/y",16)==IFS_FS_ACCESS);d.close();
    opts.uid=0;d.readonly();d.open();NEED(op->set_reservation(d.v,"/y",16)==IFS_FS_ACCESS);d.close();
    d.writable();opts.flags=IFS_EXT2_NO_RESERVATION;d.open();
    NEED(op->set_reservation(d.v,"/hello",1)==IFS_FS_UNSUPPORTED);
    d.write("/hello",2048,"Z");NEED(op->get_reservation(d.v,"/hello",&n)==IFS_FS_UNSUPPORTED);d.close();
}

inline void accounting(){
    auto op=nativeOperations();
    for(U rev:{0,1}){
        Disk d(specimen(rev));auto &a=d.im;
        a.put(SB+8,25);d.open();IfsExt2Statfs info{};
        NEED(op->statfs(d.v,nullptr)==IFS_FS_INVALID);
        OK(op->statfs(d.v,&info));
        NEED(info.type==0xef53 && info.block_bytes==1024 && info.name_max==255);
        NEED(info.blocks==8192-1-2-2-16 && info.free_blocks==8169 && info.available_blocks==8144);
        NEED(info.inodes==128 && info.free_inodes==117 && info.fsid[0]==(a.at(SB+104)^a.at(SB+112)));
        NEED(info.fsid[1]==(a.at(SB+108)^a.at(SB+116)));
        d.create("/data");d.write("/data",0,"x");OK(op->statfs(d.v,&info));
        NEED(info.free_blocks==8168 && info.available_blocks==8143 && info.free_inodes==116);
        d.close();IfsExt2LinuxMountOptions opts{};opts.base.flags=IFS_EXT2_MINIX_DF;
        a.put(SB+8,8170);d.options(opts);d.open();OK(op->statfs(d.v,&info));
        NEED(info.blocks==8192 && info.free_blocks==8168 && !info.available_blocks);
        d.close();opts.base.uid=123456;opts.base.gid=333;
        opts.base.flags=IFS_EXT2_RESUID;opts.reserved_uid=123456;
        d.open();d.write("/data",1024,"x");d.close();
        opts.base.flags=IFS_EXT2_RESGID;opts.reserved_gid=333;d.open();d.write("/data",2048,"y");d.close();
        opts.reserved_gid=0;opts.base.gid=0;d.open();
        NEED(mod->fs->write(d.v,"/data",3072,"z",1)==IFS_FS_NO_SPACE);
        d.close();NEED(!a.at(SB+80));
        d.options(opts.base);NEED(d.attempt()==IFS_FS_INVALID && !d.v && !d.live);
    }
}
inline void groupSelection(){
    // Four identical 1024-block groups. The root costs one block in group 0.
    for(U legacy:{0u,IFS_EXT2_OLDALLOC}){
        Disk d(Image(16*MiB));auto opt=profile(1,4096,128,0);
        opt.blocks_per_group=1024;opt.format.inodes_per_group=128;
        d.options(opt);d.format();auto &a=d.im;NEED(a.groups()==4);
        IfsExt2MountOptions opts{};opts.flags=legacy;d.options(opts);
        d.open();d.create("/tree",2);
        auto group=[](U n){return (n-1)/128;};
        U tree=a.find("tree"),g=group(tree);NEED(g>0);
        d.create("/tree/sub",2);U sub=a.find("sub",tree);
        if(legacy){
            NEED(g==1 && group(sub)==2);
        }else{
            NEED(group(sub)==g);
            // A two-directory debt reaches min(1024/256,128/64).
            d.create("/tree/spill",2);NEED(group(a.find("spill",tree))!=g);
            d.create("/tree/file");NEED(group(a.find("file",tree))==g);
            d.create("/tree/repaid",2);NEED(group(a.find("repaid",tree))==g);
            d.flags("/tree",0x20000);d.create("/tree/top",2);
            NEED(group(a.find("top",tree))!=g);
        }
        d.scrub();d.close();a.counts();
    }
    // Exhaust only the root inode map. The first quadratic probe from
    // group zero and parent inode two visits group three.
    Disk d(Image(16*MiB));auto opt=profile(1,4096,128,0);
    opt.blocks_per_group=1024;opt.format.inodes_per_group=32;
    d.options(opt);d.format();d.open();
    for(U i=0;i<22;++i)d.create(("/n"+std::to_string(i)).c_str());
    NEED(!d.im.half(d.im.gd()+14));d.create("/elsewhere");
    NEED((d.im.find("elsewhere")-1)/32==3);d.scrub();d.close();
}
inline void lastBlocks(){
    Image a=specimen(1);a.b.resize(32*KiB);a.put(SB+4,32);
    a.put(SB+12,9);a.h(a.gd()+12,9);
    for(U i=31;i<8192;i++)a.mark(3072,i,true);
    Disk d(std::move(a));d.open();auto op=nativeOperations();
    d.create("/x");d.create("/y");OK(op->set_reservation(d.v,"/x",9));
    d.write("/x",0,"x");NEED(d.im.at(SB+12)==8);
    d.write("/y",0,string(8192,'y'));NEED(!d.im.at(SB+12));
    NEED(mod->fs->write(d.v,"/x",1024,"x",1)==IFS_FS_NO_SPACE);
    OK(mod->fs->remove(d.v,"/y"));d.write("/x",1024,"y");
    d.remount();d.expect("/x",1024,"y");d.scrub();d.close();
}

inline void nativeFlags(){
    Disk d(specimen(1));auto op=nativeOperations();U flags=0;
    L p=d.im.inode(11);
    // A private high bit, a non-modifiable visible bit and NODUMP.
    d.im.put(p+32,0x80000440);d.open();d.now+=17;
    OK(op->get_flags(d.v,"/hello",&flags));NEED(flags==0x440);
    OK(op->set_flags(d.v,"/hello",0x30080));
    NEED(d.im.at(p+32)==0x80000480 && d.im.at(p+12)==d.now && d.im.at(p+16)==1600000000);
    d.create("/f",6);OK(op->set_flags(d.v,"/f",0x380c8));
    OK(op->get_flags(d.v,"/f",&flags));NEED(flags==0xc0);d.close();
    IfsExt2MountOptions opts{};opts.uid=42;d.options(opts);d.open();
    NEED(op->set_flags(d.v,"/hello",0)==IFS_FS_ACCESS);
    d.create("/mine");OK(op->set_flags(d.v,"/mine",0x40));
    NEED(op->set_flags(d.v,"/mine",0x10)==IFS_FS_ACCESS);
    auto m=d.metadata("/mine");m.mask=IFS_FS_METADATA_ATTRIBUTES;m.attributes=0x20;
    NEED(mod->meta->set(d.v,"/mine",&m)==IFS_FS_ACCESS);
    OK(op->get_flags(d.v,"/mine",&flags));NEED(flags==0x40);
    d.close();opts.uid=0;d.readonly();d.open();
    NEED(op->set_flags(d.v,"/mine",0)==IFS_FS_ACCESS);d.close();
}
