// SPDX-License-Identifier: GPL-3.0-or-later
// The only bridge into EXT2.so. Native expectations live outside this file.
#pragma once
#include "image.hpp"
#include <ext2_format.h>
#include <infiltratr/filesystem_module_v2.h>
#include <dlfcn.h>
#include <cstdlib>
#include <utility>

struct Module {
    void *lib;
    const IfsFsModuleApiV2 *api;
    const IfsFsCoreOpsV2 *fs;
    const IfsFsMetadataOpsV2 *meta;
    const IfsFsHandlesV2 *fd;
    const IfsFsVolumeOpsV2 *vol;
    const IfsFsDefragOpsV2 *moves;
    const IfsFsAllocationOpsV2 *alloc;
    explicit Module(const char *path) {
        lib=dlopen(path,RTLD_NOW|RTLD_LOCAL);
        if(!lib) fail(dlerror());
        auto get=reinterpret_cast<IfsFsModuleApiEntryV2>(dlsym(lib,IFS_FS_COMMON_EXPORT_V2));
        NEED(get);api=get();NEED(api && !std::strcmp(api->format_id,"ext2"));
        fs=group<IfsFsCoreOpsV2>(IFS_FS_GROUP_CORE);
        meta=group<IfsFsMetadataOpsV2>(IFS_FS_GROUP_METADATA);
        fd=group<IfsFsHandlesV2>(IFS_FS_GROUP_HANDLES);
        vol=group<IfsFsVolumeOpsV2>(IFS_FS_GROUP_VOLUME);
        moves=group<IfsFsDefragOpsV2>(IFS_FS_GROUP_DEFRAG);
        alloc=group<IfsFsAllocationOpsV2>(IFS_FS_GROUP_ALLOCATION);
    }
    template<class T> const T *group(U id) {
        auto p=ifs_fs_group_v2(api,id);
        NEED(p && ifs_fs_group_v2_callbacks_valid(p));
        return reinterpret_cast<const T*>(p);
    }
    ~Module(){dlclose(lib);}
};
inline Module *mod;
struct Disk {
    Image im;
    void *v=nullptr;
    IfsFsHostRuntimeV2 host{};
    IfsFsVolumeInfoV2 info{};
    L now=1700000000;
    enum Event {Read,Write,Barrier,Memory,None};
    std::array<U,4> hits{};
    Event inject=None;
    U failAt=0,snapshotAt=0,live=0;
    bool badIO=false,stopped=false,permanent=false;
    Bytes snapshot;
    std::vector<std::pair<L,L>> discarded;
    bool event(Event kind) {
        U n=++hits[kind];
        return kind==inject && (n==failAt || (permanent&&n>=failAt));
    }
    bool valid(L p,U n){
        if(!n || n>host.maximum_transfer_bytes || p%host.logical_sector_bytes ||
           n%host.logical_sector_bytes || p>im.b.size() || n>im.b.size()-p ||
           p>host.volume_bytes || n>host.volume_bytes-p) badIO=true;
        return !badIO;
    }
    explicit Disk(Image bytes,U sector=512):im(std::move(bytes)){
        host.abi_version=IFS_FS_HOST_ABI_V2;host.structure_bytes=sizeof(host);
        host.volume_bytes=im.b.size();host.context=this;
        host.logical_sector_bytes=host.physical_sector_bytes=host.maximum_transfer_bytes=sector;
        host.read_at=[](void *c,L p,void *buf,U n) {
            auto &d=*static_cast<Disk*>(c);
            if(!d.valid(p,n)||d.event(Read)) return -1;
            std::memcpy(buf,d.im.b.data()+p,n);
            return 0;
        };
        host.allocate=[](void *c,size_t n)->void*{
            auto &d=*static_cast<Disk*>(c);
            if(d.event(Memory))return nullptr;
            void *p=std::malloc(n);
            if(p)d.live++;
            return p;
        };
        host.release=[](void *c,void *p){
            if(p)--static_cast<Disk*>(c)->live;
            std::free(p);
        };
        host.realtime_ns=host.monotonic_ns=[](void *c)->L{
            return static_cast<Disk*>(c)->now*1000000000;
        };
        host.cancelled=[](void *c)->int{return static_cast<Disk*>(c)->stopped;};
        host.random_bytes=[](void*,void *p,U n){ // reproducible test entropy
            for(U k=0;k<n;k++) static_cast<unsigned char*>(p)[k]=(19+137*k)&255;
            return 0;
        };
        writable();
    }
    Disk(const Disk&)=delete;
    void writable() {
        host.capabilities=IFS_FS_HOST_EXCLUSIVE|IFS_FS_HOST_DURABLE|IFS_FS_HOST_CLOCK|
                          IFS_FS_HOST_CANCEL|IFS_FS_HOST_DISCARD;
        host.write_at=[](void *c,L p,const void *buf,U n) {
            auto &d=*static_cast<Disk*>(c);
            if(!d.valid(p,n)) return -1;
            bool err=d.event(Write);
            std::memcpy(d.im.b.data()+p,buf,err?n/2:n);
            return err?-1:0;
        };
        host.flush=[](void *c){
            auto &d=*static_cast<Disk*>(c);
            if(d.event(Barrier)) return -1;
            if(d.hits[Barrier]==d.snapshotAt) d.snapshot=d.im.b;
            return 0;
        };
        host.discard=[](void *c,L p,L n){
            auto &d=*static_cast<Disk*>(c);
            if(p>d.im.b.size() || n>d.im.b.size()-p) return -1;
            d.discarded.emplace_back(p,n);return 0;
        };
    }
    void readonly(){
        host.capabilities=IFS_FS_HOST_READ_ONLY|IFS_FS_HOST_CLOCK|IFS_FS_HOST_CANCEL;
        host.write_at=nullptr;host.flush=nullptr;host.discard=nullptr;
    }
    template<class T> void options(const T &o){
        host.options_format_id="ext2";host.options_data=&o;host.options_bytes=sizeof(o);
    }
    void clear(){host.options_format_id=nullptr;host.options_data=nullptr;host.options_bytes=0;}
    int attempt(){
        NEED(!v);info={};info.structure_bytes=sizeof(info);
        return mod->fs->mount(&host,&v,&info);
    }
    void open(){OK(attempt());NEED(v && info.block_bytes==im.bs());}
    void close(){
        NEED(v);OK(mod->fs->unmount(v));v=nullptr;NEED(!badIO && !live);
    }
    void remount(){close();now+=61;open();}
    void format(U variant=2){OK(mod->vol->format(&host,variant,nullptr,0));clear();}
    void scrub() {
        L issues=~L(0);
        OK(mod->vol->scrub(v,0,&issues)); NEED(!issues && !badIO);
    }
    void create(const char *p,U kind=IFS_FS_ENTRY_FILE){OK(mod->fs->create(v,p,kind));}
    void write(const char *p,L off,const string &s) {
        OK(mod->fs->write(v,p,off,s.data(),s.size()));
    }
    void expect(const char *p,L off,const string &s) {
        string actual(s.size(),'?');
        OK(mod->fs->read(v,p,off,actual.data(),actual.size()));NEED(actual==s);
    }
    IfsFsMetadataV2 metadata(const char *p) {
        IfsFsMetadataV2 out{};out.structure_bytes=sizeof out;
        OK(mod->meta->get(v,p,&out));return out;
    }
    void flags(const char *p,U f){
        auto m=metadata(p);m.mask=IFS_FS_METADATA_ATTRIBUTES;m.attributes=f;
        OK(mod->meta->set(v,p,&m));
    }
    void attr(const char *p,const char *k,const string &value,U flag=0) {
        OK(mod->meta->set_xattr(v,p,k,value.data(),value.size(),flag));
    }
    void expectAttr(const char *p,const char *k,const string &expected) {
        string value(expected.size(),'?');U n=0;
        OK(mod->meta->get_xattr(v,p,k,value.data(),value.size(),&n));
        NEED(n==value.size() && value==expected);
    }
    ~Disk(){if(v){inject=None;stopped=false;(void)mod->fs->unmount(v);}}
};
