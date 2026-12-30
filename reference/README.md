# Offline primary sources

This is an archive for reading alongside the [EXT2 implementation handbook](../docs/EXT2-TECHNICAL-REFERENCE.md). The production build never reads, compiles, links or installs this archive. The optional early-layout test uses the original i386 header to emit a disposable image. The handbook test compiles the period directory hashing routine in a temporary directory to check its printed vectors. They are independent works with their own notices and licences. Keep those notices with any copies.

| Source | Exact upstream commit | What is included |
| --- | --- | --- |
| [Linux 0.99.7](https://github.com/tbodt/linux-history/tree/f65d0bc9c2463a61d13856e722de507b659c7c14) | `f65d0bc9c2463a61d13856e722de507b659c7c14` | Release-history mirror of [EXT2 0.2c](linux-0.99.7/fs/ext2) dated 6 March 1993, three original [headers](linux-0.99.7/include/linux) and [COPYING](linux-0.99.7/COPYING). GPL version 2. |
| [Linux v2.6.32](https://github.com/torvalds/linux/tree/22763c5cf3690a681551162c15d34d935308c8d7) | `22763c5cf3690a681551162c15d34d935308c8d7` | Complete [fs/ext2](linux-2.6.32/fs/ext2) directory, original [documentation](linux-2.6.32/Documentation/filesystems/ext2.txt), selected headers and [COPYING](linux-2.6.32/COPYING). Linux is distributed here under GPL version 2. |
| [e2fsprogs v1.41.12](https://github.com/tytso/e2fsprogs/tree/b846122a1210a4f55cf55625afd8e0059341d9c4) | `b846122a1210a4f55cf55625afd8e0059341d9c4` | Selected formatter, layout, attribute, hash, checker, index rebuild, resize and manual sources. Its [COPYING](e2fsprogs-1.41.12/COPYING) includes GPL v2 and GNU Library GPL v2 for lib/ext2fs. Individual file notices remain in force. |

Each source file is byte-identical to its upstream Git blob. Verify offline from the repository root with `sha256sum -c reference/SOURCES.sha256`. The paths below the version directories preserve the original tree. The archive includes no complete kernel build environment, VM images or executable utilities.

## Reading order

1. Start with the [superblock and inode definitions](linux-2.6.32/include/linux/ext2_fs.h) and [mount implementation](linux-2.6.32/fs/ext2/super.c). Inspect [inode mapping](linux-2.6.32/fs/ext2/inode.c), [directory operations](linux-2.6.32/fs/ext2/dir.c), [namespace](linux-2.6.32/fs/ext2/namei.c), [attributes](linux-2.6.32/fs/ext2/xattr.c) and [controls](linux-2.6.32/fs/ext2/ioctl.c).
2. Compare [format planning](e2fsprogs-1.41.12/lib/ext2fs/initialize.c), [making a filesystem](e2fsprogs-1.41.12/misc/mke2fs.c), [directory hashing](e2fsprogs-1.41.12/lib/ext2fs/dirhash.c), [index construction](e2fsprogs-1.41.12/e2fsck/rehash.c) and [resize reservations](e2fsprogs-1.41.12/lib/ext2fs/res_gdt.c).
3. Trace [the checker](e2fsprogs-1.41.12/e2fsck) in pass order and the [offline resizer](e2fsprogs-1.41.12/resize/resize2fs.c). Several utility files contain code for newer filesystem families. Filter it by the feature masks in the handbook. A branch in a shared tool is not evidence of a native Linux EXT2 capability.

The handbook explains the algorithms independently. A reimplementation can use the tables, worked examples and test vectors without copying implementation code.
