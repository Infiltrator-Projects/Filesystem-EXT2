/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "media.h"
#include "../module/filesystem_partition_v2.h"
#include <inttypes.h>
#include <sys/stat.h>
#define MUST(x) do {int rc_=(x); if(rc_){fprintf(stderr,"failed %s = %d at %d\n", #x,rc_,__LINE__); exit(3);}} while(0)
static const IfsFsCoreOpsV2 *c;
static const IfsFsVolumeOpsV2 *vol;
static const IfsFsHandlesV2 *handles;
static const IfsFsMetadataOpsV2 *md;
static IfsFsHostRuntimeV2 h,ro;
static Media m;
static void *s;
static IfsFsVolumeInfoV2 vi;
static long outstanding;
static unsigned defects;
#define EXPECT(x) do {if (!(x)) {++defects;fprintf(stderr,"Mismatch at %d %s\n",__LINE__,#x);}} while (0)
static void *a(void *k,size_t n){void *p=allocate(k,n);if(p)outstanding++;return p;}
static void d(void *k,void *p){if(p)outstanding--;release(k,p);}
static int st(const char *p,int64_t *sz){
 char name[256];IfsFsEntryV2 entry={.structure_bytes=sizeof(entry),.name=name,.name_capacity=sizeof(name)};
 int rc=c->stat(s,p,&entry);*sz=rc?-1:(int64_t)entry.size_bytes;return rc;
}
static int64_t size(const char *p){int64_t sz;int rc=st(p,&sz);if(rc&&rc!=IFS_FS_NOT_FOUND)fprintf(stderr,"stat failed %d\n",rc);return sz;}
static void create(const char *p,const char *bytes,unsigned n){MUST(c->create(s,p,IFS_FS_ENTRY_FILE));if(n)MUST(c->write(s,p,0,bytes,n));}
static void begin(unsigned sector){
 m=(Media){.bytes=32ull*1024u*1024u,.sector=sector,.fd=-1};
 char t[]="/tmp/ext2-compare.XXXXXX";m.fd=mkstemp(t);if(m.fd<0)exit(3);MUST(unlink(t));MUST(ftruncate(m.fd,(off_t)m.bytes));
 h=(IfsFsHostRuntimeV2){.abi_version=IFS_FS_HOST_ABI_V2,.structure_bytes=sizeof(h),
 .capabilities=IFS_FS_HOST_EXCLUSIVE|IFS_FS_HOST_DURABLE,.volume_bytes=m.bytes,
 .logical_sector_bytes=sector,.physical_sector_bytes=sector,.maximum_transfer_bytes=sector,
 .context=&m,.read_at=read_at,.write_at=write_at,.flush=flush,.allocate=a,.release=d,.random_bytes=entropy};
 ro=h;ro.capabilities=IFS_FS_HOST_READ_ONLY;ro.write_at=NULL;ro.flush=NULL;
 vi=(IfsFsVolumeInfoV2){.structure_bytes=sizeof(vi)};
 MUST(vol->format(&h,2,"HAL",0));MUST(c->mount(&h,&s,&vi));
}
static void finish(void){
 MUST(c->unmount(s));MUST(close(m.fd));if(outstanding){fprintf(stderr,"outstanding=%ld\n",outstanding);exit(3);}
}
static void reboot(void){MUST(c->unmount(s));MUST(c->mount(&ro,&s,&vi));}
static unsigned opfailure(unsigned sector,int action,unsigned at){
 begin(sector);
 char buf[131072],tmp[131072];memset(buf,'T',sizeof(buf));
 if(action==0)create("/a","NEW",3);
 create("/b",buf,action==2?0:4096);
 void *fp=NULL;uint32_t written=0;
 if(action==2)MUST(handles->open(s,"/b",IFS_FS_OPEN_WRITE,&fp));
 unsigned f=m.flushes;
 m.fail_flush=at?f+at:0;
 int rc=(action==0?c->rename(s,"/a","/b"):action==1?c->remove(s,"/b"):handles->pwrite(s,fp,0,buf,sizeof(buf),&written));
 unsigned count=m.flushes-f;
 m.fail_flush=0;
 if(fp)MUST(handles->close(s,fp));
 reboot();
 int64_t b=size("/b"),a=action==0?size("/a"):-1;
 int ok=0;
 if(b>0&&b<=(int64_t)sizeof(tmp)){MUST(c->read(s,"/b",0,tmp,b));ok=memcmp(tmp,b==3?"NEW":buf,b)==0;}
 if(a>0){MUST(c->read(s,"/a",0,tmp,a));if(a!=3||memcmp(tmp,"NEW",3))exit(3);}
 uint64_t errors=777;MUST(vol->check(s,0,&errors));
 printf("sector=%u op=%s fail=%u flushes=%u status=%d source=%"PRId64" dest=%"PRId64" match=%d reported=%u errors=%"PRIu64"\n",sector,action==0?"rename":action==1?"unlink":"pwrite",at,count,rc,a,b,ok,written,errors);
 EXPECT(!errors);
 if (at) {
   EXPECT(rc==IFS_FS_IO_ERROR && !written);
   if(action==0) EXPECT(a==3);
   if(action==2) EXPECT(b==0);
   else EXPECT(b==4096 && ok);
 } else {
   EXPECT(!rc && count>0 && count<128);
   if(action==0) EXPECT(a==-1 && b==3 && ok);
   if(action==1) EXPECT(b==-1);
   if(action==2) EXPECT(b==131072 && ok && written==131072);
 }
 finish();
 return count;
}
static void symlink_test(unsigned sector){
 begin(sector);char target[100],out[1024];uint32_t n;
 for(unsigned i=59;i<=61;++i){
   char path[24];sprintf(path,"/sym%u",i);memset(target,'x',i);target[i]=0;
   MUST(md->symlink(s,path,target));MUST(md->readlink(s,path,out,sizeof(out),&n));
   unsigned char inode[256];if(pread(m.fd,inode,256,4*4096+(10+i-59)*256)!=256) exit(3);
   EXPECT(n==i && !memcmp(out,target,i));
   printf("symlink=%u readlink=%u match=%d sectors=%u\n",i,n,n==i&&!memcmp(out,target,i),inode[28]);
 }
 const char target2[]="/documents/report";MUST(md->symlink(s,"/link",target2));
 MUST(md->readlink(s,"/link",out,sizeof(out),&n));if(n!=strlen(target2)||memcmp(out,target2,n))exit(3);
 int x=md->set_xattr(s,"/link","security.test","abc",3,0);
 reboot();
 int xread=md->get_xattr(s,"/link","security.test",out,sizeof(out),&n);
 int link=md->readlink(s,"/link",out,sizeof(out),&n);
 uint64_t errors=777;int chk=vol->check(s,0,&errors);
 EXPECT(!x && !xread && !link && n==strlen(target2) && !memcmp(out,target2,n) && !chk && !errors);
 printf("sector=%u inline symlink with EA: set=%d get=%d readlink=%d n=%u check=%d errors=%"PRIu64"\n",sector,x,xread,link,n,chk,errors);
 finish();
}
static void lifetime(unsigned sector){
 begin(sector);create("/a","ABC",3);void *fp=NULL;MUST(handles->open(s,"/a",IFS_FS_OPEN_READ,&fp));
 int busy=c->unmount(s);int64_t sz;int statrc=st("/a",&sz);int close_rc=handles->close(s,fp);int retry=c->unmount(s);
 EXPECT(busy==IFS_FS_BUSY && !statrc && sz==3 && !close_rc && !retry && !outstanding);
 printf("sector=%u open -> unmount=%d stat=%d close=%d retry=%d leaked_allocs=%ld\n",sector,busy,statrc,close_rc,retry,outstanding);
 MUST(close(m.fd));
}
static void size_test(unsigned sector){
 begin(sector);create("/a","ABC",3);
 uint64_t limit=(12ull+1024+1024*1024+1024ull*1024*1024)*4096;
 char byte='A';int rc=c->truncate(s,"/a",limit+1);
 reboot();int rd=c->read(s,"/a",limit,&byte,1);
 EXPECT(rc && size("/a")==3);
 printf("sector=%u sparse requested=%"PRIu64" truncate=%d remounted=%"PRId64" last_read=%d\n",sector,limit+1,rc,size("/a"),rd);
 finish();
}
static void stop_at(unsigned sector,unsigned operation,unsigned stop,unsigned last){
 begin(sector);
 char original[4096];memset(original,'Z',sizeof(original));
 if(!operation)create("/a","NEW",3);
 create("/b",original,sizeof(original));
 MUST(c->unmount(s));
 pid_t pid=fork();
 if(pid<0)exit(3);
 if(pid==0){
    MUST(c->mount(&h,&s,&vi));
    m.crash_flush=m.flushes+stop;
    if(operation)c->remove(s,"/b");else c->rename(s,"/a","/b");
    _exit(87);
 }
 int ws=0;if(waitpid(pid,&ws,0)!=pid||!WIFEXITED(ws)||WEXITSTATUS(ws)!=86)exit(4);
 uint16_t state=0;
 if(pread(m.fd,&state,sizeof(state),1024+58)!=2)exit(4);
 int ro_rc=c->mount(&ro,&s,&vi);
 printf("sector=%u op=%s interrupted_after_fsync=%u state=%u ROmount=%d",sector,operation?"remove":"rename",stop,state,ro_rc);
 EXPECT(stop==last ? (state==1 && !ro_rc) : (state==2 && ro_rc==IFS_FS_ACCESS));
 if(ro_rc==0){
    EXPECT(size("/a")==-1 && size("/b")== (operation ? -1 : 3));
    uint64_t e=1;MUST(vol->check(s,0,&e));
    EXPECT(!e);
    printf(" src=%"PRId64" dst=%"PRId64" errors=%"PRIu64,size("/a"),size("/b"),e);
    MUST(c->unmount(s));
 }
 puts("");MUST(close(m.fd));
}
static uint64_t reads,dirreads;
static int counted_read(void *ctx,uint64_t off,void *p,uint32_t n){
 reads++;if(off>=68*4096)dirreads++;
 return read_at(ctx,off,p,n);
}
static void directory_case(unsigned sector){
 begin(sector);unsigned previous=0;
 for(unsigned entries=128;entries<=512;entries*=2){
    char path[256],name[256];
    for(unsigned i=previous;i<entries;i++){
       snprintf(path,sizeof(path),"/%0120u",i);create(path,NULL,0);
    }
    previous=entries;
    MUST(c->unmount(s));ro.read_at=counted_read;MUST(c->mount(&ro,&s,&vi));
    void *dir=NULL;MUST(handles->open_dir(s,"/",&dir));
    reads=dirreads=0;unsigned seen=0;
    IfsFsEntryV2 e={.structure_bytes=sizeof(e),.name=name,.name_capacity=sizeof(name)};
    int rc;
    while((rc=handles->next_dir(s,dir,&e))==IFS_FS_OK){
       if(e.name_bytes!=120||strtoul(name,NULL,10)!=seen)exit(4);
       ++seen;
    }
    if(rc!=IFS_FS_END||seen!=entries)exit(4);
    uint64_t all=reads,dr=dirreads;
    int64_t bytes=size("/");
    printf("sector=%u entries=%u dir_bytes=%"PRId64" calls=%"PRIu64" dir_or_indirect_sector_reads=%"PRIu64"\n",sector,entries,bytes,all,dr);
    EXPECT(all<10*entries);
    MUST(handles->close_dir(s,dir));MUST(c->unmount(s));MUST(c->mount(&h,&s,&vi));
 }
 finish();
}
static void geometry(const IfsFsModuleApiV2 *api){
 const IfsPartitionModuleV2 *pm=ifs_fs_partition_v2(api);if(!pm)exit(3);
 for(unsigned sector=512;sector<=4096;sector*=8){
   begin(sector);MUST(c->unmount(s));
   unsigned mis=0;
   for(unsigned extra=0;extra<=71;extra++){
     IfsPartitionV2 slot={0,(32768ull+extra)*4096,"DATA"};
     int planned=pm->plan_partition(api,256ull*1024*1024,sector,0,&slot);
     h.volume_bytes=m.bytes=slot.bytes;
     MUST(ftruncate(m.fd,(off_t)m.bytes));
     unsigned before=m.writes;
     int formatted=vol->format(&h,2,"HAL",0);
     if(planned || formatted)mis++;
     if(extra<=1||extra>=69)printf("sector=%u blocks=%u plan=%d offset=%"PRIu64" format=%d writes=%u\n",sector,32768u+extra,planned,slot.offset,formatted,m.writes-before);
   }
   printf("sector=%u planner-mismatches=%u of 72 candidate sizes\n",sector,mis);
   EXPECT(!mis);
   MUST(close(m.fd));
 }
 directory_case(4096);
}

int main(int argc,char **argv){
 const IfsFsModuleApiV2 *api=infiltrator_filesystem_api_v2();
 if(!ifs_fs_api_v2_valid(api,"ext2"))exit(3);
 c=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_CORE);vol=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_VOLUME);
 handles=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_HANDLES);md=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_METADATA);
 if(argc>2 || (argc==2 && strcmp(argv[1],"--observe")))return 1;
 geometry(api);
 for(unsigned sector=512;sector<=4096;sector*=8){
   for(int action=0;action<3;action++){
      unsigned last=opfailure(sector,action,0);
      if(last>128)return 3;
      for(unsigned at=1;at<=last;at++){
         opfailure(sector,action,at);
         if(action!=2)stop_at(sector,action,at,last);
      }
   }
   symlink_test(sector);size_test(sector);lifetime(sector);
   outstanding=0;
 }
 printf("Behavioural expectation failures = %u\n",defects);
 return argc==1 && defects!=0;
}
