/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Linux EXT2 policy, explicit repair and refusal cases on throwaway media. */
#include "media.h"
#include "../include/ext2_format.h"

#define CHECK(x) do {if (!(x)) {fprintf(stderr,"native.c:%d: %s\n",__LINE__,#x);exit(2);}}while(0)
#define OK(x) do {int status_=(x); if(status_) {fprintf(stderr,"native.c:%d: %s = %d\n",__LINE__,#x,status_);exit(3);}}while(0)

static Media image;
static IfsFsHostRuntimeV2 host;
static IfsFsVolumeInfoV2 info={.structure_bytes=sizeof(info)};
static const IfsFsCoreOpsV2 *core;
static const IfsFsMetadataOpsV2 *meta;
static const IfsFsVolumeOpsV2 *volume;
static const IfsFsHandlesV2 *handles;
static void *v;
static uint64_t clock_ns=1700000000000000000ull;
static uint64_t now(void *p) { CHECK(p==&image); return clock_ns; }

static void start(const char *path,unsigned rev) {
    image=(Media){.fd=open(path,O_CREAT|O_EXCL|O_RDWR,0600),.bytes=36ull<<20,.sector=512};
    CHECK(image.fd>=0 && ftruncate(image.fd,image.bytes)==0);
    host=(IfsFsHostRuntimeV2){
        .abi_version=IFS_FS_HOST_ABI_V2,.structure_bytes=sizeof(host),
        .capabilities=IFS_FS_HOST_EXCLUSIVE|IFS_FS_HOST_DURABLE|IFS_FS_HOST_CLOCK,
        .volume_bytes=image.bytes,.logical_sector_bytes=512,.physical_sector_bytes=512,
        .maximum_transfer_bytes=512,.context=&image,.read_at=read_at,.write_at=write_at,
        .flush=flush,.allocate=allocate,.release=release,.random_bytes=entropy,.monotonic_ns=now,.realtime_ns=now};
    OK(volume->format(&host,rev,NULL,0));
}
static void options(IfsExt2MountOptions *policy) {
    host.options_format_id="ext2";
    host.options_data=policy;
    host.options_bytes=sizeof(*policy);
}
static void mount_volume(void) { OK(core->mount(&host,&v,&info)); }
static void clean(void) {
    uint64_t errors=99;
    OK(volume->scrub(v,0,&errors));
    CHECK(!errors);
    OK(core->unmount(v));
}
static void read_bytes(const char *path,uint64_t offset,const char *expected) {
    char buf[32];
    size_t n=strlen(expected);
    CHECK(n<sizeof(buf));
    OK(core->read(v,path,offset,buf,n));
    CHECK(!memcmp(buf,expected,n));
}
static void put(off_t pos,uint32_t n,unsigned bytes) {
    CHECK(pwrite(image.fd,&n,bytes,pos)==(ssize_t)bytes);
}
static uint32_t get(off_t pos,unsigned bytes) {
    uint32_t n=0;
    CHECK(pread(image.fd,&n,bytes,pos)==(ssize_t)bytes);
    return n;
}
static void clear_bit(off_t pos,unsigned bit) {
    unsigned mask=1u<<(bit%8);
    unsigned val=get(pos+bit/8,1);
    CHECK(val&mask);
    put(pos+bit/8,val&~mask,1);
}
static void metadata(const char *path) {
    start(path,0);
    IfsExt2MountOptions policy={.flags=IFS_EXT2_STRICTATIME|IFS_EXT2_UPGRADE_REV0,
        .uid=100001,.gid=100002,.umask=0027};
    options(&policy);
    mount_volume();
    OK(core->create(v,"/data",IFS_FS_ENTRY_FILE));
    IfsFsMetadataV2 m={.structure_bytes=sizeof(m)};
    OK(meta->get(v,"/data",&m));
    CHECK(m.owner==policy.uid && m.group==policy.gid && (m.mode&0777)==0640);
    uint64_t last=2147483651ull;
    image.fail_flush=image.flushes+2;
    CHECK(core->write(v,"/data",last,"big",3)==IFS_FS_IO_ERROR);
    image.fail_flush=0;
    CHECK(get(1024+76,4)==0 && get(1024+100,4)==0);
    CHECK(get(8193*1024+76,4)==0 && get(8193*1024+100,4)==0);
    OK(core->write(v,"/data",last,"big",3));
    clean();
    CHECK(get(1024+76,4)==1 && (get(1024+100,4)&2));
    CHECK(get(8193*1024+76,4)==1 && (get(8193*1024+100,4)&2));
    CHECK(get(8193*1024+90,2)==1);
    mount_volume();
    m.mask=IFS_FS_METADATA_MODIFIED|IFS_FS_METADATA_ACCESSED|IFS_FS_METADATA_CHANGED;
    m.modified_ns=-1; m.accessed_ns=-1000000001; m.changed_ns=5000000000;
    OK(meta->set(v,"/data",&m));
    m.mask=IFS_FS_METADATA_MODIFIED; m.modified_ns=2147483648000000000ll;
    CHECK(meta->set(v,"/data",&m)==IFS_FS_INVALID);
    OK(meta->get(v,"/data",&m));
    CHECK(m.modified_ns==-1000000000 && m.accessed_ns==-2000000000 && m.changed_ns==5000000000);
    read_bytes("/data",last,"big");
    OK(meta->get(v,"/data",&m));
    CHECK(m.accessed_ns==(int64_t)clock_ns && m.changed_ns==5000000000);
    m.mask=IFS_FS_METADATA_ATTRIBUTES; m.attributes=128;
    OK(meta->set(v,"/data",&m));
    clock_ns+=1000000000;
    unsigned writes=image.writes;
    read_bytes("/data",last,"big");
    CHECK(image.writes==writes);
    const uint8_t basic[]={1,0,0,0,1,0,6,0,4,0,4,0,32,0,4,0};
    OK(meta->set_acl(v,"/data",basic,sizeof(basic)));
    uint32_t bytes;
    CHECK(meta->get_acl(v,"/data",NULL,0,&bytes)==IFS_FS_NOT_FOUND);
    OK(meta->get(v,"/data",&m));
    CHECK((m.mode&0777)==0644);
    OK(meta->set_xattr(v,"/data","user.empty","",0,1));
    OK(meta->get_xattr(v,"/data","user.empty",NULL,0,&bytes));
    CHECK(bytes==0);
    OK(meta->set_xattr(v,"/data","user.empty",NULL,0,2));
    CHECK(meta->get_xattr(v,"/data","user.empty",NULL,0,&bytes)==IFS_FS_NOT_FOUND);
    OK(core->create(v,"/group",IFS_FS_ENTRY_DIRECTORY));
    m.mask=IFS_FS_METADATA_MODE|IFS_FS_METADATA_GROUP; m.group=123456; m.mode=02770;
    OK(meta->set(v,"/group",&m));
    OK(core->create(v,"/group/nested",IFS_FS_ENTRY_DIRECTORY));
    OK(meta->get(v,"/group/nested",&m));
    CHECK((m.mode&02777)==02750 && m.group==123456);
    OK(meta->symlink(v,"/group/link","./nested//target"));
    OK(meta->symlink(v,"/absolute","//group/link"));
    void *file=NULL;
    unsigned create=IFS_FS_OPEN_CREATE|IFS_FS_OPEN_WRITE;
    CHECK(handles->open(v,"/absolute",create|IFS_FS_OPEN_EXCLUSIVE,&file)==IFS_FS_EXISTS);
    CHECK(handles->open(v,"/absolute",create|IFS_FS_OPEN_NOFOLLOW,&file)==IFS_FS_ACCESS);
    OK(handles->open(v,"/absolute",create,&file));
    OK(handles->pwrite(v,file,0,"joined",6,&bytes));
    OK(handles->close(v,file));
    read_bytes("/group/nested/target",0,"joined");
    CHECK(core->remove(v,"/group/nested/target/")!=IFS_FS_OK);
    OK(core->create(v,"/group////more/",IFS_FS_ENTRY_DIRECTORY));
    OK(core->remove(v,"/group/more/"));
    OK(core->create(v,"/bsd",IFS_FS_ENTRY_DIRECTORY));
    m.mask=IFS_FS_METADATA_GROUP; m.group=502;
    OK(meta->set(v,"/bsd",&m));
    clean();
    // s_default_mount_opts requests BSD group inheritance and 16-bit IDs.
    put(1024+256,0x12,4);
    mount_volume();
    OK(meta->get(v,"/data",&m));
    CHECK(m.owner==(policy.uid&65535) && m.group==(policy.gid&65535));
    OK(core->create(v,"/bsd/child",IFS_FS_ENTRY_FILE));
    OK(meta->get(v,"/bsd/child",&m));
    CHECK(m.group==502 && m.owner==65534);
    OK(core->create(v,"/group/bsd-dir",IFS_FS_ENTRY_DIRECTORY));
    OK(meta->get(v,"/group/bsd-dir",&m));
    CHECK(m.group==(123456&65535) && !(m.mode&02000));
    clean();
    policy.flags=IFS_EXT2_SYSVGROUPS;
    policy.gid=503;
    mount_volume();
    OK(core->create(v,"/bsd/sysv",IFS_FS_ENTRY_FILE));
    OK(meta->get(v,"/bsd/sysv",&m));
    CHECK(m.group==503 && m.owner==65534);
    m.mask=IFS_FS_METADATA_OWNER|IFS_FS_METADATA_GROUP; m.owner=65535; m.group=1048576;
    OK(meta->set(v,"/bsd/sysv",&m));
    clean();
    put(1024+256,0,4);
    policy.flags=0;
    mount_volume();
    OK(meta->get(v,"/bsd/sysv",&m));
    CHECK(m.owner==65535 && m.group==65534);
    OK(meta->get(v,"/data",&m));
    CHECK(m.owner==100001 && m.group==100002);
    clean();
    puts("NATIVE_UID16_AND_DEFAULT_MOUNT_OPTIONS_PASS");
    host.capabilities=IFS_FS_HOST_READ_ONLY|IFS_FS_HOST_CLOCK;
    host.write_at=NULL; host.flush=NULL;
    mount_volume();
    read_bytes("/data",last,"big");
    clean();
    CHECK(close(image.fd)==0);
    puts("NATIVE_IDENTITY_TIMES_ACL_LARGE_FILE_PASS");
}
static void repair(const char *path) {
    start(path,2);
    mount_volume();
    OK(core->create(v,"/alpha",IFS_FS_ENTRY_FILE));
    OK(core->write(v,"/alpha",0,"one",3));
    OK(core->create(v,"/beta",IFS_FS_ENTRY_FILE));
    OK(core->write(v,"/beta",0,"two",3));
    OK(core->create(v,"/sub",IFS_FS_ENTRY_DIRECTORY));
    OK(core->create(v,"/sub/nested",IFS_FS_ENTRY_DIRECTORY));
    OK(core->create(v,"/sub/nested/file",IFS_FS_ENTRY_FILE));
    OK(core->write(v,"/sub/nested/file",0,"intact",6));
    OK(meta->set_xattr(v,"/alpha","user.shared","same",4,1));
    OK(meta->set_xattr(v,"/beta","user.shared","same",4,1));
    clean();
    off_t map=get(4096,4)*4096, imap=get(4100,4)*4096, table=get(4104,4)*4096;
    off_t alpha=table+10*256,beta=table+11*256;
    uint32_t shared=get(alpha+104,4);
    CHECK(shared && shared==get(beta+104,4) && get((off_t)shared*4096+4,4)==2);
    mount_volume();
    OK(meta->set_xattr(v,"/beta","user.shared","other",5,2));
    uint32_t bytes;
    char data[8];
    OK(meta->get_xattr(v,"/alpha","user.shared",data,sizeof(data),&bytes));
    CHECK(bytes==4 && !memcmp(data,"same",4));
    CHECK(get(alpha+104,4)!=get(beta+104,4) && get((off_t)shared*4096+4,4)==1);
    OK(meta->set_xattr(v,"/beta","user.shared",NULL,0,2));
    clean();
    puts("NATIVE_ATTRIBUTE_SHARING_AND_COPY_ON_WRITE_PASS");
    uint32_t a=get(alpha+40,4),b=get(beta+40,4);
    CHECK(a && b && a!=b);
    put(beta+40,a,4);
    mount_volume();
    unsigned writes=image.writes;
    uint64_t count;
    CHECK(volume->repair(v,0,&count)==IFS_FS_CORRUPT && image.writes==writes);
    OK(core->unmount(v));
    put(beta+40,b,4);
    clear_bit(map,a);
    clear_bit(imap,10);
    put(alpha+26,9,2);
    put(beta+28,0,4);
    off_t sub=get(table+12*256+40,4)*4096;
    put(sub+12,13,4);
    mount_volume();
    OK(volume->check(v,0,&count)); CHECK(count);
    writes=image.writes;
    CHECK(core->write(v,"/beta",0,"bad",3)==IFS_FS_CORRUPT && image.writes==writes);
    image.fail_flush=image.flushes+2;
    CHECK(volume->repair(v,0,&count)==IFS_FS_IO_ERROR);
    image.fail_flush=0;
    CHECK(get(alpha+26,2)==9 && get(beta+28,4)==0 && get(sub+12,4)==13);
    OK(volume->repair(v,0,&count)); CHECK(count);
    read_bytes("/alpha",0,"one");
    read_bytes("/beta",0,"two");
    clean();
    CHECK(get(alpha+26,2)==1 && get(beta+28,4)==8 && get(sub+12,4)==2);
    // Disconnect an actual inode. A clean read must not silently recreate it.
    off_t root=get(table+256+40,4)*4096;
    CHECK(get(root+24,4)==11);
    put(root+24,0,4);
    CHECK(get(root+52,4)==13);
    put(root+52,0,4);
    mount_volume();
    OK(volume->check(v,0,&count)); CHECK(count);
    OK(volume->repair(v,0,&count)); CHECK(count);
    clean();
    mount_volume();
    read_bytes("/lost+found/#11",0,"one");
    read_bytes("/lost+found/#13/nested/file",0,"intact");
    read_bytes("/lost+found/#13/../#11",0,"one");
    read_bytes("/beta",0,"two");
    OK(volume->repair(v,0,&count)); CHECK(!count);
    clean();
    CHECK(close(image.fd)==0);
    puts("NATIVE_OWNERSHIP_REPAIR_REFUSAL_AND_RECONNECT_PASS");
}
static void backup(const char *path) {
    start(path,0);
    mount_volume();
    OK(core->create(v,"/saved",IFS_FS_ENTRY_FILE));
    OK(core->write(v,"/saved",0,"survivor",8));
    clean();
    uint32_t map=get(2048,4);
    CHECK(map>2 && get(8193*1024+56,2)==0xef53);
    put(1024+56,0,2); put(2048,0,4);
    uint32_t variant=0;
    CHECK(core->probe(&host,&variant)!=IFS_FS_OK);
    CHECK(core->mount(&host,&v,&info)!=IFS_FS_OK);
    unsigned writes=image.writes;
    IfsExt2MountOptions policy={.superblock_1k=8193};
    options(&policy);
    CHECK(core->mount(&host,&v,&info)==IFS_FS_ACCESS);
    IfsFsHostRuntimeV2 writable=host;
    host.capabilities=IFS_FS_HOST_READ_ONLY|IFS_FS_HOST_CLOCK;
    host.write_at=NULL; host.flush=NULL;
    mount_volume();
    read_bytes("/saved",0,"survivor");
    clean();
    CHECK(writes==image.writes);
    host=writable;
    policy.flags=IFS_EXT2_RESTORE_PRIMARY;
    // Even a bad primary signature must not allow recovery over a
    // different geometry when enough of the primary is still intact.
    uint32_t total=get(1024+4,4);
    put(1024+4,total-1,4);
    CHECK(core->mount(&host,&v,&info)==IFS_FS_CORRUPT && !v && image.writes==writes);
    put(1024+4,total,4);
    image.fail_flush=image.flushes+2;
    CHECK(core->mount(&host,&v,&info)==IFS_FS_IO_ERROR && !v);
    image.fail_flush=0;
    CHECK(!get(1024+56,2) && !get(2048,4));
    mount_volume();
    clean();
    CHECK(get(1024+56,2)==0xef53 && get(2048,4)==map);
    policy=(IfsExt2MountOptions){0};
    mount_volume();
    read_bytes("/saved",0,"survivor");
    clean();
    CHECK(close(image.fd)==0);
    puts("NATIVE_ALTERNATE_SUPERBLOCK_READ_ONLY_AND_RESTORE_PASS");
}
int main(int argc,char **argv) {
    CHECK(argc==4);
    const IfsFsModuleApiV2 *api=infiltrator_filesystem_api_v2();
    core=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_CORE);
    meta=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_METADATA);
    volume=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_VOLUME);
    handles=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_HANDLES);
    metadata(argv[1]);
    repair(argv[2]);
    backup(argv[3]);
    return 0;
}
