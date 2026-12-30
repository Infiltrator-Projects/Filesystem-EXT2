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
