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
#endif
