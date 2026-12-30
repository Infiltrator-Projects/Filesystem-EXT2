// SPDX-License-Identifier: GPL-2.0-only
// Generate data using original 1993 i386 declarations, without linking any
// kernel, library or driver code. Extract .media directly with objcopy.
struct inode;
struct file;
struct buffer_head;
struct super_block;
struct statfs;
#include <linux/ext2_fs.h>
#define AT(t,m,n) _Static_assert(__builtin_offsetof(struct t,m)==n,#t "." #m)
_Static_assert(sizeof(unsigned long)==4,"use the original i386 model");
_Static_assert(sizeof(struct ext2_old_group_desc)==16,"pre-0.2b");
_Static_assert(sizeof(struct ext2_group_desc)==32,"0.2c");
_Static_assert(sizeof(struct ext2_inode)==128,"inode");
_Static_assert(sizeof(struct ext2_super_block)==1032,"0.2c declared two extra padding words");
_Static_assert(EXT2_DIR_REC_LEN(5)==16,"name alignment");
AT(ext2_super_block,s_magic,56);
AT(ext2_super_block,s_valid,58);
AT(ext2_inode,i_version,100);
AT(ext2_inode,i_frag,114);
AT(ext2_dir_entry,name,8);
struct medium {
    unsigned char boot[1024];
    unsigned char super_area[1024];
    struct ext2_group_desc table[32];
    unsigned char blocks[1024],inodes[1024];
    struct ext2_inode record[128];
    unsigned char root[1024],data[1024];
};
AT(medium,root,21504);
#define I(ino) [(ino)-1]
#define TIMES .i_atime=731376000,.i_ctime=731376000,.i_mtime=731376000
// inode.c reads and copies one BLOCK_SIZE. The declared padding is longer.
const struct ext2_super_block header __attribute__((section(".header"))) = {
        .s_inodes_count=128,.s_blocks_count=8192,.s_free_blocks_count=8169,
        .s_free_inodes_count=117,.s_first_data_block=1,.s_blocks_per_group=8192,
        .s_frags_per_group=8192,.s_inodes_per_group=128,.s_magic=EXT2_SUPER_MAGIC,.s_valid=1};
const struct medium disk __attribute__((section(".media"))) = {
    .table={{.bg_block_bitmap=3,.bg_inode_bitmap=4,.bg_inode_table=5,
        .bg_free_blocks_count=8169,.bg_free_inodes_count=117,.bg_used_dirs_count=1}},
    .blocks={255,255,63,[1023]=128},
    .inodes={255,7,[16 ... 1023]=255},
    .record={
        I(EXT2_ROOT_INO)={.i_mode=040755,.i_size=1024,TIMES,.i_links_count=2,.i_blocks=2,.i_block={21}},
        I(EXT2_FIRST_INO)={.i_mode=0100644,.i_size=6,TIMES,.i_links_count=1,.i_blocks=2,.i_block={22}},
    },
    .root={EXT2_ROOT_INO,0,0,0,12,0,1,0,'.',[12]=EXT2_ROOT_INO,0,0,0,12,0,2,0,'.','.',
           [24]=EXT2_FIRST_INO,0,0,0,232,3,5,0,'h','e','l','l','o'},
    .data="ext2!\n"
};
