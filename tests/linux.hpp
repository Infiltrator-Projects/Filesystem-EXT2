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
        d.create("/new");U after=a.half(SB+58);
        d.now+=20;d.close();
        std::cout<<"MOUNT rev="<<rev<<" mounts="<<count<<" mtime="<<stamp
            <<" states(open/write/close)="<<state<<"/"<<after<<"/"<<a.half(SB+58)<<"\n";
        matched &= count==6 && stamp==1700000000 && !state && !after &&
                   a.half(SB+58)==1 && a.half(SB+52)==6 && a.at(SB+44)==stamp;
    }
    NEED(matched);
}
// These are test-side actions, not proposed ABI members. Only map a real,
// documented operation here. The guest tests the actual Linux system calls.
struct Unbound { string what; };
struct NativeActions {
    std::vector<string> (*list)(Disk &,const char *)=nullptr;
    U (*generation)(Disk &,const char *,const U *)=nullptr;
    U (*reservation)(Disk &,const char *,const U *)=nullptr;
};
inline const NativeActions native{};
inline void enumeration(){
    Disk d(specimen(1));d.open();
    d.attr("/hello","user.first","a");d.attr("/hello","user.second","b");
    d.remount();d.expectAttr("/hello","user.second","b");
    if(!native.list)throw Unbound{"listxattr needs discovery of unknown keys, get_xattr requires their names"};
    auto keys=native.list(d,"/hello");std::sort(keys.begin(),keys.end());
    NEED(keys==std::vector<string>({"user.first","user.second"}));d.close();
}
inline void generation(){
    Disk d(specimen(1));L p=d.im.inode(11)+100;d.im.put(p,1234567);
    d.open();d.write("/hello",0,"Y");d.remount();NEED(d.im.at(p)==1234567);
    if(!native.generation)throw Unbound{"GETVERSION / SETVERSION need an inode generation operation"};
    NEED(native.generation(d,"/hello",nullptr)==1234567);
    U target=0x13579bdf;native.generation(d,"/hello",&target);
    d.remount();NEED(native.generation(d,"/hello",nullptr)==target && d.im.at(p)==target);d.close();
}
inline void reservations(){
    Disk d(specimen(1));d.open();d.write("/hello",1024,"R");
    if(!native.reservation)throw Unbound{"GETRSVSZ / SETRSVSZ need a per-file allocation window"};
    for(U target:{32,8192,0}){
        native.reservation(d,"/hello",&target);
        NEED(native.reservation(d,"/hello",nullptr)==std::min(target,1027u));
    }
    d.close();
}
