// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "subject.hpp"
inline void names() {
    for(U rev:{0,1}) {
        Disk d(specimen(rev));auto &a=d.im;d.open();
        d.create("/A",2);d.create("/a",2);d.create("/A/sub",2);d.create("/A/sub/data");
        d.write("/A/sub/data",0,"original");
        OK(mod->meta->hardlink(d.v,"/A/sub/data","/other"));
        U ino=a.find("other"); NEED(a.half(a.inode(ino)+26)==2);
        NEED(mod->fs->rename(d.v,"/A","/A/sub/loop")!=0);
        NEED(mod->fs->remove(d.v,"/A")!=0);
        OK(mod->fs->rename(d.v,"/A/sub","/a/sub"));
        NEED(a.find("..",a.find("sub",a.find("a")))==a.find("a"));
        NEED(a.half(a.inode(a.find("a"))+26)==3 && a.half(a.inode(a.find("A"))+26)==2);
        d.expect("/a//sub/./../sub/data",0,"original");
        auto item=a.entry(a.find("sub",a.find("a")),"data");
        NEED(a.at(item+7,1)==rev);
        string limit="/"+string(255,'q');d.create(limit.c_str());
        NEED(mod->fs->create(d.v,(limit+"q").c_str(),1)!=0);
        OK(mod->fs->remove(d.v,"/other"));d.remount();NEED(a.half(a.inode(ino)+26)==1);
        d.expect("/a/sub/data",0,"original");d.scrub();d.close();a.counts();
    }
}
inline void links() {
    Disk d(specimen(1));d.open();
    for(U n:{1,59,60,61,1023}) {
        string key="s"+std::to_string(n),path="/"+key,target(n,'T');
        OK(mod->meta->symlink(d.v,path.c_str(),target.c_str()));
        auto &a=d.im;L p=a.inode(a.find(key));
        NEED(a.at(p+28)==(n<60?0u:2u));
        d.attr(path.c_str(),"trusted.test","attr");
        NEED(a.at(p+28)==(n<60?2u:4u));
        d.remount();char buf[1025]{};U len=0;
        OK(mod->meta->readlink(d.v,path.c_str(),buf,sizeof buf,&len));
        NEED(len==n && string(buf,len)==target);
    }
    NEED(mod->meta->symlink(d.v,"/long",string(1024,'x').c_str())!=0);
    d.create("/home",2);
    OK(mod->meta->symlink(d.v,"/home/rel","../hello"));d.expect("/home/rel",0,"ext2!\n");
    OK(mod->meta->symlink(d.v,"/loop","/loop"));char c;
    NEED(mod->fs->read(d.v,"/loop",0,&c,1)!=0);
    OK(mod->meta->symlink(d.v,"/missing","//home/new"));void *h=nullptr;
    U mode=IFS_FS_OPEN_WRITE|IFS_FS_OPEN_CREATE;
    NEED(mod->fd->open(d.v,"/missing",mode|IFS_FS_OPEN_NOFOLLOW,&h)!=0);
    OK(mod->fd->open(d.v,"/missing",mode,&h));OK(mod->fd->close(d.v,h));
    d.write("/home/new",0,"f");d.expect("/missing",0,"f");d.scrub();d.close();
}
inline void special() {
    Disk d(specimen(1));d.open();
    const U kinds[]{0,0,0,0,0020000,0060000,0010000,0140000};
    for(U type=4;type<=7;type++) {
        string key="node"+std::to_string(type),path="/"+key;d.create(path.c_str(),type);
        L p=d.im.inode(d.im.find(key));NEED((d.im.half(p)&0170000)==kinds[type]);
        if(type<=5)for(auto dev: {IfsFsDeviceNumberV2{1,3},IfsFsDeviceNumberV2{4095,1048575}}) {
            OK(mod->meta->set_xattr(d.v,path.c_str(),IFS_FS_DEVICE_PROPERTY,&dev,sizeof dev,0));
            d.remount();IfsFsDeviceNumberV2 got{};U n=0;
            OK(mod->meta->get_xattr(d.v,path.c_str(),IFS_FS_DEVICE_PROPERTY,&got,sizeof got,&n));
            NEED(n==sizeof dev && !std::memcmp(&dev,&got,n));
            NEED(d.im.at(p+40)==(dev.major_number==1?259u:0u));
            NEED(d.im.at(p+44)==(dev.major_number==1?0u:UINT32_MAX));
        }
        NEED(!d.im.at(p+28) && !d.im.at(p+4));
    }
    d.scrub();d.close();
}
inline void handles() {
    Disk d(specimen(1));d.open();void *a=nullptr,*b=nullptr;
    U mode=IFS_FS_OPEN_READ|IFS_FS_OPEN_WRITE;
    OK(mod->fd->open(d.v,"/hello",mode,&a));OK(mod->fd->open(d.v,"/hello",mode,&b));
    NEED(mod->fs->unmount(d.v)==IFS_FS_BUSY);
    OK(mod->fs->remove(d.v,"/hello"));d.create("/hello");d.write("/hello",0,"new");
    NEED(d.im.find("hello")!=11);NEED(d.im.half(SB+58)!=1);
    U n=0;OK(mod->fd->pwrite(d.v,a,0,"old",3,&n));NEED(n==3);
    OK(mod->fd->close(d.v,a));char out[3];
    OK(mod->fd->pread(d.v,b,0,out,3,&n));NEED(n==3 && string(out,3)=="old");
    OK(mod->fd->close(d.v,b));NEED(d.im.half(SB+58)==1);
    NEED(mod->fd->pread(d.v,b,0,out,3,&n)!=0);
    d.remount();d.expect("/hello",0,"new");d.scrub();d.close();
}
inline void credentials() {
    Disk d(specimen(1));IfsExt2MountOptions m{};m.uid=100001;m.gid=100002;m.umask=0027;
    d.options(m);d.open();d.create("/g",2);
    auto base=d.metadata("/g");NEED(base.owner==m.uid && base.group==m.gid);
    base.mask=IFS_FS_METADATA_MODE|IFS_FS_METADATA_GROUP;base.mode=02770;base.group=123456;
    OK(mod->meta->set(d.v,"/g",&base));d.create("/g/leaf");d.create("/g/k",2);
    auto k=d.metadata("/g/k");NEED(k.group==123456 && (k.mode&02777)==02750);
    auto v=d.metadata("/g/leaf");NEED(v.group==123456 && (v.mode&0777)==0640);
    L p=d.im.inode(d.im.find("leaf",d.im.find("g")));
    NEED(d.im.half(p+120)==1 && d.im.half(p+122)==1);
    d.close();d.im.put(SB+256,0x12);d.open();d.create("/g/x",2);
    k=d.metadata("/g/x");NEED(k.owner==65534 && k.group==(123456&65535) && !(k.mode&02000));
    d.close();m.flags=IFS_EXT2_SYSVGROUPS;m.gid=902;d.open();d.create("/y");
    NEED(d.metadata("/y").group==902);d.close();
}
inline void times() {
    Disk d(specimen(1));IfsExt2MountOptions o{};o.flags=IFS_EXT2_STRICTATIME;
    d.options(o);d.open();auto m=d.metadata("/hello");
    m.mask=IFS_FS_METADATA_ACCESSED|IFS_FS_METADATA_MODIFIED|IFS_FS_METADATA_CHANGED;
    m.accessed_ns=-1;m.modified_ns=INT64_C(-2147483648000000000);m.changed_ns=INT64_C(2147483647999999999);
    OK(mod->meta->set(d.v,"/hello",&m));
    L p=d.im.inode(11);NEED(d.im.at(p+8)==UINT32_MAX && d.im.at(p+16)==0x80000000 && d.im.at(p+12)==INT32_MAX);
    m.modified_ns=INT64_C(2147483648000000000);
    NEED(mod->meta->set(d.v,"/hello",&m)!=0);
    d.expect("/hello",0,"ext2!\n");NEED(d.im.at(p+8)==d.now && d.im.at(p+12)==INT32_MAX);
    d.flags("/hello",0x80);d.now+=99;d.expect("/hello",0,"ext2!\n");NEED(d.im.at(p+8)==d.now-99);
    d.close();o.flags=IFS_EXT2_NOATIME;d.open();d.flags("/hello",0);
    U t=d.im.at(p+8);d.expect("/hello",0,"ext2!\n");NEED(d.im.at(p+8)==t);d.close();
}
inline void flags() {
    Disk d(specimen(1));d.open();d.create("/dir",2);
    d.flags("/dir",0x380c8);d.create("/dir/f");d.create("/dir/d",2);d.create("/dir/pipe",6);
    NEED(d.metadata("/dir/f").attributes==0x80c8 && d.metadata("/dir/d").attributes==0x180c8);
    NEED(d.metadata("/dir/pipe").attributes==0xc0);
    d.flags("/dir/f",0x20);d.write("/dir/f",0,"ab");
    NEED(mod->fs->write(d.v,"/dir/f",0,"!",1)==IFS_FS_ACCESS);
    NEED(mod->fs->remove(d.v,"/dir/f")==IFS_FS_ACCESS);
    d.write("/dir/f",2,"c");d.flags("/dir/f",0x10);
    NEED(mod->fs->truncate(d.v,"/dir/f",0)==IFS_FS_ACCESS);
    NEED(mod->fs->rename(d.v,"/dir/f","/moved")==IFS_FS_ACCESS);
    d.remount();d.expect("/dir/f",0,"abc");d.scrub();d.close();
}
inline void attributes() {
    Disk d(specimen(1));d.open();d.create("/two");
    d.attr("/hello","user.k","shared",1);d.attr("/two","user.k","shared",1);
    auto &a=d.im;L p=a.inode(11),q=a.inode(a.find("two")),x=a.pos(a.at(p+104));
    NEED(x && a.at(x)==0xea020000 && a.at(x+4)==2 && a.at(x+8)==1);
    NEED(a.at(p+104)==a.at(q+104) && a.at(x+32,1)==1 && a.at(x+33,1)==1);
    NEED(a.at(x+40)==6 && !std::memcmp(&a.b.at(x+a.half(x+34)),"shared",6));
    d.attr("/two","user.k","separate",2);d.remount();
    d.expectAttr("/two","user.k","separate");d.expectAttr("/hello","user.k","shared");
    NEED(a.at(x+4)==1 && a.at(p+104)!=a.at(q+104));
    auto before=a.b;
    NEED(mod->meta->set_xattr(d.v,"/two","user.k","x",1,1)==IFS_FS_EXISTS);
    NEED(a.b==before);
    NEED(mod->meta->set_xattr(d.v,"/two","user.k",nullptr,0,2)==0);
    NEED(!a.at(q+104));d.attr("/two","user.empty","");d.expectAttr("/two","user.empty","");
    d.attr("/two","security.demo","tag");d.attr("/two","trusted.k","priv");
    d.remount();d.expectAttr("/two","security.demo","tag");d.expectAttr("/two","trusted.k","priv");
    d.scrub();d.close();a.counts();
}
inline void acl() {
    Disk d(specimen(1));d.open();d.create("/group",2);
    Bytes acl{1,0,0,0, 1,0,7,0, 2,0,4,0,42,0,0,0, 4,0,5,0, 16,0,5,0, 32,0,0,0};
    OK(mod->meta->set_xattr(d.v,"/group","system.posix_acl_default",acl.data(),acl.size(),1));
    d.create("/group/child");d.create("/group/sub",2);d.remount();
    NEED((d.metadata("/group/child").mode&0777)==0640);
    Bytes read(64);U n=0;
    OK(mod->meta->get_acl(d.v,"/group/child",read.data(),read.size(),&n));
    NEED(n==acl.size() && read[6]==6 && read[10]==4 && read[22]==4 && read[12]==42);
    auto m=d.metadata("/group/child");m.mask=IFS_FS_METADATA_MODE;m.mode=0600;
    OK(mod->meta->set(d.v,"/group/child",&m));
    OK(mod->meta->get_acl(d.v,"/group/child",read.data(),read.size(),&n));
    NEED(!read[22] && read[10]==4);
    acl[10]=9;NEED(mod->meta->set_acl(d.v,"/group/child",acl.data(),acl.size())!=0);
    Bytes basic{1,0,0,0,1,0,6,0,4,0,4,0,32,0,4,0};
    OK(mod->meta->set_acl(d.v,"/group/child",basic.data(),basic.size()));
    NEED(mod->meta->get_acl(d.v,"/group/child",read.data(),read.size(),&n)==IFS_FS_NOT_FOUND);
    NEED((d.metadata("/group/child").mode&0777)==0644);d.scrub();d.close();
}
