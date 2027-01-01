# Filesystem-EXT2

**COMPLETE · Linux EXT2 revisions 0 and 1 · [v1.0.36](https://github.com/Infiltrator-Projects/Filesystem-EXT2/releases/tag/v1.0.36) · 31 December 2026**

Version 1.0.36 fixes [automatic detection after reformatting FAT32](https://github.com/Infiltrator-Projects/Filesystem-EXT2/issues/7). The [34-case suite](tests/README.md) includes boot data preservation and failed writes. See [qualification and limits](#6-qualification-and-limitations) for the tested platforms and block sizes.

## Mandatory original operating-system compatibility

Every change must preserve the original filesystem behaviour and meet the following compatibility requirements.

- The authoritative target is the original on-disk format and the original operating system(s) for each supported historical version and variant. Use original specifications, manuals, reference implementations and observed original-system behaviour; a modern driver or utility is an independent oracle, not a substitute for the original system.
- Media created or modified by the Common V2 provider must be recognised and usable by the original system, and original-system media must be usable by the provider. Verify bidirectional creation, reading, writing, modification, remounting and native checking/repair wherever applicable. For non-file formats, apply the equivalent native lifecycle and semantics.
- Preserve native signatures, structures, allocation rules, metadata, names, limits, feature flags, ordering, recovery semantics and variant boundaries. Implement every applicable original feature; do not invent unsupported features or silently substitute another format. Default to the original-compatible profile; later legitimate native variants must be explicitly selected where necessary.
- Better algorithms, caching, memory management, indexing, allocation and defragmentation are encouraged only when their externally observable behaviour and resulting media remain fully compatible. No private on-disk journals, reserved-field markers, proprietary extensions or modernised format semantics. Do not consume reserved space contrary to original rules.
- The production implementation remains the canonical Common V2 shared object; no kernel VFS/FUSE, external formatter or alternate production engine may substitute for it. External implementations may be used as independent test oracles only.
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, geometry, exact source revision, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


## 1. Purpose and format scope

Filesystem-EXT2 implements the second extended filesystem for InfiltratorOS. The reference and tests distinguish the early Linux 0.99.7 layout, original revision 0, dynamic revision 1 and native Linux 2.6.32 behaviour.

- **[Linux EXT2 implementation handbook](docs/EXT2-TECHNICAL-REFERENCE.md)** covers 45 chapters, from the block maps and inode fields to allocation, recovery, resizing and verification. [Open the illustrated PDF](docs/EXT2.pdf).
- **[Build an 8 MiB volume from first principles](docs/EXT2-TECHNICAL-REFERENCE.md#31-a-volume-in-22-blocks)** and check it against the [independent image constructor](tests/image.hpp).
- **[Offline original sources](reference/README.md)** preserve the Linux drivers and selected e2fsprogs routines with their licences and exact provenance.
- **[EXT2 conformance laboratory](tests/README.md)** lists the tests, operating-system evidence and scope of verification.

## 2. On-disk architecture and invariants

Superblock and group descriptors locate inode and block allocation bitmaps and inode tables. File data may use direct and indirect block references; validate range and allocation ownership before mutation.

## 3. Common V2 implementation and capabilities

The production target builds one freestanding C++20 implementation of `EXT2.so`. It exports the existing `infiltrator_filesystem_api_v2` C entry point. The Common V2 host supplies bounded sector I/O, memory, durability and optional services. The historical C implementation and platform adapters remain available as migration records. The installed driver does not link them.

The provider implements core operations, file and directory handles, POSIX metadata, hard and symbolic links, special inodes, extended attributes, ACLs, format profiles, volume maintenance, physical allocation queries and relocation. Format variant 2 keeps the existing 4 KiB Linux revision 1 default. Variant 0 selects 1 KiB revision 0. The [layout and mount options](include/ext2_format.h) select other native geometries, features and Linux policies. Common V2 defines how the host calls the provider. All EXT2 format decisions are local. The driver exposes no snapshots, alternate data streams, extents-based storage or journal.

During an explicit format the provider checks the previous boot record before writing. When it recognises a coherent FAT32 header, it clears the obsolete sectors-per-cluster field. It also clears the boot trailer if the boot payload is empty. Other boot records retain all 1,024 bytes. Probing and mounting never perform this conversion. The [reformat test](tests/README.md#reformatting-a-former-fat32-volume) covers 512-byte and 4,096-byte sectors.

### Native Linux controls

The [EXT2 metadata extension](include/ext2_native.h) preserves the standard metadata prefix. Use `ifs_ext2_native_v2(api)` to discover the extra operations. A host can enumerate extended attributes, read and set Linux inode flags, generations and allocation goals, and query Linux `statfs` counts. The getter returns null on an older provider. The shared Common V2 header and export are unchanged.

[Mount policies](include/ext2_format.h) select Orlov or `oldalloc`, `bsddf` or `minixdf`, reservation windows, reserved identities and the user attribute and ACL namespaces. The [control guide](docs/EXT2-TECHNICAL-REFERENCE.md#43-reading-a-qualification-result) covers discovery, record sizes, units and lifetimes. EXT2 owns the allocation algorithm and disk encoding.

## 4. Integrity, mutation, allocation and recovery

Writable hosts must have exclusive access and durable flushes. The provider checks ownership before publishing a writable mount. On a clean volume it advances the mount count, updates the time and keeps the valid bit clear through sync and writes. Successful unmount restores the saved state. An ambiguous disk can be inspected without changing the superblock. A rename, unlink or file write stages its complete change before issuing writes. Reported I/O errors trigger restoration of the original blocks. When restoration fails the session rejects further I/O. An abrupt stop can still require native checking. EXT2 has no journal.

An explicit repair can restore unambiguous ownership, link counts, allocation maps, directory parent references and summaries. It can reconnect intact files and directory trees under `/lost+found`. A selected backup superblock can be inspected read-only. Restoring the primary requires a separate request. Duplicate block owners stop repair. Resizing supports traditional, reserved descriptor and META_BG layouts and protects live files in the tail of a shrinking volume.

Relocation uses a separate plan and bounded batches. Each batch writes and reads back the destination before changing live pointers. Releasing the plan permits ordinary mutation again. The verifier checks the payload, sparse mapping, placement, free space and ownership after the move.

## 5. Build, installation and release

Build the freestanding amd64 driver offline from this checkout with GCC, GNU binutils, Bash and standard command-line tools.

```sh
make
bash standalone/build.sh --profile aggressive --output build/native/EXT2.so
```

The default output is `build/EXT2.so`. The [ABI header](include/infiltratr/filesystem_module_v2.h) is included. Neither build fetches code or requires another project, a system SDK, libc headers, C++ library headers or an external filesystem library. Each build checks for zero undefined dynamic symbols, zero shared library requirements and a single Common V2 entry point. The package job also copies only the provider manifest inputs and two build scripts into a fresh directory, builds with networking disabled and compares the result byte for byte with the portable package.

`make install DESTDIR="$PWD/stage"` stages the module and manual. The Debian package installs `/System/Libraries/Filesystems/ext2.so` and `/System/Resources/Manuals/Filesystems/ext2.pdf`. Its source-first installer accepts `--source DIRECTORY` for an offline build from a matching checkout or archive. Both packaging paths use the checked-in PDF. Maintainers regenerate both PDF copies with `python3 tools/render_reference.py` using ReportLab 4.4.10 and the Liberation Sans, Serif and Mono TrueType fonts. Set `LIBERATION_FONTS` to their directory if they are outside the default system font paths. The [series template](tools/reference_style.py) matches EXT. The [manual standard and checker](https://github.com/Infiltrator-Projects/Libraries/blob/main/documentation-tools/RELEASE.md) describe verification across the three families.

## 6. Qualification and limitations

Run `make reference` to verify all three manifests. Run `make test` for the complete registered suite. Run `make early` and `make handbook` for the 1993 structure and printed examples, `make exchange` and `make wide-defaults` for independent media checks, and `make linux` for the original Linux driver in a virtual machine. The [test guide](tests/README.md) describes tool and cache requirements. The [main workflow](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/workflows/ext2-cxx20.yml?query=branch%3Amain) runs package, firmware and sanitiser checks independently.

The [baseline run](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52709856806) exposed five gaps. The [first corrective run](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52721178954) passed all eight jobs. Both EXT2 revisions now track writable mounts. Attribute enumeration, generation and reservation controls have live bindings. The formatter limits groups to 65,528 blocks for wide images. Both `make test` and `make check` run all registered cases.

The Linux 2.6.32-5-amd64 guest exchanges ten volumes in two boots. Its 4 KiB page size limits native mounts to 1, 2 and 4 KiB. The 8–64 KiB cases use e2fsprogs. The 1993 check uses the archived i386 layout. The host supplies VFS services such as credentials, process access checks, virtual memory and quota enforcement. The test record distinguishes those duties from the on-disk EXT2 implementation. The [1.0.35 driver qualification](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52722904414) passed all 33 cases on both packaged builds, all 12 wide-block layouts and both Secure Boot sector sizes. The [1.0.35 release run](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/runs/52725253906) and its [beta APT check](https://github.com/Infiltrator-Projects/Infiltrator-Repository/actions/runs/52725610170) record the previous release. The [release workflow](https://github.com/Infiltrator-Projects/Filesystem-EXT2/actions/workflows/native-release.yml) checks the versioned packages and verifies the published downloads.

## 7. Source and engineering records

- [C++20 provider](cpp20/provider.cpp) and [format and mount options](include/ext2_format.h)
- [Driver source checksums](docs/PROVIDER.sha256), [release input checksums](docs/RELEASE.sha256) and [archived source checksums](reference/SOURCES.sha256)
- [Earlier 1.0.33 qualification](docs/CXX20-QUALIFICATION.md) and [historical 1.0.34 qualification](docs/NATIVE-COMPATIBILITY.md)
- [Migration history](MIGRATION_STATUS.md) and [engineering principles](docs/PHILOSOPHY.md)
