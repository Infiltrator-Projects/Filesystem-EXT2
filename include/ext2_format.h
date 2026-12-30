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
#endif
