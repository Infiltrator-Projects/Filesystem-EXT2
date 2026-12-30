// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "subject.hpp"
#include "../module/filesystem_partition_v2.h"

inline void damage() {
    for(U defect=0;defect<6;defect++) {
        Disk d(specimen(1));auto &a=d.im;
        L r=a.entry(2,"hello"),p=a.inode(11),root=a.pos(a.nth(2,0));
        switch(defect) {
        case 0:a.mark(3072,21,false);break;
        case 1:a.mark(4096,10,false);break;
        case 2:a.h(p+26,5);a.put(p+28,0);break;
        case 3:a.put(SB+12,8168);a.h(a.gd()+12,8167);break;
        case 4:a.put(r+7,2,1);a.put(root+12,11);break;
        case 5:a.put(r,0);break;
        }
        d.open();L errors=0;OK(mod->vol->check(d.v,0,&errors));NEED(errors);
        auto before=a.b;
        NEED(mod->fs->create(d.v,"/should-refuse",1)!=0 && before==a.b);
        d.inject=Disk::Barrier;d.failAt=d.hits[Disk::Barrier]+2;
        NEED(mod->vol->repair(d.v,0,&errors)==IFS_FS_IO_ERROR);d.inject=Disk::None;NEED(before==a.b);
        OK(mod->vol->repair(d.v,0,&errors));NEED(errors);
        d.remount();d.expect(defect==5?"/lost+found/#11":"/hello",0,"ext2!\n");
        OK(mod->vol->repair(d.v,0,&errors));NEED(!errors);d.scrub();d.close();a.counts();
    }
}
inline void ambiguous() {
    for(U defect=0;defect<5;defect++){
        Disk d(specimen(1));auto &a=d.im;L p=a.inode(11);
        switch(defect) {
        case 0:a.put(p+40,21);break; // directory and regular file share a block
        case 1:a.put(p+40,3);break;  // metadata
        case 2:a.put(p+40,8192);break;
        case 3:a.h(a.entry(2,"hello")+4,0);break;
        case 4:a.put(a.gd()+4,3);break;
        }
        auto before=a.b;
        if(!d.attempt()){
            L n=0; NEED(mod->vol->repair(d.v,0,&n)!=0);
            NEED(mod->fs->write(d.v,"/hello",0,"!",1)!=0);
            d.close();
        }
        NEED(!d.badIO && before==a.b && d.hits[Disk::Write]==0);
    }
}
inline void alternate(){
    for(U revision:{0,1}) {
        Disk d(Image(36*MiB));auto &a=d.im;
        auto opt=profile(revision,1024,128,revision);d.options(opt);d.format();
        d.open();d.create("/proof");d.write("/proof",0,"recover");d.close();
        U orig=a.at(2048);a.h(SB+56,0);a.put(2048,0);auto before=a.b;
        NEED(d.attempt()!=0);
        IfsExt2MountOptions o{};o.superblock_1k=8193;d.options(o);
        NEED(d.attempt()!=0);d.readonly();d.open();d.expect("/proof",0,"recover");d.close();NEED(before==a.b);
        d.writable();o.flags=IFS_EXT2_RESTORE_PRIMARY;
        d.inject=Disk::Barrier;d.failAt=d.hits[Disk::Barrier]+2;
        NEED(d.attempt()==IFS_FS_IO_ERROR && before==a.b && !d.v);
        d.inject=Disk::None;d.open();d.scrub();d.close();
        NEED(a.at(2048)==orig && a.half(SB+56)==0xef53);
        d.clear();d.open();d.expect("/proof",0,"recover");d.close();a.counts();
    }
}
inline void capacity(){
    Disk d(specimen(1));d.open();
    for(int i=0;i<117;i++)d.create(("/x"+std::to_string(i)).c_str());
    NEED(d.im.at(SB+16)==0);auto before=d.im.b;
    NEED(mod->fs->create(d.v,"/exhausted",1)==IFS_FS_NO_SPACE && d.im.b==before);
    OK(mod->fs->remove(d.v,"/x7"));d.create("/reuse");d.scrub();d.close();
    Disk e(specimen(1));auto &a=e.im;a.put(SB+8,a.at(SB+12));a.h(SB+80,222);a.h(SB+82,333);
    IfsExt2MountOptions m{};m.uid=12;m.gid=34;e.options(m);e.open();
    NEED(mod->fs->write(e.v,"/hello",1024,"a",1)==IFS_FS_NO_SPACE);e.close();
    m.uid=222;e.open();e.write("/hello",1024,"b");e.close();
    m.uid=12;m.gid=333;e.open();e.write("/hello",2048,"c");e.scrub();e.close();
}
inline void placement(){
    // Explicitly disable locality windows so interleaving produces fragmentation.
    IfsExt2MountOptions opts{};opts.flags=IFS_EXT2_NO_RESERVATION;
    Disk d(specimen(1));d.options(opts);d.open();d.create("/pieces");d.create("/filler");
    for(U i=0;i<280;i++) {
        d.write("/pieces",2048*i,string(1024,char(1+i%94)));
        d.write("/filler",1024*i,"hold");
    }
    auto &a=d.im;
    L free=a.at(SB+12);U ino=a.find("pieces");
    NEED(a.nth(ino,0)+1!=a.nth(ino,2) && !a.nth(ino,1));
    IfsFsExtentV2 tab[4]{};U len=0;
    OK(mod->moves->map(d.v,"/pieces",0,tab,4,&len));
    NEED(len==4 && tab[1].flags==IFS_FS_EXTENT_HOLE && tab[1].physical_offset==0);
    for(U attempt:{0,1}){
        void *plan=nullptr;L moved=0;
        OK(mod->moves->plan(d.v,"/",10,&plan));NEED(plan);
        NEED(mod->fs->remove(d.v,"/filler")==IFS_FS_BUSY);
        if(!attempt) {
            d.inject=Disk::Barrier;d.failAt=d.hits[Disk::Barrier]+2;
            NEED(mod->moves->execute(d.v,plan,&moved)==IFS_FS_IO_ERROR && moved==0);
            d.inject=Disk::None;
        }else{
            OK(mod->moves->execute(d.v,plan,&moved));NEED(moved>=280*1024);
            OK(mod->moves->verify(d.v,plan));
        }
        mod->moves->release_plan(d.v,plan);d.remount();d.scrub();
        NEED(a.at(SB+12)==free);
        for(U i=0;i<280;i++){
            d.expect("/pieces",2048*i,string(1024,char(1+i%94)));
            if(i<279)NEED(!a.nth(ino,2*i+1));
        }
    }
    NEED(a.nth(ino,0)+1==a.nth(ino,2));
    L start=0,empty=0;
    while(start<a.b.size()) {
        IfsFsAllocationRangeV2 ranges[5]{};U n=0;
        OK(mod->alloc->map(d.v,start,ranges,5,&n));NEED(n && n<=5);
        for(U i=0;i<n;i++){
            auto r=ranges[i];NEED(r.physical_offset==start && r.length && r.state && r.length%1024==0);
            if(r.state==IFS_FS_SPACE_FREE) empty+=r.length;
            start+=r.length;
        }
    }
    NEED(start==a.b.size() && empty==free*1024);
    OK(mod->vol->trim(d.v,0,start));L total=0;
    for(auto [p,n]:d.discarded){
        NEED(p>=1024 && p%1024==0 && n%1024==0);
        for(L k=p;k<p+n;k+=1024)NEED(!a.bit(3072,k/1024-1));
        total+=n;
    }
    NEED(total==empty);d.close();
}

inline void transactional() {
    // No magic count of callbacks. Discover every position for each operation.
    // An error writes half of the target sector before returning failure.
    for(U sec:{512,4096}) {
        U failures=0,barriers=0;
        for(U op=0;op<3;op++) {
            Disk seed(specimen(1,2),sec);seed.open();seed.create("/target");
            if(op!=2)seed.write("/target",0,string(4096,'T'));
            seed.close();
            Image original=std::move(seed.im);
            // The writable mount itself updates the superblock. Compare failed
            // operations against a separately mounted copy of the same disk.
            Disk expected(original,sec);expected.open();expected.scrub();
            auto trial=[&](Disk::Event ev,U which,U snap){
                Disk d(original,sec);d.open();d.scrub();
                void *fp=nullptr;U reported=0;
                if(op==2)OK(mod->fd->open(d.v,"/target",IFS_FS_OPEN_WRITE,&fp));
                d.hits={};d.inject=ev;d.failAt=which;d.snapshotAt=snap;
                auto payload=string(128*KiB,'A');
                int rc=op==0?mod->fs->rename(d.v,"/hello","/target"):
                       op==1?mod->fs->remove(d.v,"/target"):
                       mod->fd->pwrite(d.v,fp,0,payload.data(),payload.size(),&reported);
                auto hits=d.hits;d.inject=Disk::None;d.snapshotAt=0;
                if(fp)OK(mod->fd->close(d.v,fp));
                if(which) {
                    NEED(hits[ev]>=which && rc!=0 && reported==0 && expected.im.b==d.im.b);failures++;
                } else {
                    NEED(rc==0);if(op==2)NEED(reported==payload.size());
                    if(snap){
                        NEED(!d.snapshot.empty());Image at(0);at.b=std::move(d.snapshot);
                        NEED(!(at.half(SB+58)&1));
                        if(snap==hits[Disk::Barrier])NEED(at.b==d.im.b && at.half(SB+58)==0);
                        else NEED(at.half(SB+58)==2);
                        Disk crash(std::move(at),sec);crash.readonly();
                        NEED(crash.attempt()!=0 && !crash.hits[Disk::Write]);
                        barriers++;
                    }
                }
                d.close();return hits;
            };
            auto limits=trial(Disk::None,0,0);
            for(auto ev:{Disk::Read,Disk::Write,Disk::Memory,Disk::Barrier})
                for(U i=1;i<=limits[ev];i++)trial(ev,i,0);
            for(U i=1;i<=limits[Disk::Barrier];i++)trial(Disk::None,0,i);
            expected.close();
        }
        std::cout<<"INJECT sector="<<sec<<" errors="<<failures<<" durable-stops="<<barriers<<"\n";
    }
}
inline void interrupted() {
    Disk d(specimen(1));d.open();auto before=d.im.b;d.stopped=true;
    NEED(mod->fs->create(d.v,"/stop",1)!=0 && d.im.b==before);d.stopped=false;
    d.inject=Disk::Barrier;d.permanent=true;d.failAt=d.hits[Disk::Barrier]+2;
    NEED(mod->fs->create(d.v,"/stop",1)==IFS_FS_IO_ERROR);
    NEED(mod->fs->write(d.v,"/hello",0,"X",1)==IFS_FS_IO_ERROR);
    NEED(d.im.half(SB+58)!=1);d.inject=Disk::None;d.close();
    d.readonly();NEED(d.attempt()!=0);d.writable();d.open();d.scrub();d.close();
}
inline void partitions() {
    auto api=ifs_fs_partition_v2(mod->api);NEED(api);
    for(U sec:{512,4096}){
        Disk d(Image(132*MiB),sec);d.host.maximum_transfer_bytes=1024*1024;
        IfsPartitionV2 slot{0,32*MiB,"PART"};
        OK(api->plan_partition(mod->api,d.im.b.size(),sec,0,&slot));
        Bytes space(ifs_partition_workspace_v2(sec));
        IfsPartitionHostV2 host{sizeof(host),IFS_PARTITION_V2_EXCLUSIVE,d.im.b.size(),sec,sec,
            &d,d.host.read_at,d.host.write_at,d.host.flush,d.host.random_bytes,space.data(),U(space.size()),0};
        OK(api->create_partitions(&host,&slot,1));
        for(L off:{L(sec),d.im.b.size()-sec})NEED(!std::memcmp(&d.im.b[off],"EFI PART",8));
        NEED(d.im.half(510)==0xaa55 && slot.offset>=MiB);
        for(U tail=0;tail<72;tail++){
            IfsPartitionV2 request{0,(32768+tail)*4096ull,"DATA"};
            OK(api->plan_partition(mod->api,256*MiB,sec,0,&request));
            d.host.volume_bytes=request.bytes;d.format();
            NEED(d.im.at(SB+4)*4096ull==request.bytes);
        }
    }
}
