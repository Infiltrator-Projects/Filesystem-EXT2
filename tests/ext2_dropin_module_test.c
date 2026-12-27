/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../native/filesystems/ext2/core/ext2_engine.h"
#include "../native/filesystems/ext2/module/ext2_module.h"
#ifdef IFS_TEST_COMMON_V2
#include <infiltratr/filesystem_module_v2.h>
extern const IfsFsModuleApiV2 *infiltrator_filesystem_api_v2(void);
#include <stdlib.h>
#endif

#include <stdio.h>
#include <string.h>

#define BLOCK_SIZE 1024U
#define BLOCK_COUNT 33U

typedef struct MemoryDisk {
    unsigned char bytes[BLOCK_SIZE * BLOCK_COUNT];
    unsigned int writes;
} MemoryDisk;

static void store_le16(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)(v & 0xffU);
    p[1] = (unsigned char)((v >> 8) & 0xffU);
}

static void store_le32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)(v & 0xffU);
    p[1] = (unsigned char)((v >> 8) & 0xffU);
    p[2] = (unsigned char)((v >> 16) & 0xffU);
    p[3] = (unsigned char)((v >> 24) & 0xffU);
}

static int memory_read(
    void *user, ifs_ext2_u64 offset, void *destination, ifs_ext2_u32 count)
{
    MemoryDisk *disk = (MemoryDisk *)user;
    if (offset > sizeof(disk->bytes) ||
        count > sizeof(disk->bytes) - (size_t)offset)
        return -1;
    memcpy(destination, disk->bytes + (size_t)offset, count);
    return 0;
}

static int memory_write(
    void *user, ifs_ext2_u64 offset, const void *source, ifs_ext2_u32 count)
{
    MemoryDisk *disk = (MemoryDisk *)user;
    if (offset > sizeof(disk->bytes) ||
        count > sizeof(disk->bytes) - (size_t)offset)
        return -1;
    memcpy(disk->bytes + (size_t)offset, source, count);
    ++disk->writes;
    return 0;
}

#ifdef IFS_TEST_COMMON_V2
static uint64_t forced_read_failure = UINT64_MAX;
static const IfsFsCoreOpsV2 *unmount_during_read;
static void *active_volume;
static int observed_unmount;
static int capped_read(void *host, uint64_t offset, void *dest,
                       uint32_t count)
{
    if (unmount_during_read) {
        const IfsFsCoreOpsV2 *ops=unmount_during_read;
        unmount_during_read=NULL;
        observed_unmount=ops->unmount(active_volume);
        if (observed_unmount!=IFS_FS_BUSY) return -1;
    }
    if (offset == forced_read_failure) return -1;
    return count <= 512u && (offset % 512u) == 0u &&
           count != 0u && (count % 512u) == 0u
        ? memory_read(host, offset, dest, count) : -1;
}
static int capped_write(void *host, uint64_t offset, const void *src,
                        uint32_t count)
{
    return count <= 512u && (offset % 512u) == 0u &&
           count != 0u && (count % 512u) == 0u
        ? memory_write(host, offset, src, count) : -1;
}
static void *common_alloc(void *host, size_t size)
{
    (void)host;
    return malloc(size);
}
static void common_release(void *host, void *p)
{
    (void)host;
    free(p);
}

#endif
static int fail(const char *message)
{
    fprintf(stderr, "ext2_engine_test: %s\n", message);
    return 1;
}

static void make_inode(
    unsigned char *raw, unsigned int mode, unsigned long size,
    unsigned int first_block)
{
    memset(raw, 0, 128U);
    store_le16(raw + 0x00U, mode);
    store_le16(raw + 0x02U, 1000U);
    store_le32(raw + 0x04U, size);
    store_le16(raw + 0x18U, 1000U);
    store_le16(raw + 0x1AU, 1U);
    store_le32(raw + 0x28U, first_block);
}


static unsigned int flush_count = 0U;
static int memory_flush(void *user)
{
    (void)user;
    ++flush_count;
    return 0;
}
static int count_hello(void *user, ifs_ext2_u32 number,
                       IfsExt2NodeType type, const char *name,
                       ifs_ext2_u8 length)
{
    unsigned int *count = (unsigned int *)user;
    if (number == 3U && type == IFS_EXT2_NODE_REGULAR &&
        length == 5U && memcmp(name, "hello", 5U) == 0)
        ++*count;
    return 0;
}
int main(void)
{
    MemoryDisk disk;
    IfsExt2DropInVolume volume;
    IfsExt2DropInIo io;
    const IfsExt2NativeOps *api = ifs_ext2_native_operations();
    IfsExt2Inode inode;
    unsigned char scratch[BLOCK_SIZE];
    unsigned char data[16] = {0};
    unsigned int read_count = 0U, written = 0U, found = 0U;
    unsigned char *sb, *gd, *inode_table, *dir;
    IfsExt2Status status;
    memset(&disk, 0, sizeof(disk));
    sb = disk.bytes + BLOCK_SIZE;
    gd = disk.bytes + BLOCK_SIZE * 2U;
    inode_table = disk.bytes + BLOCK_SIZE * 5U;
    dir = disk.bytes + BLOCK_SIZE * 6U;

    store_le32(sb + 0x00U, 8U);
    store_le32(sb + 0x04U, BLOCK_COUNT);
    store_le32(sb + 0x0CU, 25U);
    store_le32(sb + 0x10U, 5U);
    store_le32(sb + 0x14U, 1U);
    store_le32(sb + 0x18U, 0U);
    store_le32(sb + 0x1CU, 0U);
    store_le32(sb + 0x20U, 32U);
    store_le32(sb + 0x24U, 32U);
    store_le32(sb + 0x28U, 8U);
    store_le16(sb + 0x38U, IFS_EXT2_SUPER_MAGIC);
    store_le16(sb + 0x3AU, 1U);
    store_le32(sb + 0x4CU, 1U);
    store_le32(sb + 0x54U, 11U);
    store_le16(sb + 0x58U, 128U);
    store_le32(sb + 0x60U, IFS_EXT2_FEATURE_INCOMPAT_FILETYPE);
    memcpy(sb + 0x68U, "0123456789abcdef", 16U);
    memcpy(sb + 0x78U, "engine-test", 11U);

    store_le32(gd + 0x00U, 3U);
    store_le32(gd + 0x04U, 4U);
    store_le32(gd + 0x08U, 5U);

    /* EXT2 group zero begins at block 1. Both the directory block 6
     * and file-data block 7 must be allocated on a consistent image.
     * Read and write paths reject absent allocation bits. */
    disk.bytes[BLOCK_SIZE * 3U] |= (1U << 5) | (1U << 6);

    make_inode(inode_table + 128U, 0x41EDU, BLOCK_SIZE, 6U);
    make_inode(inode_table + 256U, 0x81A4U, 5U, 7U);

    store_le32(dir + 0U, 2U);
    store_le16(dir + 4U, 12U);
    dir[6U] = 1U;
    dir[7U] = 2U;
    dir[8U] = '.';

    store_le32(dir + 12U, 2U);
    store_le16(dir + 16U, 12U);
    dir[18U] = 2U;
    dir[19U] = 2U;
    dir[20U] = '.';
    dir[21U] = '.';

    store_le32(dir + 24U, 3U);
    store_le16(dir + 28U, 1000U);
    dir[30U] = 5U;
    dir[31U] = 1U;
    memcpy(dir + 32U, "hello", 5U);
    memcpy(disk.bytes + BLOCK_SIZE * 7U, "hello", 5U);


#ifdef IFS_TEST_COMMON_V2
    /* The actual V2 entry point is tested against the same validated,
     * mutable EXT2 image used below by the private canonical engine. */
    {
        const IfsFsModuleApiV2 *v2 = infiltrator_filesystem_api_v2();
        const IfsFsCoreOpsV2 *core;
        const IfsFsHostRuntimeV2 host = {
            .abi_version = IFS_FS_HOST_ABI_V2,
            .structure_bytes = sizeof(IfsFsHostRuntimeV2),
            .capabilities = IFS_FS_HOST_READ_ONLY,
            .volume_bytes = sizeof disk.bytes,
            .logical_sector_bytes = 512u,
            .physical_sector_bytes = 512u,
            .maximum_transfer_bytes = 512u,
            .context = &disk,
            .read_at = capped_read,
            .allocate = common_alloc,
            .release = common_release
        };
        IfsFsVolumeInfoV2 details = {.structure_bytes = sizeof(IfsFsVolumeInfoV2)};
        char name[256], content[6] = {0};
        IfsFsEntryV2 entry = {
            .structure_bytes = sizeof(IfsFsEntryV2),
            .name = name, .name_capacity = sizeof name
        };
        void *mounted = NULL;
        unsigned int variant = 0u;

        if (!ifs_fs_api_v2_valid(v2, "ext2") ||
            v2->runtime_profiles != (IFS_FS_PROFILE_HOSTED | IFS_FS_PROFILE_FREESTANDING | IFS_FS_PROFILE_FIRMWARE))
            return fail("Native V2-only EXT2 descriptor invalid");
        core = (const IfsFsCoreOpsV2 *)ifs_fs_group_v2(
            v2, IFS_FS_GROUP_CORE);
        if (!core ||
            (core->header.capabilities & (IFS_FS_CORE_PROBE |
                IFS_FS_CORE_MOUNT | IFS_FS_CORE_STAT |
                IFS_FS_CORE_LIST | IFS_FS_CORE_READ | IFS_FS_CORE_WRITE)) !=
                (IFS_FS_CORE_PROBE | IFS_FS_CORE_MOUNT |
                 IFS_FS_CORE_STAT | IFS_FS_CORE_LIST |
                 IFS_FS_CORE_READ | IFS_FS_CORE_WRITE))
            return fail("Native V2 CORE is missing real operations");
        volatile size_t short_bytes = IFS_FS_HOST_V2_BASE_BYTES;
        IfsFsHostRuntimeV2 *short_host = malloc(short_bytes);
        if (!short_host) return fail("Short V2 host allocation");
        memcpy(short_host, &host, IFS_FS_HOST_V2_BASE_BYTES);
        short_host->structure_bytes = IFS_FS_HOST_V2_BASE_BYTES;
        if (core->probe(short_host, &variant) != IFS_FS_OK || variant != 2u ||
            core->mount(short_host, &mounted, &details) != IFS_FS_OK ||
            !mounted || core->unmount(mounted) != IFS_FS_OK)
            return fail("Original short V2 host rejected");
        free(short_host);
        forced_read_failure = BLOCK_SIZE;
        if (core->probe(&host, &variant) != IFS_FS_IO_ERROR || variant != 0u)
            return fail("Native V2 probe hid an I/O error or retained a stale variant");
        forced_read_failure = UINT64_MAX;
        mounted = NULL;
        details.structure_bytes = sizeof(details);
        if (core->probe(&host, &variant) != IFS_FS_OK || variant != 2u ||
            core->mount(&host, &mounted, &details) != IFS_FS_OK ||
            !mounted || details.block_bytes != BLOCK_SIZE ||
            details.total_bytes != sizeof disk.bytes)
            return fail("Native V2 probe/mount rejected genuine EXT2 media");
        const IfsFsVolumeOpsV2 *label_ops=(const void *)ifs_fs_group_v2(v2,IFS_FS_GROUP_VOLUME);
        char label[17], narrow_label[2]={'X','X'};
        uint32_t label_bytes=UINT32_MAX;
        if (!label_ops || !label_ops->label || !label_ops->set_label ||
            label_ops->set_label(mounted,"DENIED")!=IFS_FS_UNSUPPORTED ||
            label_ops->label(mounted,label,sizeof(label),&label_bytes)!=IFS_FS_OK ||
            label_bytes!=11u || strcmp(label,"engine-test") ||
            label_ops->label(mounted,narrow_label,sizeof(narrow_label),&label_bytes)!=IFS_FS_NO_SPACE ||
            label_bytes || narrow_label[0]!='X' || narrow_label[1]!='X')
            return fail("Common V2 EXT2 label and bounded output");
        if (core->stat(mounted, "/hello", &entry) != IFS_FS_OK ||
            strcmp(name, "hello") || entry.size_bytes != 5u ||
            core->directory_entry(mounted, "/", 0u, &entry) != IFS_FS_OK ||
            strcmp(name, "hello") ||
            core->directory_entry(mounted, "/", 1u, &entry) != IFS_FS_END ||
            core->read(mounted, "/hello", 0u, content, 5u) != IFS_FS_OK ||
            core->read(mounted, "/hello", 5u, content, 1u) != IFS_FS_INVALID ||
            memcmp(content, "hello", 5u))
            return fail("Native V2 EXT2 stat/list/read is incorrect");
        const IfsFsMetadataOpsV2 *meta=(const void *)ifs_fs_group_v2(v2,IFS_FS_GROUP_METADATA);
        IfsFsMetadataV2 metadata={.structure_bytes=sizeof(metadata)};
        const IfsFsMetadataV2 update={.structure_bytes=sizeof(update),
            .mask=IFS_FS_METADATA_MODE,.mode=0600u};
        const uint64_t required=IFS_FS_META_GET_MODE|IFS_FS_META_GET_TIMES;
        if (!meta || (meta->header.capabilities & required)!=required ||
            !meta->get || !meta->set ||
            meta->set(mounted,"/hello",&update)!=IFS_FS_UNSUPPORTED ||
            meta->get(mounted,"/hello",&metadata)!=IFS_FS_OK ||
            metadata.mask!=(IFS_FS_METADATA_MODE|IFS_FS_METADATA_OWNER|IFS_FS_METADATA_GROUP|
                IFS_FS_METADATA_MODIFIED|IFS_FS_METADATA_ACCESSED|IFS_FS_METADATA_CHANGED|
                IFS_FS_METADATA_ATTRIBUTES) ||
            metadata.mode!=0100644u || metadata.owner!=1000u || metadata.group!=1000u ||
            meta->get(mounted,"/absent",&metadata)!=IFS_FS_NOT_FOUND)
            return fail("Common V2 EXT2 inode ownership and permissions");
        active_volume=mounted;
        unmount_during_read=core;
        observed_unmount=IFS_FS_INVALID;
        if (core->read(mounted, "/hello", 0u, content, 5u) != IFS_FS_OK ||
            unmount_during_read || observed_unmount!=IFS_FS_BUSY)
            return fail("reentrant unmount must report BUSY");
        /* A too-small output name buffer is a capacity error, not an
         * invalid V2 request. Neither STAT nor LIST may write a prefix. */
        {
            char narrow_name[5] = {'X', 'X', 'X', 'X', 'X'};
            const char untouched[5] = {'X', 'X', 'X', 'X', 'X'};
            IfsFsEntryV2 narrow = {
                .structure_bytes = sizeof(IfsFsEntryV2),
                .name = narrow_name, .name_capacity = sizeof narrow_name
            };
            if (core->stat(mounted, "/hello", &narrow) != IFS_FS_NO_SPACE ||
                memcmp(narrow_name, untouched, sizeof narrow_name) != 0 ||
                core->directory_entry(mounted, "/", 0u, &narrow) != IFS_FS_NO_SPACE ||
                memcmp(narrow_name, untouched, sizeof narrow_name) != 0 ||
                narrow.name_bytes != 0u)
                return fail("Native V2 EXT2 short name buffer violated NO_SPACE");
        }
        if (core->stat(mounted, "/absent", &entry) != IFS_FS_NOT_FOUND)
            return fail("Native V2 missing path lost NOT_FOUND status");
        /* A damaged EXT2 inode must not redirect kernel or initramfs
         * reads into the inode table, even if that block is in bounds.
         * An unallocated data block must likewise fail closed. */
        const unsigned char original_bitmap = disk.bytes[BLOCK_SIZE * 3U];
        disk.bytes[BLOCK_SIZE * 3U] &= (unsigned char)~(1U << 6);
        if (core->read(mounted, "/hello", 0u, content, 5u) != IFS_FS_CORRUPT)
            return fail("Native V2 read accepted unallocated EXT2 file block");
        disk.bytes[BLOCK_SIZE * 3U] = original_bitmap;
        store_le32(inode_table + 256U + 0x28U, 5U);
        if (core->read(mounted, "/hello", 0u, content, 5u) != IFS_FS_CORRUPT)
            return fail("Native V2 read exposed EXT2 inode-table bytes");
        store_le32(inode_table + 256U + 0x28U, 7U);
        /* A corrupt directory pointer cannot be interpreted as a
         * filename table, including while resolving a boot path. */
        store_le32(inode_table + 128U + 0x28U, 5U);
        if (core->stat(mounted, "/hello", &entry) != IFS_FS_CORRUPT)
            return fail("Native V2 directory lookup exposed inode-table bytes");
        store_le32(inode_table + 128U + 0x28U, 6U);
        disk.bytes[BLOCK_SIZE * 3U] &= (unsigned char)~(1U << 5);
        if (core->directory_entry(mounted, "/", 0u, &entry) != IFS_FS_CORRUPT)
            return fail("Native V2 enumeration accepted unallocated directory block");
        disk.bytes[BLOCK_SIZE * 3U] = original_bitmap;
        if (disk.writes != 0u)
            return fail("Corrupt-media V2 read paths wrote to source image");
        forced_read_failure = BLOCK_SIZE * 7u;
        if (core->read(mounted, "/hello", 0u, content, 5u) != IFS_FS_IO_ERROR)
            return fail("Native V2 file read hid a media I/O error");
        forced_read_failure = UINT64_MAX;
        store_le16(dir + 28u, 0u);
        if (core->stat(mounted, "/hello", &entry) != IFS_FS_CORRUPT)
            return fail("Native V2 lookup hid a corrupt directory entry");
        store_le16(dir + 28u, 1000u);
        if (disk.writes != 0u)
            return fail("Read-only V2 negative tests modified source media");
        /* Real Common V2 defrag extent mapping shares the canonical
         * on-disk allocation-bitmap validation with the write preflight. */
        const IfsFsDefragOpsV2 *defrag =
            (const IfsFsDefragOpsV2 *)ifs_fs_group_v2(
                v2, IFS_FS_GROUP_DEFRAG);
        IfsFsExtentV2 mapped[2] = {{0}};
        uint32_t mapped_count = 0u;
        if (!defrag || !defrag->map || !defrag->plan || !defrag->execute ||
            defrag->map(mounted, "/hello", 0u, mapped, 2u,
                        &mapped_count) != IFS_FS_OK ||
            mapped_count != 1u || mapped[0].logical_offset != 0u ||
            mapped[0].physical_offset != BLOCK_SIZE * 7u ||
            mapped[0].length != 5u || /* Exact logical EOF, not block padding. */
            defrag->map(mounted, "/hello", 1u, mapped, 2u,
                        &mapped_count) != IFS_FS_END ||
            mapped_count != 0u)
            return fail("Native V2 EXT2 map reports incorrect physical extents");
        forced_read_failure = BLOCK_SIZE * 3u;
        mapped_count = 17u;
        if (defrag->map(mounted, "/hello", 0u, mapped, 2u,
                        &mapped_count) != IFS_FS_IO_ERROR || mapped_count != 0u)
            return fail("Native V2 EXT2 extent map hid bitmap read failure");
        forced_read_failure = UINT64_MAX;
        if (core->write(mounted, "/hello", 0u, "X", 1u) != IFS_FS_ACCESS ||
            !core->create || !core->truncate ||
            core->truncate(mounted, "/hello", 1u) != IFS_FS_UNSUPPORTED ||
            disk.writes != 0u)
            return fail("Native V2 mount violated read-only policy");
        void *expired = mounted;
        if (core->unmount(mounted) != IFS_FS_OK)
            return fail("Native V2 unmount failed");
        if (core->unmount(expired) != IFS_FS_INVALID ||
            core->stat(expired, "/hello", &entry) != IFS_FS_INVALID ||
            core->read(expired, "/hello", 0u, content, 1u) != IFS_FS_INVALID)
            return fail("Stale EXT2 V2 handle remained usable after unmount");
        /* A writable V2 host has a verified exclusive durable lease, and
         * byte spans larger than 512 are still bounded by its advertised
         * transfer limit. Keep the original native-engine fixture untouched. */
        MemoryDisk writable_disk = disk;
        IfsFsHostRuntimeV2 writable = host;
        writable.capabilities = IFS_FS_HOST_EXCLUSIVE | IFS_FS_HOST_DURABLE;
        writable.context = &writable_disk;
        writable.write_at = capped_write;
        writable.flush = memory_flush;
        mounted = NULL;
        if (core->mount(&writable, &mounted, &details) != IFS_FS_OK ||
            !mounted || mounted==expired ||
            core->stat(expired, "/hello", &entry) != IFS_FS_INVALID)
            return fail("Allocator reuse revived an expired EXT2 V2 handle");
        if (core->write(mounted, "/hello", 1u, "A", 1u) != IFS_FS_OK ||
            writable_disk.writes == 0u ||
            memcmp(writable_disk.bytes + BLOCK_SIZE * 7U, "hAllo", 5u))
            return fail("Native V2 existing-file write did not persist");
        /* A 1024-byte read-modify-write uses two 512-byte host transfers. */
        const unsigned before_rejection = writable_disk.writes;
        if (core->write(mounted, "/hello", 4u, "AB", 2u) !=
            IFS_FS_UNSUPPORTED || writable_disk.writes != before_rejection)
            return fail("Native V2 permitted extending a file");
        if (core->unmount(mounted) != IFS_FS_OK)
            return fail("Native V2 writable unmount failed");
        flush_count = 0U;
    }

#endif
    if (!api || !api->mount || !api->root || !api->lookup ||
        !api->enumerate || !api->read || !api->write_existing)
        return fail("private EXT2 engine has incomplete operations");

    memset(&volume, 0, sizeof(volume));
    io.device.read_at = memory_read;
    io.device.write_at = memory_write;
    io.device.flush = memory_flush;
    io.device.user = &disk;
    io.volume_bytes = sizeof(disk.bytes);

    status = api->mount(&volume, &io, 0);
    if (status != IFS_EXT2_OK || volume.writable != 0U)
        return fail("read-only mount failed");
    if (api->root(&volume, &inode, scratch, sizeof(scratch)) != IFS_EXT2_OK ||
        inode.number != IFS_EXT2_ROOT_INODE)
        return fail("root inode operation failed");
    if (api->lookup(&volume, 2U, "hello", 5U,
                    &inode, scratch, sizeof(scratch)) != IFS_EXT2_OK ||
        inode.number != 3U)
        return fail("lookup did not find real file inode");
    if (api->enumerate(&volume, 2U, count_hello, &found,
                       scratch, sizeof(scratch)) != IFS_EXT2_OK ||
        found != 1U)
        return fail("directory iteration failed");
    if (api->read(&volume, 3U, 0U, data, 5U, scratch,
                  sizeof(scratch), &read_count) != IFS_EXT2_OK ||
        read_count != 5U || memcmp(data, "hello", 5U) != 0)
        return fail("file read returned unexpected bytes");
    if (api->write_existing(&volume, 3U, 1U, "A", 1U,
                            scratch, sizeof(scratch), &written) !=
            IFS_EXT2_ERROR_UNSUPPORTED || disk.writes != 0U)
        return fail("read-only mount permitted a write");

    status = api->mount(&volume, &io, 1);
    if (status != IFS_EXT2_OK || volume.writable != 1U)
        return fail("clean EXT2 writable mount rejected");
    if (api->write_existing(&volume, 3U, 1U, "A", 1U,
                            scratch, sizeof(scratch), &written) != IFS_EXT2_OK ||
        written != 1U || disk.writes != 1U || flush_count != 1U)
        return fail("constrained overwrite or flush failed");
    if (api->write_existing(&volume, 3U, 4U, "AB", 2U,
                            scratch, sizeof(scratch), &written) !=
        IFS_EXT2_ERROR_RANGE || disk.writes != 1U)
        return fail("extending a file was not refused");
    if (api->write_existing(&volume, 2U, 0U, "Q", 1U,
                            scratch, sizeof(scratch), &written) !=
        IFS_EXT2_ERROR_UNSUPPORTED || disk.writes != 1U)
        return fail("directory write was not refused");
    memset(data, 0, sizeof(data));
    if (api->read(&volume, 3U, 0U, data, 5U, scratch,
                  sizeof(scratch), &read_count) != IFS_EXT2_OK ||
        memcmp(data, "hAllo", 5U) != 0)
        return fail("written bytes did not read back");

    /* Real EXT2 metadata must never be overwritten by a corrupt file
     * block pointer, even if that address is inside the partition.
     */
    {
        const unsigned before = disk.writes;
        store_le32(inode_table + 256U + 0x28U, 5U); /* inode table block */
        if (api->write_existing(&volume, 3U, 0U, "X", 1U,
                                scratch, sizeof(scratch), &written)
              == IFS_EXT2_OK || disk.writes != before)
            return fail("metadata block pointer allowed overwrite");
        store_le32(inode_table + 256U + 0x28U, 7U);

        disk.bytes[BLOCK_SIZE * 3U] &= (unsigned char)~(1U << 6);
        if (api->write_existing(&volume, 3U, 0U, "X", 1U,
                                scratch, sizeof(scratch), &written)
              == IFS_EXT2_OK || disk.writes != before)
            return fail("free/unallocated data block allowed overwrite");
        disk.bytes[BLOCK_SIZE * 3U] |= 1U << 6;

        /* First data block valid, second is a sparse hole: preflight
         * the whole request and refuse before modifying the first.
         */
        store_le32(inode_table + 256U + 0x04U, 1100U);
        if (api->write_existing(&volume, 3U, 0U, "Y", 1U,
                                scratch, sizeof(scratch), &written)
               != IFS_EXT2_OK)
            return fail("updated allocated-file metadata not readable");
        const unsigned after_one = disk.writes;
        unsigned char span[1100];
        memset(span, 'Z', sizeof(span));
        if (api->write_existing(&volume, 3U, 0U, span,
                                sizeof(span), scratch, sizeof(scratch),
                                &written) == IFS_EXT2_OK ||
            disk.writes != after_one)
            return fail("sparse tail caused partial write");
        store_le32(inode_table + 256U + 0x04U, 5U);
    }

    io.volume_bytes = sizeof(disk.bytes) - 1U;
    if (api->mount(&volume, &io, 1) == IFS_EXT2_OK)
        return fail("partition shorter than superblock geometry accepted");
    io.volume_bytes = sizeof(disk.bytes);
    store_le16(sb + 0x3AU, 0U);
    if (api->mount(&volume, &io, 1) == IFS_EXT2_OK)
        return fail("dirty filesystem admitted for writes");
    store_le16(sb + 0x3AU, 1U);
    io.device.flush = NULL;
    if (api->mount(&volume, &io, 1) == IFS_EXT2_OK)
        return fail("write mount admitted without flush callback");
    return 0;
}
