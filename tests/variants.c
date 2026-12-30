/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "media.h"
#include "../include/ext2_format.h"
#include <sys/stat.h>
#include <inttypes.h>

#define REQUIRE(e) do { if (!(e)) { fprintf(stderr,"line %d %s\n",__LINE__,#e); exit(2); } } while(0)
#define OK(e) do { int rc_=(e); if (rc_) {fprintf(stderr,"line %d %s returned %d\n",__LINE__,#e,rc_); exit(2);} } while(0)
static const IfsFsCoreOpsV2 *core;
static const IfsFsVolumeOpsV2 *vol;
static const IfsFsMetadataOpsV2 *meta;
static const IfsFsHandlesV2 *handles;
static const IfsFsDefragOpsV2 *maps;
static void *v;
static IfsFsVolumeInfoV2 info={.structure_bytes=sizeof(info)};
static Media media;
static IfsFsHostRuntimeV2 host;
static void clean(void) {
    uint64_t errors=UINT64_MAX;
    OK(vol->scrub(v,0,&errors));
    REQUIRE(!errors);
}
static void read_back(const char *path,uint64_t pos,const char *data,unsigned len) {
    char buf[128];
    REQUIRE(len<=sizeof(buf));
    OK(core->read(v,path,pos,buf,len));
    REQUIRE(!memcmp(data,buf,len));
}
static void reopen(void) {
    clean();
    OK(core->unmount(v));
    OK(core->mount(&host,&v,&info));
    clean();
}
static void ready(const char *path,unsigned sector,int fresh) {
    media=(Media){.sector=sector};
    media.fd=open(path,O_RDWR|(fresh ? O_CREAT|O_EXCL : 0),0600);
    REQUIRE(media.fd>=0);
    if(fresh) REQUIRE(!ftruncate(media.fd,36ull<<20));
    struct stat s;
    REQUIRE(!fstat(media.fd,&s) && S_ISREG(s.st_mode));
    media.bytes=s.st_size;
    host=(IfsFsHostRuntimeV2){
        .abi_version=IFS_FS_HOST_ABI_V2,.structure_bytes=sizeof(host),
        .capabilities=IFS_FS_HOST_EXCLUSIVE|IFS_FS_HOST_DURABLE,.volume_bytes=media.bytes,
        .logical_sector_bytes=sector,.physical_sector_bytes=sector,.maximum_transfer_bytes=sector,
        .context=&media,.read_at=read_at,.write_at=write_at,.flush=flush,
        .allocate=allocate,.release=release,.random_bytes=entropy};
}
static void finish(void) {
    clean();
    OK(core->unmount(v));
    REQUIRE(!close(media.fd));
}
static void external(const char *path,int guest) {
    ready(path,512,0);
    OK(core->mount(&host,&v,&info));
    clean();
    if(guest==2) {
        char value[32]; uint32_t len;
        OK(meta->get_xattr(v,"/seed","user.inline",value,sizeof(value),&len));
        REQUIRE(len==6 && !memcmp(value,"before",6));
        OK(meta->set_xattr(v,"/seed","user.second","after",5,1));
        reopen();
        OK(meta->get_xattr(v,"/seed","user.inline",value,sizeof(value),&len));
        REQUIRE(len==6 && !memcmp(value,"before",6));
        OK(meta->get_xattr(v,"/seed","user.second",value,sizeof(value),&len));
        REQUIRE(len==5 && !memcmp(value,"after",5));
    }
    if(guest==1) {
        // Linux creates a sibling during the return boot. Compare the
        // flags of both children directly on disk after unmount.
        IfsFsMetadataV2 attr={.structure_bytes=sizeof(attr),
            .mask=IFS_FS_METADATA_ATTRIBUTES,.attributes=0xc0};
        OK(meta->set(v,"/guest",&attr));
        OK(core->create(v,"/guest/provider",IFS_FS_ENTRY_FILE));
        read_back("/guest/alias",0,"linux-2.6.32\n",13);
        read_back("/guestsoft",0,"linux-2.6.32\n",13);
        OK(core->write(v,"/guest/alias",0,"CXX20",5));
        read_back("/original",0,"CXX20-2.6.32\n",13);
    } else {
        read_back("/seed",0,"native",6);
        OK(core->write(v,"/seed",0,"driver",6));
    }
    OK(core->create(v,"/return",IFS_FS_ENTRY_FILE));
    OK(core->write(v,"/return",0,"branch",6));
    OK(meta->hardlink(v,"/return","/second"));
    OK(meta->symlink(v,"/shortcut","second"));
    reopen();
    read_back("/shortcut",0,"branch",6);
    if(guest==1) read_back("/guestsoft",0,"CXX20-2.6.32\n",13);
    else read_back("/seed",0,"driver",6);
    finish();
    printf("EXTERNAL_PASS %s block=%u\n",path,info.block_bytes);
}
static void sparse(unsigned block,unsigned large) {
    uint64_t n=block/4,tri=12+n+n*n;
    uint64_t index[]={0,11,12,11+n,12+n,tri-1,tri};
    OK(core->create(v,"/sparse",IFS_FS_ENTRY_FILE));
    for(unsigned i=0;i<7;++i) {
        if(!large && index[i]*block>=INT32_MAX) break;
        OK(core->write(v,"/sparse",index[i]*block+5,"mark",4));
    }
    reopen();
    for(unsigned i=0;i<7;++i) {
        if(!large && index[i]*block>=INT32_MAX) break;
        read_back("/sparse",index[i]*block,"\0\0\0\0\0mark",9);
    }
    read_back("/sparse",block*7,"\0\0\0\0",4);
    IfsFsExtentV2 page[3];
    uint64_t logical=0,ord=0;
    unsigned holes=0;
    for(;;) {
        uint32_t count=0;
        int rc=maps->map(v,"/sparse",ord,page,3,&count);
        if(rc==IFS_FS_END) break;
        REQUIRE(!rc && count && count<=3 && ord<32);
        for(unsigned i=0;i<count;++i) {
            REQUIRE(page[i].logical_offset==logical && page[i].length);
            logical+=page[i].length;
            if(page[i].flags&IFS_FS_EXTENT_HOLE) ++holes;
        }
        ord+=count;
    }
    REQUIRE(holes && logical==((large || tri*block<INT32_MAX)?tri:12+n)*block+9);
    OK(core->truncate(v,"/sparse",6));
    OK(core->truncate(v,"/sparse",block*20));
    read_back("/sparse",5,"m\0\0\0",4);
    clean();
    if(large) OK(core->write(v,"/sparse",tri*block+5,"mark",4));
}
static void unlink_open(void) {
    void *first=NULL,*second=NULL;
    uint32_t count;
    char buf[16];
    OK(handles->open(v,"/held",IFS_FS_OPEN_READ|IFS_FS_OPEN_WRITE|IFS_FS_OPEN_CREATE,&first));
    OK(handles->open(v,"/held",IFS_FS_OPEN_READ,&second));
    OK(handles->pwrite(v,first,0,"original",8,&count));
    OK(core->remove(v,"/held"));
    REQUIRE(core->read(v,"/held",0,buf,1)==IFS_FS_NOT_FOUND);
    OK(core->create(v,"/held",IFS_FS_ENTRY_FILE));
    OK(core->write(v,"/held",0,"other",5));
    OK(handles->pwrite(v,first,0,"changed!",8,&count));
    OK(handles->close(v,first));
    clean();
    OK(handles->pread(v,second,0,buf,sizeof(buf),&count));
    REQUIRE(count==8 && !memcmp(buf,"changed!",8));
    media.fail_flush=media.flushes+2;
    REQUIRE(handles->close(v,second)==IFS_FS_IO_ERROR);
    media.fail_flush=0;
    OK(handles->pread(v,second,0,buf,sizeof(buf),&count));
    REQUIRE(count==8 && !memcmp(buf,"changed!",8));
    OK(handles->close(v,second));
    reopen();
    read_back("/held",0,"other",5);
}
static void check_flags(const char *path,uint32_t expected) {
    IfsFsMetadataV2 m={.structure_bytes=sizeof(m)};
    OK(meta->get(v,path,&m));
    if(m.attributes!=expected) {
        fprintf(stderr,"%s flags %#x expected %#x\n",path,m.attributes,expected);
        exit(2);
    }
}
static void flags_test(void) {
    IfsFsMetadataV2 m={.structure_bytes=sizeof(m),.mask=IFS_FS_METADATA_ATTRIBUTES,
        .attributes=0x380c8};
    OK(core->create(v,"/flags",IFS_FS_ENTRY_DIRECTORY));
    OK(meta->set(v,"/flags",&m));
    reopen();
    OK(core->create(v,"/flags/d",IFS_FS_ENTRY_DIRECTORY));
    OK(core->create(v,"/flags/d/f",IFS_FS_ENTRY_FILE));
    OK(core->create(v,"/flags/pipe",IFS_FS_ENTRY_FIFO));
    OK(meta->symlink(v,"/flags/sl","d/f"));
    reopen();
    check_flags("/flags",0x380c8);
    check_flags("/flags/d",0x180c8);
    check_flags("/flags/d/f",0x80c8);
    check_flags("/flags/pipe",0xc0);
    check_flags("/flags/sl",0xc0);
    m.attributes=0x20;
    OK(meta->set(v,"/flags/d",&m));
    OK(core->create(v,"/flags/d/log",IFS_FS_ENTRY_FILE));
    check_flags("/flags/d/log",0x20);
    OK(core->write(v,"/flags/d/log",0,"a",1));
    REQUIRE(core->write(v,"/flags/d/log",0,"x",1)==IFS_FS_ACCESS);
    REQUIRE(core->remove(v,"/flags/d/log")==IFS_FS_ACCESS);
    OK(core->write(v,"/flags/d/log",1,"b",1));
    read_back("/flags/d/log",0,"ab",2);
    m.attributes=0x10;
    OK(meta->set(v,"/flags/d",&m));
    REQUIRE(core->create(v,"/flags/d/no",IFS_FS_ENTRY_FILE)==IFS_FS_ACCESS);
    m.attributes=0;
    OK(meta->set(v,"/flags/d",&m));
    puts("EXT2_FLAG_INHERITANCE_PASS");
}
static void permissions(void) {
    /* EXT2 version 1 on-disk ACL, owner, named user, group, mask and other. */
    const uint8_t acl[]={1,0,0,0,1,0,7,0,2,0,4,0,42,0,0,0,4,0,5,0,16,0,5,0,32,0,0,0};
    OK(meta->set_xattr(v,"/dir","system.posix_acl_default",acl,sizeof(acl),1));
    OK(core->create(v,"/dir/child",IFS_FS_ENTRY_DIRECTORY));
    OK(core->create(v,"/dir/child/item",IFS_FS_ENTRY_FILE));
    char buf[128];
    uint32_t len=0;
    OK(meta->get_acl(v,"/dir/child/item",buf,sizeof(buf),&len));
    REQUIRE(len==sizeof(acl));
    OK(meta->set_xattr(v,"/dir/child/item","user.key","value",5,1));
    REQUIRE(meta->set_xattr(v,"/dir/child/item","user.key","bad",3,1)==IFS_FS_EXISTS);
    OK(meta->set_xattr(v,"/dir/child/item","user.key","new",3,2));
    IfsFsMetadataV2 m={.structure_bytes=sizeof(m),.mask=IFS_FS_METADATA_MODE|
        IFS_FS_METADATA_OWNER|IFS_FS_METADATA_GROUP|IFS_FS_METADATA_ACCESSED|
        IFS_FS_METADATA_MODIFIED|IFS_FS_METADATA_CHANGED,.mode=0640,.owner=123456,.group=234567,
        .accessed_ns=125000000000ll,.modified_ns=456000000000ll,.changed_ns=789000000000ll};
    OK(meta->set(v,"/dir/child/item",&m));
    OK(meta->set_xattr(v,"/soft","security.test","abc",3,0));
    reopen();
    IfsFsMetadataV2 out={.structure_bytes=sizeof(out)};
    OK(meta->get(v,"/dir/child/item",&out));
    REQUIRE((out.mode&0777)==0640 && out.owner==m.owner && out.group==m.group &&
        out.accessed_ns==m.accessed_ns && out.modified_ns==m.modified_ns && out.changed_ns==m.changed_ns);
    OK(meta->get_xattr(v,"/dir/child/item","user.key",buf,sizeof(buf),&len));
    REQUIRE(len==3 && !memcmp(buf,"new",3));
    OK(meta->get_acl(v,"/dir/child/item",buf,sizeof(buf),&len));
    REQUIRE(len==sizeof(acl) && buf[6]==6 && buf[22]==4);
    OK(meta->readlink(v,"/soft",buf,sizeof(buf),&len));
    REQUIRE(len==6 && !memcmp(buf,"target",6));
}
static uint64_t discarded=0;
static int discard_free(void *ctx,uint64_t offset,uint64_t length) {
    REQUIRE(ctx==&media && length && !((offset|length)%1024) && offset+length<=media.bytes);
    discarded+=length;
    return 0;
}
static void many_groups(const char *path) {
    ready(path,512,1);
    IfsExt2FormatOptions opts={1,1024,128,16,1,1,1,1};
    host.options_data=&opts;
    host.options_bytes=sizeof(opts);
    host.options_format_id="ext2";
    host.discard=discard_free;
    host.capabilities|=IFS_FS_HOST_DISCARD;
    host.volume_bytes=media.bytes=UINT64_C(284)*1024*1024;
    REQUIRE(!ftruncate(media.fd,(off_t)media.bytes));
    OK(vol->format(&host,2,"MULTI",0));
    OK(core->mount(&host,&v,&info));
    unsigned made=0;
    char p[60];
    for(unsigned i=0;i<1000;i++) {
        snprintf(p,sizeof(p),"/item-%04u",i);
        int rc=core->create(v,p,IFS_FS_ENTRY_FILE);
        if(rc==IFS_FS_NO_SPACE) break;
        REQUIRE(rc==0);
        ++made;
        if(i%16==0) OK(core->write(v,p,0,p,strlen(p)));
    }
    REQUIRE(made==36*16-10);
    reopen();
    for(unsigned i=0;i<made;i+=16) {
        snprintf(p,sizeof(p),"/item-%04u",i);
        read_back(p,0,p,strlen(p));
    }
    OK(vol->trim(v,0,media.bytes));
    REQUIRE(discarded==info.free_bytes);
    OK(vol->set_label(v,"SECOND-TABLE"));
    REQUIRE(vol->resize(v,272ull*1024*1024,0)==IFS_FS_BUSY);
    for(unsigned i=made;i>0;--i) {
        snprintf(p,sizeof(p),"/item-%04u",i-1);
        OK(core->remove(v,p));
    }
    OK(vol->resize(v,272ull*1024*1024,0));
    reopen();
    OK(vol->resize(v,media.bytes,0));
    reopen();
    finish();
    printf("MULTI_DESCRIPTOR_PASS groups=36 descriptors=2 created=%u discarded=%" PRIu64 "\n",made,discarded);
}

static void file_limit(unsigned b,unsigned rev) {
    uint64_t pointers=b/4,t=(12+pointers+pointers*pointers+pointers*pointers*pointers)*b;
    uint64_t sectors=(UINT32_MAX/(b/512)-(3+2*pointers+pointers*pointers))*b;
    uint64_t last=rev?(t<sectors?t:sectors):INT32_MAX;
    OK(core->create(v,"/limit",IFS_FS_ENTRY_FILE));
    OK(core->write(v,"/limit",last-1,"X",1));
    reopen();
    read_back("/limit",last-4,"\0\0\0X",4);
    unsigned before=media.writes;
    REQUIRE(core->write(v,"/limit",last,"X",1)!=0);
    REQUIRE(core->truncate(v,"/limit",last+1)!=0);
    REQUIRE(core->write(v,"/limit",UINT64_MAX,"X",1)!=0);
    REQUIRE(before==media.writes);
    OK(core->truncate(v,"/limit",0));
    reopen();
    OK(core->remove(v,"/limit"));
    printf("EOF_LIMIT_PASS revision=%u block=%u size=%"PRIu64"\n",rev,b,last);
}

static void variant(const char *path,unsigned rev,unsigned block,unsigned inode,unsigned sparse_super) {
    ready(path,block>=4096 ? 4096 : 512,1);
    IfsExt2FormatOptions opts={rev,block,inode,1024,sparse_super,rev,rev,rev};
    host.options_data=&opts;
    host.options_bytes=sizeof(opts);
    host.options_format_id="ext2";
    OK(vol->format(&host,rev?2:0,rev?"TEST":NULL,0));
    OK(core->mount(&host,&v,&info));
    REQUIRE(info.block_bytes==block);
    clean();
    OK(vol->resize(v,15ull<<20,0));
    reopen();
    REQUIRE(info.total_bytes==(15ull<<20));
    OK(vol->resize(v,media.bytes,0));
    reopen();
    REQUIRE(info.total_bytes==media.bytes);
    flags_test();
    OK(core->create(v,"/dir",IFS_FS_ENTRY_DIRECTORY));
    OK(core->create(v,"/other",IFS_FS_ENTRY_DIRECTORY));
    OK(core->create(v,"/other/sub",IFS_FS_ENTRY_DIRECTORY));
    OK(core->rename(v,"/other/sub","/dir/sub"));
    REQUIRE(core->rename(v,"/dir","/dir/sub/descendant")!=IFS_FS_OK);
    OK(core->remove(v,"/dir/sub"));
    void *f=NULL;
    uint32_t count=0;
    OK(handles->open(v,"/target",IFS_FS_OPEN_READ|IFS_FS_OPEN_WRITE|IFS_FS_OPEN_CREATE,&f));
    OK(handles->pwrite(v,f,0,"data",4,&count));
    REQUIRE(count==4);
    OK(meta->hardlink(v,"/target","/other/alias"));
    OK(meta->symlink(v,"/soft","target"));
    OK(handles->close(v,f));
    if(rev) {
        permissions();
        /* This 36 MiB fixture has at most five groups. For sparse
         * copies only groups 0, 1 and 3 contain a superblock. */
        unsigned char bitmap[2][4096]={{0}};
        if (sparse_super && block==1024) for(unsigned i=0;i<2;++i) {
            off_t pos=(off_t)((2u+2u*i)*8192u+1u)*1024;
            REQUIRE(pread(media.fd,bitmap[i],block,pos)==(ssize_t)block);
        }
        OK(vol->set_label(v,"AFTER"));
        char label[17];
        OK(vol->label(v,label,sizeof(label),&count));
        REQUIRE(count==5 && !strcmp(label,"AFTER"));
        for(uint64_t g=1;g*block*8*block<media.bytes;++g) {
            if(sparse_super && (g==2 || g==4)) {
                unsigned char current[4096];
                off_t pos=(off_t)(g*block*8+(block==1024))*block;
                REQUIRE(pread(media.fd,current,block,pos)==(ssize_t)block);
                REQUIRE(!memcmp(current,bitmap[g/2-1],block));
                continue;
            }
            off_t at=(off_t)((g*block*8+(block==1024))*block+120);
            REQUIRE(pread(media.fd,label,5,at)==5 && !memcmp(label,"AFTER",5));
        }
    }
    OK(core->remove(v,"/target"));
    OK(core->rename(v,"/other/alias","/target"));
    read_back("/soft",0,"data",4);
    OK(core->create(v,"/fifo",IFS_FS_ENTRY_FIFO));
    OK(core->create(v,"/socket",IFS_FS_ENTRY_SOCKET));
    for(unsigned t=IFS_FS_ENTRY_CHAR_DEVICE;t<=IFS_FS_ENTRY_BLOCK_DEVICE;++t) {
        const char *name=t==IFS_FS_ENTRY_CHAR_DEVICE?"/ch":"/blk";
        IfsFsDeviceNumberV2 dev={t==IFS_FS_ENTRY_CHAR_DEVICE?1u:4095u,t==IFS_FS_ENTRY_CHAR_DEVICE?3u:1048575u},got;
        OK(core->create(v,name,t));
        OK(meta->set_xattr(v,name,IFS_FS_DEVICE_PROPERTY,&dev,sizeof(dev),0));
        OK(meta->get_xattr(v,name,IFS_FS_DEVICE_PROPERTY,&got,sizeof(got),&count));
        REQUIRE(count==sizeof(dev) && !memcmp(&dev,&got,sizeof(dev)));
    }
    char longname[258];
    memset(longname,'Q',sizeof(longname));
    longname[0]='/';longname[256]=0;
    OK(core->create(v,longname,IFS_FS_ENTRY_FILE));
    longname[256]='Q';longname[257]=0;
    REQUIRE(core->create(v,longname,IFS_FS_ENTRY_FILE)!=IFS_FS_OK);
    file_limit(block,rev);
    unlink_open();
    sparse(block,rev);
    finish();
    printf("VARIANT_PASS revision=%u block=%u inode=%u sparse=%u\n",rev,block,inode,sparse_super);
}
static void reshape(const char *path,const char *layout,const char *operation) {
    const uint64_t small=24ull<<20,large=36ull<<20;
    int fresh=!strcmp(operation,"create");
    ready(path,512,fresh);
    IfsExt2LayoutOptions opts={.format={1,1024,128,128,1,1,1,1},
        .blocks_per_group=1024,.meta_bg=!strcmp(layout,"meta"),
        .reserved_gdt_blocks=!strcmp(layout,"reserve") ? 8 : 0,
        .reserved_blocks=32,.reserved_uid=42,.reserved_gid=75,.directory_index=1};
    if(fresh) {
        host.options_data=&opts;
        host.options_bytes=sizeof(opts);
        host.options_format_id="ext2";
        host.volume_bytes=small;
        OK(vol->format(&host,2,"LAYOUT",0));
        host.volume_bytes=large;
    }
    REQUIRE(media.bytes==large);
    OK(core->mount(&host,&v,&info));
    if(fresh) {
        OK(core->create(v,"/seed",IFS_FS_ENTRY_FILE));
        OK(core->write(v,"/seed",0,"native",6));
    }
    read_back("/seed",0,"native",6);
    clean();
    uint64_t target=!strcmp(operation,"shrink") ? small : large;
    REQUIRE(info.total_bytes!=target);
    media.fail_flush=media.flushes+2;
    REQUIRE(vol->resize(v,target,0)==IFS_FS_IO_ERROR);
    media.fail_flush=0;
    reopen();
    REQUIRE(info.total_bytes!=target);
    read_back("/seed",0,"native",6);
    OK(vol->resize(v,target,0));
    reopen();
    REQUIRE(info.total_bytes==target);
    read_back("/seed",0,"native",6);
    OK(core->create(v,"/roundtrip",IFS_FS_ENTRY_FILE));
    OK(core->write(v,"/roundtrip",20480,"payload",7));
    reopen();
    read_back("/roundtrip",20480,"payload",7);
    OK(core->remove(v,"/roundtrip"));
    finish();
    // Simulate a Linux writable mount interrupted with a stale summary.
    uint16_t state=0;
    uint32_t before=0;
    int fd=open(path,O_RDWR);
    REQUIRE(fd>=0);
    REQUIRE(pread(fd,&before,4,1024+12)==4 && before>0);
    REQUIRE(pwrite(fd,&state,2,1024+58)==2);
    uint32_t stale=before-1;
    REQUIRE(pwrite(fd,&stale,4,1024+12)==4);
    REQUIRE(close(fd)==0);
    ready(path,512,0);
    OK(core->mount(&host,&v,&info));
    uint64_t recovered=0;
    OK(maps->recover(v,0,&recovered));
    REQUIRE(recovered==1);
    REQUIRE(info.free_bytes==(uint64_t)before*1024);
    read_back("/seed",0,"native",6);
    finish();
    printf("LAYOUT_RESIZE_RECOVERY_PASS %s %s %s\n",path,layout,operation);
}
static void wide(const char *path,unsigned block) {
    ready(path,4096,1);
    IfsExt2LayoutOptions opts={.format={1,block,256,1024,1,1,1,1},.blocks_per_group=8192};
    host.options_format_id="ext2";
    host.options_data=&opts;
    host.options_bytes=sizeof(opts);
    OK(vol->format(&host,2,"WIDE",0));
    OK(core->mount(&host,&v,&info));
    REQUIRE(info.block_bytes==block);
    OK(core->create(v,"/large",IFS_FS_ENTRY_FILE));
    OK(core->write(v,"/large",12ull*block-3,"split",5));
    OK(core->create(v,"/folder",IFS_FS_ENTRY_DIRECTORY));
    OK(meta->symlink(v,"/folder/ref","../large"));
    OK(meta->set_xattr(v,"/large","user.native","b",1,1));
    reopen();
    read_back("/folder/ref",12ull*block-3,"split",5);
    finish();
    printf("WIDE_BLOCK_PASS %u\n",block);
}
int main(int argc,char **argv) {
    const IfsFsModuleApiV2 *api=infiltrator_filesystem_api_v2();
    core=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_CORE);
    vol=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_VOLUME);
    meta=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_METADATA);
    handles=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_HANDLES);
    maps=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_DEFRAG);
    if(argc==4 && !strcmp(argv[1],"wide")) wide(argv[2],atoi(argv[3]));
    else if(argc==5 && !strcmp(argv[1],"reshape")) reshape(argv[2],argv[3],argv[4]);
    else if(argc==3 && !strcmp(argv[1],"groups")) many_groups(argv[2]);
    else if(argc==3) external(argv[2],!strcmp(argv[1],"inline") ? 2 : !strcmp(argv[1],"guest"));
    else if(argc==6) variant(argv[1],atoi(argv[2]),atoi(argv[3]),atoi(argv[4]),atoi(argv[5]));
    else return 1;
    return 0;
}

