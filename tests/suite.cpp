// SPDX-License-Identifier: GPL-3.0-or-later
#include "format.hpp"
#include "objects.hpp"
#include "maintenance.hpp"
#include "linux.hpp"
#include "exchange.hpp"
struct Case { const char *id,*group,*source,*purpose; void (*run)(); };
static const Case suite[]={
    {"F01","layout","super.c","Hand-assembled media, six revision and block-size pairs",handmade},
    {"F02","layout","super.c","Superblock, inode sizes and direct boundary through 64 KiB",geometry},
    {"F03","layout","super.c","Backup groups, reserved GDT, META_BG and resize across group 32",backups},
    {"F04","layout","super.c","Feature and geometry admission without writes",admission},
    {"F05","layout","inode.c","Twelve direct pointers and all indirect depths, EOF and zero fill",sparse},
    {"F06","layout","inode.c","Explicit rev 0 promotion, LARGE_FILE and backup consistency",promote},
    {"F07","layout","issue #7","FAT32 reformat, preserved boot code and failed publication",reformatBoot},
    {"N01","objects","dir.c","Names, case, dot links, record variants and parent link counts",names},
    {"N02","objects","namei.c","Fast and long symlinks, extended attributes, loops and open",links},
    {"N03","objects","inode.c","Character and block numbers, FIFO and socket",special},
    {"N04","objects","namei.c","Last unlink with two opens, reuse and busy unmount",handles},
    {"N05","objects","dir.c","Enumerate 512 distinct names over indirect directory blocks",directoryStream},
    {"M01","objects","ialloc.c","High IDs, overflow IDs, umask, setgid and BSD inheritance",credentials},
    {"M02","objects","inode.c","Signed times, strict atime, noatime and granularity",times},
    {"M03","objects","ioctl.c","Type masks, inheritance, immutable and append behaviour",flags},
    {"M04","objects","xattr.c","EA records, sharing, copy on write and namespace isolation",attributes},
    {"M05","objects","acl.c","Access and default ACLs, named users, mask, chmod and equivalence",acl},
    {"R01","recovery","e2fsck/pass1-5","Repair single-owner faults, links, counts, dotdot and orphan",damage},
    {"R02","recovery","e2fsck/pass1b","Refuse conflicting ownership, invalid records and overlaps",ambiguous},
    {"R03","recovery","super.c","Alternate superblocks, explicit restore and exact rollback",alternate},
    {"A01","recovery","balloc.c","Inode exhaustion, reserve UID and GID",capacity},
    {"P01","integration","host policy","Relocation retry with holes, trim and ownership",placement},
    {"P02","integration","host policy","Every observed I/O and allocation fault plus durable stops",transactional},
    {"P03","integration","host policy","Cancellation and failed rollback",interrupted},
    {"P04","integration","host policy","Two sector sizes, GPT and 144 planned format sizes",partitions},
    {"S01","lifecycle","super.c","Writable mount count, mount time and clean state while live",lifecycle},
    {"S02","controls","xattr.c","Enumerate extended attribute keys",enumeration},
    {"S03","controls","ioctl.c","Get and persist inode generation",generation},
    {"S04","controls","ioctl.c","Set, clamp and disable a reservation window",reservations},
    {"M06","controls","ioctl.c","Linux flag masks, ownership, change time and inode protection",nativeFlags},
    {"S05","lifecycle","super.c","Mount rollback, retry, overflow and pre-existing error states",mountTransitions},
    {"S06","controls","super.c","Native statfs, minixdf, bsddf, resuid and resgid",accounting},
    {"A02","objects","ialloc.c","Orlov, topdir, oldalloc and non-directory group probing",groupSelection},
    {"A03","controls","balloc.c","Reserved windows cannot strand free blocks",lastBlocks},
};
int main(int argc,char **argv) try {
    if(argc==2 && string(argv[1])=="--list") {
        for(auto &c:suite)std::cout<<c.id<<"\t"<<c.group<<"\t"<<c.source<<"\t"<<c.purpose<<"\n";
        return 0;
    }
    if(argc<2)fail("usage: suite EXT2.so [group or case] or suite --list");
    Module driver(argv[1]);mod=&driver;
    string select=argc>2?argv[2]:"all";
    if(select=="image")return exchange(argc,argv);
    U pass=0,bad=0,missing=0;std::set<string> ids;
    for(auto &c:suite) {
        NEED(ids.insert(c.id).second);
        if(select!="all" && select!=c.id && select!=c.group)continue;
        try {
            c.run();
            std::cout<<"PASS "<<c.id<<" "<<c.purpose<<std::endl;pass++;
        } catch(const Unbound &e) {
            std::cerr<<"UNBOUND "<<c.id<<" "<<e.what<<std::endl;missing++;
        } catch(const std::exception &e) {
            std::cerr<<"FAIL "<<c.id<<" "<<c.purpose<<" | "<<e.what()<<std::endl;bad++;
        }
    }
    NEED(pass+bad+missing);
    std::cout<<"SUMMARY "<<select<<" passed="<<pass<<" failed="<<bad<<" unbound="<<missing<<"\n";
    return bad?1:missing?3:0;
} catch(const std::exception &e) {std::cerr<<"HARNESS "<<e.what()<<"\n";return 2;}
