// SPDX-License-Identifier: GPL-3.0-or-later
// Linux x86-64. A static specimen for an old initramfs, with no libc ABI.
typedef unsigned int u32;
static long call(long nr,long a,long b,long c,long d,long e){
    register long arg4 asm("r10")=d, arg5 asm("r8")=e;
    asm volatile("syscall":"+a"(nr):"D"(a),"S"(b),"d"(c),"r"(arg4),"r"(arg5):"memory","rcx","r11");
    return nr;
}
#define SAY(msg) call(1,1,(long)msg,sizeof(msg)-1,0,0)
#define REQUIRE(test) do{if(!(test)){SAY("FAIL Linux " #test "\n");return 1;}}while(0)
static long ctl(long f,long op,u32 *v){return call(16,f,op,(long)v,0,0);}
static int controls(int returned){
    const char *file="/mnt/linux-control";
    long f=call(2,(long)file,returned?0:66,0644,0,0);
    if(returned){
        u32 gen=0;
        REQUIRE(f>=0 && !ctl(f,0x80087601,&gen) && gen==0x2468ace0);
        SAY("LINUX S03 returned generation=0x2468ace0\n");
        u32 flags=0;
        REQUIRE(!ctl(f,0x80086601,&flags) && (flags&0xc0)==0xc0);
        SAY("LINUX M03 returned NODUMP and NOATIME\n");
    }else{
        REQUIRE(f>=0 && call(1,f,(long)"x",1,0,0)==1);
        REQUIRE(!call(188,(long)file,(long)"user.first",(long)"a",1,0));
        REQUIRE(!call(188,(long)file,(long)"user.second",(long)"b",1,0));
    }
    char list[128]={0};
    long n=call(194,(long)file,(long)list,sizeof list,0,0);
    REQUIRE(n==call(194,(long)file,0,0,0,0) && n>0 && n<=128);
    int found=0;
    for(long i=0;i<n;){
        const char *key=list+i;
        while(i<n && list[i])i++;
        REQUIRE(i<n);i++;
        for(int j=0;j<2;j++){
            const char *k=j?"user.second":"user.first";
            int p=0;
            while(k[p] && k[p]==key[p])p++;
            if(!k[p] && !key[p])found|=1<<j;
        }
    }
    REQUIRE(found==3);SAY("LINUX S02 listed both xattrs\n");
    if(returned){REQUIRE(!call(3,f,0,0,0,0));return 0;}
    u32 value=0;
    REQUIRE(!ctl(f,0x80086601,&value));
    const u32 initial=value;
    value|=0xc0;
    REQUIRE(!ctl(f,0x40086602,&value));
    value=0;
    REQUIRE(!ctl(f,0x80086601,&value) && (value&0xc0)==0xc0);
    value=initial;REQUIRE(!ctl(f,0x40086602,&value));
    SAY("LINUX M03 NODUMP and NOATIME set, read and restored\n");
    // Linux userspace ACL v2 has full entries. The on-disk value uses v1.
    const u32 acl[]={2,0x00060001,~0u,0x00040002,42,0x00040004,~0u,
                     0x00040010,~0u,0x00000020,~0u};
    const char *key="system.posix_acl_access";
    REQUIRE(!call(188,(long)file,(long)key,(long)acl,sizeof acl,0));
    u32 saved[11]={0};
    REQUIRE(call(191,(long)file,(long)key,(long)saved,sizeof saved,0)==sizeof acl);
    for(int i=0;i<11;i++)REQUIRE(saved[i]==acl[i]);
    SAY("LINUX M05 ACL named uid 42, access mask 4\n");
    value=0x13579bdf;
    REQUIRE(!ctl(f,0x40087602,&value));value=0;
    REQUIRE(!ctl(f,0x80087601,&value) && value==0x13579bdf);
    SAY("LINUX S03 generation=0x13579bdf\n");
    const u32 sizes[]={32,8192,0};
    for(int j=0;j<3;j++){
        value=sizes[j];REQUIRE(!ctl(f,0x40086606,&value));value=123;
        REQUIRE(!ctl(f,0x80086605,&value) && value==(j==1?1027:sizes[j]));
    }
    SAY("LINUX S04 window=32,1027,0\n");
    REQUIRE(!call(3,f,0,0,0,0));return 0;
}
static u32 word(const unsigned char *p){
    return (u32)p[0]|((u32)p[1]<<8)|((u32)p[2]<<16)|((u32)p[3]<<24);
}
static int allocation(const unsigned char *b,int legacy){
    // Two classic 32 MiB revision-0 volumes mounted with different policies.
    unsigned long fs[32]={0},st[32]={0};
    u32 blocks=word(b+4),ipg=word(b+40);
    REQUIRE(blocks==32768 && word(b+32)==8192 && word(b+24)==0 && ipg);
    REQUIRE(!call(137,(long)"/mnt",(long)fs,0,0,0));
    REQUIRE(fs[0]==0xef53 && fs[1]==1024 && fs[8]==255);
    // Four groups, each with a superblock, one descriptor, two bitmaps
    // and ipg/8 inode table blocks. One block precedes group zero.
    u32 overhead=1+4*(4+ipg/8);
    REQUIRE(fs[2]==blocks-(legacy?overhead:0));
    REQUIRE(fs[3]==word(b+12) && fs[4]==fs[3]-word(b+8));
    REQUIRE(fs[5]==word(b) && fs[6]==word(b+16));
    const char *name="/mnt/allocation";
    REQUIRE(!call(83,(long)name,0755,0,0,0) && !call(4,(long)name,(long)st,0,0,0));
    unsigned long group=(st[1]-1)/ipg;
    REQUIRE(group>0 && group<4 && (!legacy || group==1));
    if(legacy)SAY("LINUX A02 oldalloc and S06 bsddf\n");
    else SAY("LINUX A02 Orlov and S06 minixdf\n");
    return 0;
}
static int sample(const char *dev,char phase){
    long fd=call(2,(long)dev,0,0,0,0);
    unsigned char b[1024];
    REQUIRE(fd>=0 && call(8,fd,1024,0,0,0)==1024 && call(0,fd,(long)b,1024,0,0)==1024);
    int count=b[52]+256*b[53],valid=b[58]&1;
    u32 mount=(u32)b[44]+((u32)b[45]<<8)+((u32)b[46]<<16)+((u32)b[47]<<24);
    REQUIRE(b[56]==83 && b[57]==239);
    if(phase=='l' || phase=='p')return allocation(b,phase=='l');
    if(phase=='b'){
        REQUIRE(count==0 && valid && !mount);
    }else{
        REQUIRE(count==1 && valid==(phase=='c') && mount>0);
        if(phase=='c')SAY("LINUX S01 mount count advanced, time set, valid=1/0/0/1\n");
    }
    return 0;
}
__attribute__((used)) static long check(long *stack){
    return *stack==3?sample((char*)stack[2],*(char*)stack[3]):controls(*stack==2);
}
asm(".global _start\n_start:\nmov %rsp,%rdi\ncall check\nmov %rax,%rdi\nmov $60,%rax\nsyscall\n");
