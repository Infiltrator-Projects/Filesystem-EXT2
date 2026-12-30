# EXT2 conformance laboratory

The starting points are the [March 1993 implementation](../reference/linux-0.99.7/fs/ext2), [native Linux EXT2](../reference/linux-2.6.32/fs/ext2), [period utilities](../reference/e2fsprogs-1.41.12) and [implementation handbook](../docs/EXT2-TECHNICAL-REFERENCE.md). The C++ driver is the subject under test. Common V2 is the connection to that subject. Nothing in this directory is required to compile, load or install the driver.

## Running the laboratory

Run from the repository root. Every command below runs independently after checkout. No test writes to a physical disk.

| Command | What it runs | Additional requirements |
| --- | --- | --- |
| `make reference` | Verify the 76 archived files and the provider and release manifests | sha256sum |
| `make handbook` | Validate the printed specimen, file size ceilings, 18 directory hash pairs and identical PDFs | Python 3, C compiler, archived sources |
| `make early` | E01 builds an 8 MiB image from the Linux 0.99.7 header, modifies it, checks the pre-0.2b boundary | GCC i386 object generation, objcopy, optionally e2fsck |
| `make test` | All 34 registered cases including Linux lifecycle and control requirements | C++20 hosted compiler, system dynamic loader |
| `make check` | Alias for the complete `make test` run | Same runner as the strict suite |
| `make exchange` | Two FAT32 transitions, six hand-built images, 21 driver geometries, 12 native geometries, bad blocks, boot inode and three HTree hashes | e2fsprogs, util-linux blkid and standard Linux shell utilities |
| `make wide-defaults` | Independent checker on twelve 8 to 64 KiB default layouts | e2fsprogs |
| `make linux` | Two native kernel boots, both media origins, ten devices and a deliberate repair | QEMU x86, cpio, gzip, gcc, dpkg-deb, e2fsprogs, pinned guest packages |
| `bash tests/integration/sanitized.sh` | Hosted address, leak and undefined behaviour instrumentation | C++ compiler with sanitizer runtimes |

CMake with BUILD_TESTING enabled registers the six runner groups, plus both independent exchanges if e2fsck is on PATH. The [hosted workflow](../.github/workflows/ext2-cxx20.yml) also executes the i386 layout check, guest, BOOT consumer, UEFI handoff, separate offline package builds, the full runner on both packaged modules and instrumented tests. The independent jobs run even when strict parity fails. The workflow grants read-only repository access and makes no releases.

### Select a case or a different module

```sh
make build/ext2-spec build/EXT2.so
build/ext2-spec --list
build/ext2-spec build/EXT2.so F05
build/ext2-spec build/EXT2.so lifecycle
build/ext2-spec build/EXT2.so controls
```

The runner loads an explicitly supplied module path. The list is tab-separated and records identifier, group, source and intent. A module built elsewhere can be tested by substituting its path. Exit code 0 means every selected case passed, 1 means a behavioural mismatch, 2 means the harness or selection failed and 3 means at least one unbound operation with no other failure. A failed make recipe has Make's own exit status. CI treats any nonzero status as failure. There are no expected-failure inversions.

### Reformatting a former FAT32 volume

[F07](format.hpp) covers [issue 7](https://github.com/Infiltrator-Projects/Filesystem-EXT2/issues/7) with an independently encoded 64 MB prior volume. Run `build/ext2-spec build/EXT2.so F07`. It exercises both 512-byte and 4,096-byte hosts, an empty bootstrap, a bootstrap with code, records with inconsistent geometry, failed reads, invalid requests, cancellation, partial writes, a failed flush and a lost write that the host reported as successful. Every byte of the 1,024-byte prefix is compared. A failed verification must leave the primary EXT2 magic absent.

Run `make exchange` for independent identification. It first requires the previous image to identify as vfat. After formatting, an unfiltered `blkid -p` must return ext2, the label TEST_EXT2 and no phantom partition table on the empty bootstrap. The image must also pass `e2fsck -fn`. A forced filesystem type can hide the original failure. A nonempty FAT32 bootstrap retains its 55 AA trailer. In that case blkid can also report PTTYPE=dos, but it must identify the filesystem as ext2 with its new label.

For a cross-provider comparison, use fresh 2 GB sparse files. Leave a blank control and format the other images through FAT32 0.1.33 (revision `534d8c2077850410fb217b3806182b1afc81fe58`), variant 32, at each sector size. Use partition-relative callbacks and 65,536-byte maximum transfers. Reformat fresh copies of all three images through EXT2 variant 2, flags zero, label TEST_EXT2, with each host sector size. Flush and reopen read-only for probe, mount, check and unmount. Compare the prefix, automatic identification and checker results for all six transitions. The FAT32 provider is only needed for this optional comparison.

### Regression matrix

Use the [original result](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52709856806) and [first fixed result](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52721178954) as dated comparisons. The [placement and accounting run](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52722060918) adds A02, A03 and S06. Select the run for the exact commit under review for current evidence.

| Case | Baseline 1.0.34 | Acceptance condition |
| --- | --- | --- |
| S01 | Both revisions retained count 5, old time and a valid bit of 1 | Count 6, fresh time and states 1, 0, 0, 1 around mount, write and close |
| S02 | Only keyed access | Discover full names in inode and external records, filter by namespace and preserve short buffers |
| S03 | No generation control | Guest writes 0x13579bdf, provider reads and changes it, guest reads back 0x2468ace0 |
| S04 | No reservation control | Goals 32, 8192, 0 yield 32, 1027, 0. Interleaved files keep disjoint contiguous runs |
| Wide defaults | All twelve G = 65536 images rejected | e2fsck accepts all twelve G = 65528 images and the separate G = 8192 profiles |

M06 checks GETFLAGS and SETFLAGS masks, owner checks, protected flags, change time and read-only mounts. S05 checks mount-count wrap, previous error bits, failed writes and flushes, exact restoration and retry. S06 checks the Linux block and inode counters, reserve subtraction, mount-only UID and GID overrides and both reporting policies. A02 checks group choice, directory debt and exhaustion. A03 leaves nine free blocks and proves one writer can consume unused space inside another writer's window.

The [native operations](../include/ext2_native.h) are accessed through the same module export as other clients. Missing callbacks produce UNBOUND and a nonzero exit. The guest invokes real system calls. It checks inode flags, a named-user ACL, both allocation and reporting policies, and returned attributes, generation and flags. Raw sectors provide an independent check on the application-visible result.

E01 compiles a 1993 image using i386 structures. Only Linux 2.6.32-5-amd64 boots in the historical virtual machine. The wide-block checks use independent utilities and lie outside the guest's 4 KiB page limit.

## How the cases obtain their answers

- [image.hpp](image.hpp) constructs media from integers and byte strings and checks maps, descriptors, inodes and indirect blocks. It includes no implementation header.
- [subject.hpp](subject.hpp) connects the public callbacks to bounded memory-backed sectors with reproducible clocks, allocation accounting, snapshots, partial failures and cancellation.
- [format.hpp](format.hpp), [objects.hpp](objects.hpp) and [maintenance.hpp](maintenance.hpp) exercise the disk rules, namespace and repair. The P group covers project-specific host guarantees. It is distinct from original Linux format requirements.
- [early.c](linux/early.c) takes typed data from the unedited i386 header. Its declared superblock has eight extra padding bytes. The test emits exactly one block as the original driver did.
- [observe.c](linux/observe.c) measures a native mount through the raw device and performs actual x86-64 system calls in the guest. [init](linux/init) runs these checks, creates native filesystems, verifies exchanged content and invokes the period checker.
- [independent.sh](independent.sh) builds media outside the driver and inspects the driver's output outside it. [exchange.hpp](exchange.hpp) writes only to fresh destination files. The regular exchange and the default-width scan are separately reported.

## Replaying the guest offline

The [guest manifest](linux/squeeze.lock) records package name, Debian archive path and SHA-256. A populated cache holds the basename of each path. Use an absolute cache directory with `SQUEEZE_CACHE=/absolute/cache make linux`. The launcher verifies each package before extraction. A cache miss in this mode is a hard error. If no cache is selected the optional test downloads from archive.debian.org. No binary guest packages are part of the repository. BOOT and firmware tests have separate upstream inputs pinned or selected in their scripts and workflow.

| Devices | Initial producer and geometry |
| --- | --- |
| a, b | Provider then guest, revision 0 and 1 KiB |
| c, d | Provider then guest, revision 1 and 2 KiB |
| e, f | Provider then guest, revision 1 and 4 KiB |
| g, i | Provider then guest, reserved descriptors at 1 KiB |
| h, j | Provider then guest, META_BG at 1 KiB |

The final four devices grow from 24 to 36 groups. The guest checks the returned data on all ten and repairs a deliberately damaged aggregate on e. Modern e2fsck separately checks the images. None of these tests establishes behaviour on every kernel, on physical vintage hardware, in every VFS configuration or at every possible power-loss point.
