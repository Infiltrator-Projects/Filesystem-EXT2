/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <infiltratr/filesystem_module_v2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern const IfsFsModuleApiV2 *infiltrator_filesystem_api_v2(void);
#define REQUIRE(e) do {if (!(e)) {fprintf(stderr,"%d: %s\n",__LINE__,#e);exit(2);} } while(0)
enum { bytes=16*1024*1024, payload=13*4096+31 };
enum { read_call, write_call, alloc_call, flush_call, classes };
static unsigned char *disk,*snapshot,source[payload];
static unsigned calls[classes],target,ordinal,live,sector;
static int sticky,cancel,interrupt_move;
static int fail(unsigned what) {
    unsigned n=++calls[what];
    return target==what && ordinal && (n==ordinal || (sticky && n>ordinal));
}
static int rd(void *ctx,uint64_t pos,void *buf,uint32_t n) {
    REQUIRE(ctx==disk && n==sector && pos%sector==0 && pos<=bytes-n);
    if(fail(read_call)) return -1;
    memcpy(buf,disk+pos,n);
    return 0;
}
static int wr(void *ctx,uint64_t pos,const void *buf,uint32_t n) {
    REQUIRE(ctx==disk && n==sector && pos%sector==0 && pos<=bytes-n);
    if(fail(write_call)) {
        /* A media callback may have transferred a prefix before failing. */
        memcpy(disk+pos,buf,n/2);
        return -1;
    }
    memcpy(disk+pos,buf,n);
    return 0;
}
static void *alloc_mem(void *ctx,size_t n) {
    REQUIRE(ctx==disk);
    if(fail(alloc_call)) return NULL;
    void *mem=malloc(n);
    if(mem) ++live;
    return mem;
}
static void free_mem(void *ctx,void *p) {
    REQUIRE(ctx==disk && live && p);
    --live;
    free(p);
}
static int barrier(void *ctx) {
    REQUIRE(ctx==disk);
    if(interrupt_move==2) {interrupt_move=0; return -1;}
    if(interrupt_move && disk[1082]==1) interrupt_move=2;
    return fail(flush_call)?-1:0;
}
static int cancelled(void *ctx) { REQUIRE(ctx==disk); return cancel; }
static int random_fixture(void *ctx,void *p,uint32_t n) {
    REQUIRE(ctx==disk);
    memset(p,0x52,n);
    return 0;
}
static const IfsFsCoreOpsV2 *core;
static const IfsFsHandlesV2 *files;
static const IfsFsVolumeOpsV2 *vol;
static IfsFsHostRuntimeV2 h;
static IfsFsVolumeInfoV2 info={.structure_bytes=sizeof(info)};
static void *v,*handle;

static void restore(void) {
    REQUIRE(!live);
    memcpy(disk,snapshot,bytes);
    REQUIRE(!core->mount(&h,&v,&info));
    REQUIRE(!files->open(v,"/sample",IFS_FS_OPEN_READ|IFS_FS_OPEN_WRITE,&handle));
    memset(calls,0,sizeof(calls));
}
static void finish(void) {
    REQUIRE(!files->close(v,handle));
    REQUIRE(!core->unmount(v));
    REQUIRE(!live);
}
static void move_failure(void) {
    const IfsFsDefragOpsV2 *defrag=(const void *)ifs_fs_group_v2(
        infiltrator_filesystem_api_v2(),IFS_FS_GROUP_DEFRAG);
    static unsigned char original[600*1024],check[600*1024];
    for(size_t i=0;i<sizeof(original);++i) original[i]=(unsigned char)(i^(i>>12));
    restore();
    REQUIRE(!files->close(v,handle));
    REQUIRE(!core->write(v,"/sample",0,original,sizeof(original)));
    void *plan=NULL;
    REQUIRE(!defrag->plan(v,"/",10,&plan));
    uint64_t moved=0,errors=1;
    interrupt_move=1;
    REQUIRE(defrag->execute(v,plan,&moved)==IFS_FS_IO_ERROR);
    REQUIRE(!interrupt_move && moved==256*1024);
    defrag->release_plan(v,plan);
    REQUIRE(!core->unmount(v) && !live);
    REQUIRE(!core->mount(&h,&v,&info));
    REQUIRE(!vol->scrub(v,0,&errors) && !errors);
    REQUIRE(!core->read(v,"/sample",0,check,sizeof(check)));
    REQUIRE(!memcmp(original,check,sizeof(original)));
    REQUIRE(!defrag->plan(v,"/",10,&plan));
    REQUIRE(!defrag->execute(v,plan,&moved) && moved==sizeof(original));
    REQUIRE(!defrag->verify(v,plan));
    defrag->release_plan(v,plan);
    REQUIRE(!core->unmount(v) && !live);
    printf("RELOCATION_RETRY_PASS sector=%u\n",sector);
}
static void run(void) {
    h=(IfsFsHostRuntimeV2){.abi_version=IFS_FS_HOST_ABI_V2,.structure_bytes=sizeof(h),
        .capabilities=IFS_FS_HOST_EXCLUSIVE|IFS_FS_HOST_DURABLE|IFS_FS_HOST_CANCEL,
        .volume_bytes=bytes,.logical_sector_bytes=sector,.physical_sector_bytes=sector,
        .maximum_transfer_bytes=sector,.context=disk,.read_at=rd,.write_at=wr,.flush=barrier,
        .allocate=alloc_mem,.release=free_mem,.cancelled=cancelled,.random_bytes=random_fixture};
    memset(disk,0xa5,bytes);
    REQUIRE(!vol->format(&h,2,"FAULTS",0));
    REQUIRE(!core->mount(&h,&v,&info));
    REQUIRE(!core->create(v,"/sample",IFS_FS_ENTRY_FILE));
    REQUIRE(!core->write(v,"/sample",0,"before",6));
    REQUIRE(!core->unmount(v));
    memcpy(snapshot,disk,bytes);
    unsigned counts[classes];
    uint32_t reported;
    restore();
    REQUIRE(!files->pwrite(v,handle,2,source,payload,&reported) && reported==payload);
    memcpy(counts,calls,sizeof(calls));
    finish();
    for(unsigned what=0;what<classes;++what) {
        REQUIRE(counts[what]);
        for(unsigned i=1;i<=counts[what];++i) {
            restore();
            target=what;ordinal=i;reported=42;
            int rc=files->pwrite(v,handle,2,source,payload,&reported);
            ordinal=0;
            if(rc!=(what==alloc_call ? IFS_FS_NO_MEMORY : IFS_FS_IO_ERROR) || reported ||
               memcmp(disk,snapshot,bytes)) {
                fprintf(stderr,"sector %u class %u callback %u status %d count %u\n",
                        sector,what,i,rc,reported);
                exit(1);
            }
            finish();
        }
    }
    restore();
    cancel=1;
    REQUIRE(files->pwrite(v,handle,2,source,payload,&reported)==IFS_FS_BUSY);
    cancel=0;
    REQUIRE(!reported && !calls[write_call] && !memcmp(disk,snapshot,bytes));
    finish();
    restore();
    sticky=1;target=flush_call;ordinal=2;
    REQUIRE(files->pwrite(v,handle,2,source,payload,&reported)==IFS_FS_IO_ERROR);
    sticky=0;ordinal=0;
    REQUIRE(!reported && disk[1082]==2);
    REQUIRE(core->write(v,"/sample",0,"x",1)==IFS_FS_IO_ERROR);
    finish();
    move_failure();
    /* Every attempt above starts from the identical image, including slack. */
    printf("FAULTS_PASS sector=%u read=%u write=%u alloc=%u flush=%u\n",
        sector,counts[0],counts[1],counts[2],counts[3]);
}
int main(void) {
    const IfsFsModuleApiV2 *api=infiltrator_filesystem_api_v2();
    core=(const void *)ifs_fs_group_v2(api,IFS_FS_GROUP_CORE);
    files=(const void *)ifs_fs_group_v2(api,IFS_FS_GROUP_HANDLES);
    vol=(const void *)ifs_fs_group_v2(api,IFS_FS_GROUP_VOLUME);
    disk=malloc(bytes);
    snapshot=malloc(bytes);
    REQUIRE(disk && snapshot);
    memset(source,0x3e,sizeof(source));
    for(sector=512;sector<=4096;sector*=8) run();
    free(snapshot);
    free(disk);
    return 0;
}

