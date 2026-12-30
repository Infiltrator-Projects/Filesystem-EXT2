// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "subject.hpp"

inline void handmade() {
    for(U rev:{0,1})for(U log:{0,1,2}) {
        Image a=specimen(rev,log);a.counts();
        if(!log) {
            NEED(a.inode(2)==5248 && a.inode(11)==6400);
            NEED(a.at(3072,3)==0x3fffff && a.at(4095,1)==0x80);
            NEED(a.at(SB+12)==8169 && a.find("hello")==11 && a.nth(11,0)==22);
        }
        Disk d(a);d.readonly();d.open();d.expect("/hello",0,"ext2!\n");
        NEED(mod->fs->write(d.v,"/hello",0,"X",1)!=0);
        d.scrub();d.close(); NEED(a.b==d.im.b && !d.hits[Disk::Write]);
        d.writable();d.open();d.write("/hello",5,"?");d.create("/new");
        d.remount();d.expect("/hello",0,"ext2!?");d.scrub();d.close();
        NEED(d.im.b.at(a.pos(a.nth(11,0))+5)=='?' && d.im.at(SB+76)==rev);
        d.im.counts();
    }
}
inline IfsExt2LayoutOptions profile(U revision,U size,U inode,U sparse) {
    IfsExt2LayoutOptions l{};
    l.format={revision,size,inode,1024,sparse,revision,revision,revision};
    return l;
}
// A prior 64 MB FAT32 partition with two 1,024-sector FATs. The independent
// exchange checks that an unfiltered probe recognises this fixture as vfat.
inline Image formerFat32(){
    Image a(64*MiB);
    a.text(0,"\xeb\xfe\x90MSDOS5.0");
    a.h(11,512);a.b[13]=1;a.h(14,32);a.b[16]=2;a.b[21]=0xf8;
    a.h(24,63);a.h(26,255);a.put(32,a.b.size()/512);a.put(36,1024);
    a.put(44,2);a.h(48,1);a.h(50,6);a.b[64]=0x80;a.b[66]=0x29;
    a.put(67,0x51c21f77);a.text(71,"NO NAME    FAT32   ");a.h(510,0xaa55);
    a.text(512,"RRaA");a.text(996,"rrAa");a.put(1000,0xffffffff);
    a.put(1004,3);a.h(1022,0xaa55);
    std::copy_n(a.b.begin(),1024,a.b.begin()+6*512);
    for(U start:{32,1056}){
        a.put(start*512,0x0ffffff8);a.put(start*512+4,0xffffffff);
        a.put(start*512+8,0x0fffffff);
    }
    return a;
}
inline void reformatBoot(){
    for(U sec:{512,4096}){
        Disk d(formerFat32(),sec);
        d.host.maximum_transfer_bytes=65536;
        auto &a=d.im;
        Bytes original(a.b.begin(),a.b.begin()+1024);
        auto same=[&](const Bytes &bytes){return std::equal(bytes.begin(),bytes.end(),a.b.begin());};
        auto reset=[&](){std::copy(original.begin(),original.end(),a.b.begin());};
        auto format=[&](){return mod->vol->format(&d.host,2,"TEST_EXT2",0);};
        d.readonly();NEED(format()==IFS_FS_ACCESS);
        d.writable();NEED(mod->vol->format(&d.host,2,nullptr,1)==IFS_FS_UNSUPPORTED);
        NEED(mod->vol->format(&d.host,2,"too-long-for-ext2",0)==IFS_FS_INVALID);
        d.inject=Disk::Read;d.failAt=d.hits[Disk::Read]+1;
        NEED(format()==IFS_FS_IO_ERROR);d.inject=Disk::None;
        d.stopped=true;NEED(format()==IFS_FS_BUSY);d.stopped=false;
        NEED(!d.hits[Disk::Write] && same(original) && !d.live);
        const auto start=d.hits;
        OK(format());
        const auto complete=d.hits;
        Bytes expected=original;
        expected[13]=expected[510]=expected[511]=0;
        NEED(same(expected));a.counts();
        d.readonly();U variant=0;OK(mod->fs->probe(&d.host,&variant));NEED(variant==2);
        d.open();L errors=1;OK(mod->vol->check(d.v,0,&errors));NEED(!errors);
        d.scrub();d.close();NEED(same(expected));d.writable();
        // Preserve executable boot code and its 55 AA trailer. A tag or a
        // boot signature without valid FAT32 geometry must never cause edits.
        reset();a.b[1]=0x58;a.text(90,"\xcd\x18");a.text(446,"boot payload");
        expected.assign(a.b.begin(),a.b.begin()+1024);expected[13]=0;
        OK(format());NEED(same(expected));
        for(U off:{0,11,13,14,16,17,19,22,32,36,42,44,82,510}){
            reset();
            if(off==14) a.h(off,0);
            else if(off==32) a.put(off,0xffffffff);
            else if(off==36) a.put(off,1);
            else if(off==44) a.put(off,1);
            else a.b[off]^=1;
            expected.assign(a.b.begin(),a.b.begin()+1024);
            OK(format());NEED(same(expected));
        }
        // The last write and flush publish the primary. Fail the preceding
        // boot record write (partial transfer) and its durability barrier.
        for(auto kind:{Disk::Write,Disk::Barrier}){
            reset();d.inject=kind;
            NEED(complete[kind]-start[kind]>=2);
            d.failAt=d.hits[kind]+(complete[kind]-start[kind])-1;
            NEED(format()==IFS_FS_IO_ERROR);d.inject=Disk::None;
            NEED(!a.half(SB+56) && !d.badIO && !d.live);
            NEED(!a.b[13] && std::equal(original.begin()+512,original.end(),a.b.begin()+512));
        }
        // Simulate a host that loses the boot-record edit but returns success.
        reset();
        d.host.write_at=[](void *c,L p,const void *buf,U n){
            auto &disk=*static_cast<Disk*>(c);
            if(!disk.valid(p,n))return -1;
            if(p || static_cast<const unsigned char*>(buf)[13])
                std::memcpy(disk.im.b.data()+p,buf,n);
            return 0;
        };
        NEED(format()==IFS_FS_IO_ERROR && same(original));
        NEED(!a.half(SB+56) && !d.badIO && !d.live);
    }
}
inline void geometry() {
    {
        Disk d(Image(24*MiB));auto opt=profile(1,8192,128,1);
        opt.blocks_per_group=65536;d.options(opt);
        NEED(mod->vol->format(&d.host,2,nullptr,0)==IFS_FS_INVALID);
        NEED(!d.hits[Disk::Write] && !d.live);
    }
    for(U log=0;log<=6;log++)for(U kind=0;kind<3;kind++) {
        U block=1024u<<log, rev=kind!=0;
        auto opt=profile(rev,block,kind==2?256:128,kind==2);
        Disk d(Image(24*MiB),block>=4096?4096:512);
        d.options(opt);d.format();auto &a=d.im; a.counts();
        NEED(a.bs()==block && a.at(SB+76)==rev && a.width()==opt.format.inode_bytes);
        NEED(a.at(SB+32)==std::min(block*8,65528u));
        NEED(a.at(SB+28)==log && a.at(SB+36)==a.at(SB+32));
        NEED(a.at(SB+92)==(rev?8u:0u) && a.at(SB+96)==rev*2 && a.at(SB+100)==2*rev+(kind==2));
        NEED(a.half(a.inode(2)+26)==2 && a.find(".")==2 && a.find("..")==2);
        for(U i=0;i<10;i++)NEED(a.bit(a.pos(a.at(a.gd()+4)),i));
        d.open();d.create("/span");d.write("/span",12*block-2,"ABCDE");
        d.remount();d.expect("/span",12*block-2,"ABCDE");d.scrub();d.close();
        a.counts();U n=a.find("span"); NEED(a.nth(n,11)&&a.nth(n,12));
        NEED(a.at(a.inode(n)+28)==3*(block/512));
    }
}
inline void backups() {
    for(U kind:{0,1,2}) {
        Disk d(Image(36*MiB));auto &a=d.im;
        auto opt=profile(1,1024,128,1);
        opt.blocks_per_group=1024;opt.format.inodes_per_group=128;
        opt.reserved_gdt_blocks=kind==1?8:0;opt.meta_bg=kind==2;
        opt.reserved_blocks=50;opt.reserved_uid=123;opt.reserved_gid=321;
        d.options(opt);d.format();a.counts();
        NEED(a.groups()==36 && a.at(SB+8)==50 && a.half(SB+80)==123 && a.half(SB+82)==321);
        NEED(a.gd(32)==(kind==2?32769u:3u)*KiB);
        for(U g=1;g<36;g++) {
            L p=a.start(g)*KiB;
            bool expected=(g==1 || g==3 || g==5 || g==7 || g==9 || g==25 || g==27);
            NEED((a.half(p+56)==0xef53)==expected);
            if(expected) {
                NEED(a.half(p+90)==g && a.at(p+4)==36864);
                NEED(!std::memcmp(&a.b[SB+104],&a.b[p+104],16));
            }
        }
        if(kind==1) {
            L r=a.pos(a.at(a.inode(7)+92));
            NEED(r && a.half(SB+206)==8 && a.at(r+8)==4);
            NEED(a.at(a.pos(4))==1028 && a.at(a.pos(4)+4)==3076);
        }
        if(kind==2) for(U g:{1,31,33}) {
            L backup=(a.start(g)+a.backup(g))*KiB;
            NEED(!std::memcmp(&a.b[backup],&a.b[a.gd(g/32*32)],KiB));
        }
        d.open();d.create("/live");d.write("/live",16000,"kept");d.close();
        d.open();Bytes before=a.b;
        d.inject=Disk::Barrier;d.failAt=d.hits[Disk::Barrier]+2;
        NEED(mod->vol->resize(d.v,24*MiB,0)==IFS_FS_IO_ERROR);
        d.inject=Disk::None;NEED(a.b==before);
        for(U m:{24,36}) {
            OK(mod->vol->resize(d.v,m*MiB,0));d.remount();
            NEED(a.groups()==m && a.at(SB+4)==m*1024);
            d.expect("/live",16000,"kept");d.scrub();a.counts();
        }
        OK(mod->vol->set_label(d.v,"0123456789abcdef"));
        NEED(mod->vol->set_label(d.v,"0123456789abcdefg")!=0);
        d.close();
        for(U g=0;g<a.groups();g++) if(a.backup(g))
            NEED(!std::memcmp(&a.b[a.start(g)*KiB+120],"0123456789abcdef",16));
    }
}
inline void admission() {
    for(auto [off,val]:std::array<std::pair<U,U>,11>{{{56,0},{76,2},{96,0x40},{96,0x80},
            {100,0x200},{92,4},{24,32},{28,1},{4,8193},{32,8193},{88,96}}}) {
        Disk d(specimen(1));d.im.put(SB+off,val);auto before=d.im.b;
        NEED(d.attempt()!=0 && !d.v && !d.live && !d.badIO);
        NEED(!d.hits[Disk::Write] && before==d.im.b);
    }
    Disk d(specimen(1));d.im.put(SB+100,0x80000003);
    NEED(d.attempt()!=0 && !d.hits[Disk::Write]);
    d.readonly();d.open();d.expect("/hello",0,"ext2!\n");d.close();
    d.writable();d.host.capabilities&=~IFS_FS_HOST_EXCLUSIVE;
    NEED(d.attempt()!=0 && !d.hits[Disk::Write]);
}
inline void sparse() {
    for(U log:{0,1,2}) {
        Disk d(specimen(1,log));d.open();auto &a=d.im;
        L b=a.bs(),n=b/4,tri=12+n+n*n;
        std::array<L,7> addr{0,11,12,11+n,12+n,tri-1,tri};
        d.create("/s");U ino=a.find("s");
        for(U k=0;k<addr.size();k++) d.write("/s",addr[k]*b+7,string(1,'A'+k));
        d.remount();d.scrub();
        for(U k=0;k<addr.size();k++){
            L p=a.nth(ino,addr[k]);NEED(p && p<a.at(SB+4));
            NEED(a.at(p*b+7,1)=='A'+k);d.expect("/s",addr[k]*b+7,string(1,'A'+k));
        }
        NEED(!a.nth(ino,18));d.expect("/s",18*b,string(b,0));
        NEED(a.at(a.inode(ino)+28)==(7+1+3+3)*(b/512));
        NEED(a.at(a.inode(ino)+108)==((tri*b+8)>>32));
        OK(mod->fs->truncate(d.v,"/s",12*b+7));
        OK(mod->fs->truncate(d.v,"/s",13*b));d.remount();
        d.expect("/s",12*b+7,string(b-7,0));
        NEED(!a.nth(ino,tri) && a.at(a.inode(ino)+28)==4*b/512);
        // ext2_max_size in the reference kernel accounts for indirect pages.
        L cap=std::min<L>(tri+n*n*n,UINT32_MAX/(b/512)-(3+2*n+n*n))*b;
        d.write("/s",cap-1,"Z");
        NEED(mod->fs->write(d.v,"/s",cap,"!",1)!=0);
        NEED(mod->fs->truncate(d.v,"/s",cap+1)!=0);
        d.remount();d.expect("/s",cap-1,"Z");
        OK(mod->fs->truncate(d.v,"/s",0));d.scrub();d.close();a.counts();
        NEED(a.at(a.inode(ino)+28)==0);
    }
}
inline void promote() {
    Disk d(Image(24*MiB));d.format(0);d.open();d.create("/large");
    NEED(mod->fs->truncate(d.v,"/large",L(1)<<31)!=0);
    d.close();NEED(!d.im.at(SB+76));
    IfsExt2MountOptions o{};o.flags=IFS_EXT2_UPGRADE_REV0;d.options(o);d.open();
    auto before=d.im.b;d.inject=Disk::Barrier;d.failAt=d.hits[Disk::Barrier]+2;
    NEED(mod->fs->truncate(d.v,"/large",L(1)<<31)==IFS_FS_IO_ERROR);
    d.inject=Disk::None;NEED(d.im.b==before);
    d.write("/large",L(1)<<31,"Z");d.remount();d.expect("/large",L(1)<<31,"Z");
    d.scrub();d.close();
    for(U g=0;g<d.im.groups();g++) {
        L p=d.im.start(g)*KiB;
        NEED(d.im.at(p+76)==1 && (d.im.at(p+100)&2) && d.im.half(p+90)==g);
    }
}
