// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "format.hpp"
#include <filesystem>

// No in-place updates. All callers supply a fresh destination in their own lab.
inline int exchange(int argc,char **argv){
    NEED(argc>=5);
    string op=argv[3],in=argv[4];
    auto publish=[](Image &a,const string &path){
        NEED(!std::filesystem::exists(path));a.counts();a.save(path);
    };
    if(op=="reformat"){
        NEED(argc==7 && !std::filesystem::exists(in));
        Disk d(formerFat32(),std::stoul(argv[6]));
        d.host.maximum_transfer_bytes=65536;
        d.im.save(in);
        OK(mod->vol->format(&d.host,2,"TEST_EXT2",0));
        d.readonly();d.open();d.scrub();d.close();
        publish(d.im,argv[5]);return 0;
    }
    if(op=="early"){
        NEED(argc==6);Disk d{Image(in)};auto &a=d.im;a.counts();
        NEED(a.at(SB+52)==0 && a.at(SB+76)==0 && a.find("hello")==11);
        d.readonly();d.open();d.expect("/hello",0,"ext2!\n");d.close();
        d.writable();d.open();d.write("/hello",5,"?");d.create("/march");
        d.remount();d.expect("/hello",0,"ext2!?");d.scrub();d.close();
        NEED(!a.at(SB+76) && a.at(a.entry(2,"march")+6,2)==5);
        publish(a,argv[5]);
        // The older magic used 16-byte descriptors. Do not silently convert.
        a.h(SB+56,0xef51);a.h(a.gd()+16,0);auto old=a.b;
        d.readonly();NEED(d.attempt()!=0);d.writable();NEED(d.attempt()!=0);
        NEED(old==a.b && !d.badIO);return 0;
    }
    if(op=="hand"){
        NEED(argc==7);Image v=specimen(std::stoul(argv[5]),std::stoul(argv[6]));
        publish(v,in);return 0;
    }
    if(op=="create"){
        NEED(argc==9 || argc==10);
        U block=std::stoul(argv[6]);auto opt=profile(std::stoul(argv[5]),block,std::stoul(argv[7]),std::stoul(argv[8]));
        if(argc==10 && string(argv[9])=="bounded")opt.blocks_per_group=8192;
        else if(argc==10){
            opt.blocks_per_group=1024;opt.format.inodes_per_group=128;
            if(string(argv[9])=="reserve")opt.reserved_gdt_blocks=8;
            else {NEED(string(argv[9])=="meta");opt.meta_bg=1;}
        }
        Disk d(Image(opt.blocks_per_group==1024?24*MiB:32*MiB));d.options(opt);d.format();d.open();
        d.create("/seed");d.write("/seed",0,"native");d.create("/gap");
        d.write("/gap",12*block+17,"beyond");
        OK(mod->meta->hardlink(d.v,"/seed","/alias"));
        OK(mod->meta->symlink(d.v,"/relative","seed"));d.create("/pipe",6);
        d.scrub();d.close();publish(d.im,in);return 0;
    }
    NEED(op=="update" && argc==7);
    string mode=argv[6];Image media(in);media.counts();
    Disk d(std::move(media));auto &a=d.im;d.open();d.expect("/seed",0,"native");
    if(mode=="grow" || mode=="guest"){
        d.expect("/from-linux",0,"guest");d.expect("/from-link",0,"guest");
        NEED(a.find("from-linux")==a.find("from-hard"));
        if(!a.at(SB+76)){
            U ino=a.find("allocation");
            NEED(ino>a.at(SB+40) && (a.half(a.inode(ino))&0170000)==0040000);
        }
        if(a.entry(2,"linux-control")){
            d.expectAttr("/linux-control","user.first","a");
            d.expectAttr("/linux-control","user.second","b");
            NEED(listed(d,"/linux-control")==std::vector<string>({
                "system.posix_acl_access","user.first","user.second"}));
            U gen=0;auto op=nativeOperations();
            OK(op->get_generation(d.v,"/linux-control",&gen));
            NEED(gen==0x13579bdf && a.at(a.inode(a.find("linux-control"))+100)==gen);
            OK(op->set_generation(d.v,"/linux-control",0x2468ace0));
            U flags=0;OK(op->get_flags(d.v,"/linux-control",&flags));
            OK(op->set_flags(d.v,"/linux-control",flags|0xc0));
            Bytes access{1,0,0,0,1,0,6,0,2,0,4,0,42,0,0,0,4,0,4,0,16,0,4,0,32,0,0,0};
            Bytes got(64);U returned=0;
            OK(mod->meta->get_acl(d.v,"/linux-control",got.data(),got.size(),&returned));
            NEED(returned==access.size() && std::equal(access.begin(),access.end(),got.begin()));
        }
        if(mode=="grow"){
            NEED(a.groups()==24 && a.b.size()==36*MiB);
            OK(mod->vol->resize(d.v,36*MiB,0));
            d.remount();NEED(a.groups()==36);
        }
    }else if(mode=="index"){
        NEED(a.at(a.inode(2)+32)&0x1000);
        for(string k:{"0000","0649","1299"})NEED(a.find(k+string(119,'a')));
    }else if(mode=="inline"){
        d.expectAttr("/seed","user.inline","before");
        NEED(listed(d,"/seed")==std::vector<string>({"user.inline"}));
        d.attr("/seed","user.second","after");
        NEED(listed(d,"/seed")==std::vector<string>({"user.inline","user.second"}));
    }else NEED(mode=="plain");
    d.write("/seed",0,"driver");d.create("/receipt");d.write("/receipt",0,"return");
    if(mode=="index")NEED(!(a.at(a.inode(2)+32)&0x1000));
    d.remount();d.expect("/seed",0,"driver");d.expect("/receipt",0,"return");
    d.scrub();d.close();publish(a,argv[5]);return 0;
}
