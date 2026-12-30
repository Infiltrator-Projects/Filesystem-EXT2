/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef IFS_EXT2_FORMAT_OPTIONS_H
#define IFS_EXT2_FORMAT_OPTIONS_H
#include <stdint.h>
/* Supply as Common V2 host options for "ext2". No part of this structure
 * is written to media. Revision zero has no UUID, label or feature words. */
typedef struct {
    uint32_t revision, block_bytes, inode_bytes, inodes_per_group;
    uint32_t sparse_super, file_types, large_files, extended_attributes;
} IfsExt2FormatOptions;

/* Optional extended request. Use sizeof(IfsExt2LayoutOptions) for this form.
 * Zero blocks_per_group lets the planner choose the native group width.
 * The resize inode and distributed descriptor layouts are mutually exclusive. */
typedef struct {
    IfsExt2FormatOptions format;
    uint32_t blocks_per_group;
    uint32_t meta_bg;
    uint32_t reserved_gdt_blocks;
    uint32_t directory_index;
    uint32_t reserved_blocks;
    uint16_t reserved_uid, reserved_gid;
} IfsExt2LayoutOptions;

/* Mount policy affects this exclusive session only. The host authorises
 * ordinary operations. These fields supply creator identity and allocation
 * policy, never a permission or credential bypass. */
#define IFS_EXT2_NOATIME        0x01u
#define IFS_EXT2_NODIRATIME     0x02u
#define IFS_EXT2_STRICTATIME    0x04u
#define IFS_EXT2_GRPID          0x08u
#define IFS_EXT2_UPGRADE_REV0   0x10u
#define IFS_EXT2_RECONNECT      0x20u
#define IFS_EXT2_RESTORE_PRIMARY 0x40u
#define IFS_EXT2_NO_UID32       0x80u
#define IFS_EXT2_SYSVGROUPS    0x100u
#define IFS_EXT2_NO_RESERVATION 0x200u
#define IFS_EXT2_NO_USER_XATTR  0x400u
#define IFS_EXT2_NO_ACL         0x800u
#define IFS_EXT2_OLDALLOC       0x1000u
#define IFS_EXT2_MINIX_DF       0x2000u
#define IFS_EXT2_RESUID         0x4000u
#define IFS_EXT2_RESGID         0x8000u
/* Select the superblock defaults for user_xattr and acl. Without this flag
 * both are available unless explicitly switched off above. */
#define IFS_EXT2_DISK_DEFAULTS  0x10000u
typedef struct {
    uint32_t flags;
    uint32_t uid, gid;
    uint32_t umask;
    /* Explicit backup superblock, in Linux sb= units of 1024 bytes.
     * Zero selects the primary. Restoration requires the separate flag. */
    uint32_t superblock_1k;
} IfsExt2MountOptions;

/* Optional resuid and resgid overrides, selected separately in base.flags.
 * The shorter mount record remains valid when neither override is requested. */
typedef struct {
    IfsExt2MountOptions base;
    uint32_t reserved_uid, reserved_gid;
} IfsExt2LinuxMountOptions;
#endif
