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
