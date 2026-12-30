# EXT2 conformance laboratory

The starting points are the [March 1993 implementation](../reference/linux-0.99.7/fs/ext2), [native Linux EXT2](../reference/linux-2.6.32/fs/ext2), [period utilities](../reference/e2fsprogs-1.41.12) and [implementation handbook](../docs/EXT2-TECHNICAL-REFERENCE.md). The C++ driver is the subject under test. Common V2 is the connection to that subject. Nothing in this directory is required to compile, load or install the driver.

## Running the laboratory

Run from the repository root. Every command below runs independently after checkout. No test writes to a physical disk.

| Command | What it runs | Additional requirements |
| --- | --- | --- |
| `make reference` | Verify the 76 archived files and the provider and release manifests | sha256sum |
| `make handbook` | Validate the printed specimen, file size ceilings, 18 directory hash pairs and identical PDFs | Python 3, C compiler, archived sources |
| `make early` | E01 builds an 8 MiB image from the Linux 0.99.7 header, modifies it, checks the pre-0.2b boundary | GCC i386 object generation, objcopy, optionally e2fsck |
| `make test` | All 28 registered cases including Linux lifecycle and control requirements | C++20 hosted compiler, system dynamic loader |
| `make check` | 24 registered layout, object, recovery and project integration cases only | Same runner as the strict suite |
| `make exchange` | Six hand-built images, 21 driver geometries, 12 native geometries, bad blocks, boot inode and three HTree hashes | e2fsprogs and standard Linux shell utilities |
| `make wide-defaults` | Independent checker on twelve 8 to 64 KiB default layouts | e2fsprogs |
| `make linux` | Two native kernel boots, both media origins, ten devices and a deliberate repair | QEMU x86, cpio, gzip, gcc, dpkg-deb, e2fsprogs, pinned guest packages |
| `bash tests/integration/sanitized.sh` | Hosted address, leak and undefined behaviour instrumentation | C++ compiler with sanitizer runtimes |

CMake with BUILD_TESTING enabled registers the six runner groups, plus both independent exchanges if e2fsck is on PATH. The [hosted workflow](../.github/workflows/ext2-cxx20.yml) also executes the i386 layout check, guest, BOOT consumer, UEFI handoff, separate package builds and instrumented tests. The independent jobs run even when strict parity fails. The workflow grants read-only repository access and makes no releases.

### Select a case or a different module

```sh
make build/ext2-spec build/EXT2.so
build/ext2-spec --list
build/ext2-spec build/EXT2.so F05
build/ext2-spec build/EXT2.so lifecycle
build/ext2-spec build/EXT2.so controls
```

The runner loads an explicitly supplied module path. The list is tab-separated and records identifier, group, source and intent. A module built elsewhere can be tested by substituting its path. Exit code 0 means every selected case passed, 1 means a behavioural mismatch, 2 means the harness or selection failed and 3 means at least one unbound operation with no other failure. A failed make recipe has Make's own exit status. CI treats any nonzero status as failure. There are no expected-failure inversions.

### Interpreting the current failures

| Case | Real Linux observation | 1.0.34 observation |
| --- | --- | --- |
| S01 | Clean input changes to dirty during writable mount. Count rises and mount time changes | Both revisions retain count 5, the old time and a valid bit of 1 |
| S02 | listxattr discovers user.first and user.second | Only keyed access is exposed |
| S03 | A changed generation survives close and is stored at inode +100 | No generation getter and setter |
| S04 | Window goals 32, 8192 and 0 read back as 32, 1027 and 0 | No per-file window controls |
| Wide defaults | e2fsck accepts the explicit G = 8192 profiles | All twelve default G = 65536 images rejected by e2fsck 1.47.0 |

E01 is a compiler and image test. Only Linux 2.6.32-5-amd64 boots in the historical virtual machine. The wide-block checks use independent utilities and lie outside the guest's 4 KiB page limit. These are different kinds of evidence.

S02 to S04 exercise related available operations before reporting an unbound action. The Linux probe issues the real system calls, changes and restores inode flags and checks a named-user ACL through both Linux and the module. The small NativeActions record in [linux.hpp](linux.hpp) is a test adapter with no invented ABI. When a real binding exists, supply it here. The executable postconditions then require exact names, persistence and clamping. Do not use direct image edits to impersonate application-visible controls.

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
