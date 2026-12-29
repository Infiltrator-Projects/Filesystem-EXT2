/* SPDX-License-Identifier: GPL-3.0-or-later
 * Native Common V2-only adapter to the canonical, freestanding EXT2 engine.
 * No legacy provider descriptor, alternate parser or POSIX device handles.
 */
#include <infiltratr/filesystem_module_v2.h>
#include <infiltratr/filesystem_partition_provider_v2.h>
#include "../native/filesystems/ext2/module/ext2_module.h"
#include <stdint.h>
#include <string.h>
#include <stdatomic.h>
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
#include "fs_digest.h"
#include "ext2_reloc_journal.h"
#endif

/* Serialize access to the native engine and the session table. The V2
 * host must never be able to retire an active volume from an I/O callback.
 * Return BUSY rather than waiting inside a reentrant host callback.
 * Per-volume parallel I/O requires separate qualification. */
static atomic_flag v2_operation_gate=ATOMIC_FLAG_INIT;
static int v2_enter_operation(void)
{
    return !atomic_flag_test_and_set_explicit(&v2_operation_gate,memory_order_acquire);
}
static int v2_leave_operation(int rc)
{
    atomic_flag_clear_explicit(&v2_operation_gate,memory_order_release);
    return rc;
}


/* Static Common V2 module identity is discoverable without executing ELF. */
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
__attribute__((used, retain, section(".ifsmeta")))
static const char ext2_v2_identity[] = "IFS-MODULE:ext2:common2";
#endif

typedef struct {
    IfsFsHostRuntimeV2 host;
    IfsExt2DropInVolume media;
    uint32_t allocation_hint;
    int mutation_fault;
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
    void *reloc_plan;
    uintptr_t reloc_token;
    uint64_t mount_recovered;
    uint32_t open_handles;
#endif
} CommonVolume;
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
static void reloc_discard(CommonVolume *v);
#endif

/* A V2 caller holds an opaque lifetime token, never an allocator address.
 * Reusing the same allocation after unmount must not revive stale handles.
 * The table is deliberately bounded for both hosted and freestanding BOOT. */
#define IFS_EXT_V2_MAX_SESSIONS 32u
static struct {
    uintptr_t token;
    CommonVolume *volume;
} sessions[IFS_EXT_V2_MAX_SESSIONS];
static uintptr_t session_generation;
static CommonVolume *session_lookup(void *handle)
{
    const uintptr_t token=(uintptr_t)handle;
    if (!token) return NULL;
    for (size_t i=0;i<IFS_EXT_V2_MAX_SESSIONS;++i)
        if (sessions[i].token==token)
            return sessions[i].volume;
    return NULL;
}
static size_t session_free_slot(void)
{
    for (size_t i=0;i<IFS_EXT_V2_MAX_SESSIONS;++i)
        if (!sessions[i].token)
            return i;
    return IFS_EXT_V2_MAX_SESSIONS;
}

/* Snapshot only the V2 fields supplied by the host, including older
 * callers that end before later optional extensions. */
static void retain_host(IfsFsHostRuntimeV2 *dst, const IfsFsHostRuntimeV2 *src)
{
    const size_t bytes = src->structure_bytes < sizeof(*dst) ?
        src->structure_bytes : sizeof(*dst);
    memset(dst, 0, sizeof(*dst));
    memcpy(dst, src, bytes);
    dst->structure_bytes = (uint32_t)bytes;
}

static const IfsExt2NativeOps *engine(void)
{
    return ifs_ext2_native_operations();
}

static int io_usable(const IfsFsHostRuntimeV2 *h)
{
    return ifs_fs_host_v2_valid(h) && h->volume_bytes >= 2048u;
}

/* Host callbacks are raw block transfers, not byte streams. The native
 * EXT2 engine sometimes requests only one bitmap byte or part of a file.
 * Convert those requests to aligned, sector-sized transfers, preserving
 * the verified Common V2 exclusive and durable write policy. */
static int host_transfer(CommonVolume *v, uint64_t offset, void *buffer,
                         uint32_t bytes, int write)
{
    const IfsFsHostRuntimeV2 *h = &v->host;
    const uint32_t sector = h->logical_sector_bytes;
    const uint32_t max_aligned =
        h->maximum_transfer_bytes - h->maximum_transfer_bytes % sector;
    uint8_t *cursor = (uint8_t *)buffer;
    uint8_t *bounce = NULL;
    int status = -1;
    if ((!cursor && bytes) || !h->read_at || !sector || !max_aligned ||
        offset > h->volume_bytes || bytes > h->volume_bytes - offset ||
        (write && (!h->write_at || !h->flush ||
         !(h->capabilities & IFS_FS_HOST_EXCLUSIVE) ||
         !(h->capabilities & IFS_FS_HOST_DURABLE))))
        return -1;
    while (bytes) {
        const uint32_t in_sector = (uint32_t)(offset % sector);
        if (h->cancelled && h->cancelled(h->context)) goto done;
        if (in_sector || bytes < sector) {
            const uint64_t aligned = offset - in_sector;
            const uint32_t count =
                bytes < sector - in_sector ? bytes : sector - in_sector;
            if (aligned > h->volume_bytes ||
                sector > h->volume_bytes - aligned)
                goto done;
            if (!bounce) {
                bounce = h->allocate(h->context, sector);
                if (!bounce) goto done;
            }
            if (h->read_at(h->context, aligned, bounce, sector) != 0)
                goto done;
            if (write) {
                memcpy(bounce + in_sector, cursor, count);
                if (h->write_at(h->context, aligned, bounce, sector) != 0)
                    goto done;
            } else {
                memcpy(cursor, bounce + in_sector, count);
            }
            cursor += count;
            offset += count;
            bytes -= count;
        } else {
            uint32_t count = bytes < max_aligned ? bytes : max_aligned;
            count -= count % sector;
            if (!count || (write ?
                h->write_at(h->context, offset, cursor, count) :
                h->read_at(h->context, offset, cursor, count)) != 0)
                goto done;
            cursor += count;
            offset += count;
            bytes -= count;
        }
    }
    status = 0;
done:
    if (bounce) h->release(h->context, bounce);
    return status;
}
static int host_read(void *context, uint64_t offset, void *destination,
                     uint32_t bytes)
{
    return host_transfer(context, offset, destination, bytes, 0);
}
static int host_write(void *context, uint64_t offset, const void *source,
                      uint32_t bytes)
{
    return host_transfer(context, offset, (void *)source, bytes, 1);
}

static int host_flush(void *context)
{
    CommonVolume *v = context;
    return v->host.flush ? v->host.flush(v->host.context) : -1;
}

static IfsExt2DropInIo native_io(CommonVolume *v)
{
    IfsExt2DropInIo io = {0};
    io.device.read_at = host_read;
    io.device.write_at =
        (v->host.capabilities & IFS_FS_HOST_READ_ONLY) ? NULL : host_write;
    io.device.flush =
        (v->host.capabilities & IFS_FS_HOST_READ_ONLY) ? NULL : host_flush;
    io.device.user = v;
    io.volume_bytes = v->host.volume_bytes;
    return io;
}

/* Keep native failures distinct.  In particular, a disk read error is
 * neither a missing filesystem nor an absent path in Common V2. */
static int status(IfsExt2Status s)
{
    switch (s) {
    case IFS_EXT2_OK: return IFS_FS_OK;
    case IFS_EXT2_ERROR_MAGIC:
    case IFS_EXT2_ERROR_NOT_FOUND: return IFS_FS_NOT_FOUND;
    case IFS_EXT2_ERROR_IO: return IFS_FS_IO_ERROR;
    case IFS_EXT2_ERROR_ARGUMENT:
    case IFS_EXT2_ERROR_NOT_DIRECTORY:
    case IFS_EXT2_ERROR_IS_DIRECTORY: return IFS_FS_INVALID;
    case IFS_EXT2_ERROR_FEATURES:
    case IFS_EXT2_ERROR_REVISION:
    case IFS_EXT2_ERROR_JOURNALLED:
    case IFS_EXT2_ERROR_UNSUPPORTED: return IFS_FS_UNSUPPORTED;
    case IFS_EXT2_ERROR_NO_SPACE:
    case IFS_EXT2_ERROR_BUFFER_TOO_SMALL: return IFS_FS_NO_SPACE;
    case IFS_EXT2_STOP: return IFS_FS_END;
    default: return IFS_FS_CORRUPT;
    }
}

/* No format sniffing in a consumer: the real EXT2 engine validates media. */
static int probe(const IfsFsHostRuntimeV2 *h, uint32_t *variant)
{
    CommonVolume v = {0};
    IfsExt2DropInIo io;
    IfsExt2Status result;
    if (!variant) return IFS_FS_INVALID;
    *variant = 0u;
    if (!io_usable(h)) return IFS_FS_INVALID;
    retain_host(&v.host, h);
    io = native_io(&v);
    result = engine()->mount(&v.media, &io, 0);
    if (result != IFS_EXT2_OK) {
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
        uint8_t sb[EJ_BS],header[EJ_BS];uint32_t total=0u;
        if(result!=IFS_EXT2_ERROR_IO && ej_load(h,sb,header,&total)==IFS_FS_OK &&
           ej_u32(header+12u)){*variant=2u;return IFS_FS_OK;}
#endif
        return status(result);
    }
    v.media.mounted = 0u;
    *variant = 2u;
    return IFS_FS_OK;
}
static int guarded_probe(const IfsFsHostRuntimeV2 *h, uint32_t *variant)
{
    if (variant) *variant=0u;
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(probe(h,variant));
}


#if !defined(IFS_EXT2_FIRMWARE_BUILD)
static int recover_native_mount(CommonVolume *v);
#endif

static int mount(const IfsFsHostRuntimeV2 *h, void **out,
                 IfsFsVolumeInfoV2 *info)
{
    CommonVolume *v;
    IfsExt2DropInIo io;
    int allow_write;
    IfsExt2Status result;
    if (!out || !info || info->structure_bytes < sizeof(*info) ||
        !io_usable(h) || !h->allocate || !h->release)
        return IFS_FS_INVALID;
    *out = NULL;
#if defined(IFS_EXT2_FIRMWARE_BUILD)
    /* The firmware descriptor exposes only a read-only namespace. A
     * writable host must never result in a writable native mount, even
     * when it supplies a valid exclusive and durable Common V2 lease. */
    if (!(h->capabilities & IFS_FS_HOST_READ_ONLY))
        return IFS_FS_ACCESS;
#else
    uint64_t mount_recovered=0u;
    const int writable=!(h->capabilities&IFS_FS_HOST_READ_ONLY);
    for(size_t i=0u;i<IFS_EXT_V2_MAX_SESSIONS;++i)
        if(sessions[i].token && (writable ||
           !(sessions[i].volume->host.capabilities&IFS_FS_HOST_READ_ONLY)))
            return IFS_FS_BUSY;
    const int recovered=ej_mount(h,&mount_recovered);
    if(recovered!=IFS_FS_OK)return recovered;
#endif
    const size_t slot=session_free_slot();
    if (slot==IFS_EXT_V2_MAX_SESSIONS ||
        session_generation==UINTPTR_MAX) return IFS_FS_BUSY;
    v = (CommonVolume *)h->allocate(h->context, sizeof(*v));
    if (!v) return IFS_FS_NO_MEMORY;
    memset(v, 0, sizeof(*v));
    retain_host(&v->host, h);
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
    v->mount_recovered=mount_recovered;
#endif
    io = native_io(v);
    allow_write = !(h->capabilities & IFS_FS_HOST_READ_ONLY) &&
        (h->capabilities & IFS_FS_HOST_EXCLUSIVE) && h->write_at && h->flush;
    result = engine()->mount(&v->media, &io, allow_write);
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
    /* An interrupted native relocation deliberately leaves EXT2_ERROR_FS.
     * Decode again with the bounded host adapter. Only a successful open
     * and an exclusive, durable lease may enter ownership reconstruction.
     * This private view is never registered as a client session. */
    if (result == IFS_EXT2_ERROR_UNSUPPORTED &&
        ifs_ext2_open(&v->media.fs, &io.device) == IFS_EXT2_OK &&
        v->media.fs.byte_size <= io.volume_bytes && v->media.fs.state == 2u) {
        int rc = IFS_FS_ACCESS;
        if (allow_write && (h->capabilities & IFS_FS_HOST_DURABLE)) {
            v->media.host = io;
            v->media.mounted = 1u;
            rc = recover_native_mount(v);
            v->media.mounted = 0u;
        }
        if (rc != IFS_FS_OK) {
            h->release(h->context, v);
            return rc;
        }
        ++v->mount_recovered;
        result = engine()->mount(&v->media, &io, allow_write);
    }
#endif
    if (result != IFS_EXT2_OK) {
        h->release(h->context, v);
        return status(result);
    }
    info->variant = 2u;
    info->block_bytes = v->media.fs.block_size;
    info->max_name_bytes = IFS_EXT2_MAX_NAME_LENGTH;
    info->total_bytes = v->media.fs.byte_size;
    info->free_bytes = v->media.fs.free_blocks * v->media.fs.block_size;
    const uintptr_t token=++session_generation;
    sessions[slot].token=token;
    sessions[slot].volume=v;
    *out = (void *)token;
    return IFS_FS_OK;
}
static int guarded_mount(const IfsFsHostRuntimeV2 *h, void **out,
                 IfsFsVolumeInfoV2 *info)
{
    if (out) *out=NULL;
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(mount(h,out,info));
}


static int mounted_session(const CommonVolume *v)
{
    return v && v->media.mounted && v->host.read_at &&
        v->media.host.device.user == v;
}
/* A failed metadata checkpoint invalidates the mounted view. Only
 * unmount and plan disposal may access that session until replay. */
static int valid(const CommonVolume *v)
{
    return mounted_session(v) && !v->mutation_fault;
}

static int unmount(void *volume)
{
    CommonVolume *v=session_lookup(volume);
    IfsFsHostRuntimeV2 h;
    if (!mounted_session(v)) return IFS_FS_INVALID;
    for(size_t i=0;i<IFS_EXT_V2_MAX_SESSIONS;++i) {
        if(sessions[i].token==(uintptr_t)volume) {
            sessions[i].token=0u;
            sessions[i].volume=NULL;
            break;
        }
    }
    h = v->host;
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
    if(v->open_handles)return IFS_FS_BUSY;
    reloc_discard(v);
#endif
    v->media.mounted = 0u;
    v->media.writable = 0u;
    const int rc=v->mutation_fault?IFS_FS_IO_ERROR:IFS_FS_OK;
    h.release(h.context, v);
    return rc;
}
static int guarded_unmount(void *volume)
{
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(unmount(volume));
}


static void *scratch(CommonVolume *v)
{
    return v->host.allocate(v->host.context, v->media.fs.block_size);
}

static void unscratch(CommonVolume *v, void *p)
{
    if (p) v->host.release(v->host.context, p);
}

/* Common paths are absolute within one mounted volume. Reject relative,
 * empty, dot and dot-dot components rather than normalising them silently. */
static int resolve(CommonVolume *v, const char *path,
                   IfsExt2Inode *inode, const char **basename,
                   uint32_t *basename_bytes, void *work)
{
    const char *p;
    IfsExt2Status result;
    if (!valid(v) || !path || path[0] != '/' || !inode || !work)
        return IFS_FS_INVALID;
    result = engine()->root(&v->media, inode, work, v->media.fs.block_size);
    if (result != IFS_EXT2_OK) return status(result);
    p = path + 1;
    if (!*p) {
        if (basename) *basename = "/";
        if (basename_bytes) *basename_bytes = 1u;
        return IFS_FS_OK;
    }
    while (*p) {
        const char *first = p;
        size_t count;
        while (*p && *p != '/') ++p;
        count = (size_t)(p - first);
        if (!count || count > IFS_EXT2_MAX_NAME_LENGTH ||
            (count == 1u && first[0] == '.') ||
            (count == 2u && first[0] == '.' && first[1] == '.'))
            return IFS_FS_INVALID;
        if (ifs_ext2_inode_type(inode) != IFS_EXT2_NODE_DIRECTORY)
            return IFS_FS_NOT_FOUND;
        result = engine()->lookup(&v->media, inode->number, first,
            (ifs_ext2_u32)count, inode, work, v->media.fs.block_size);
        if (result != IFS_EXT2_OK) return status(result);
        if (basename) *basename = first;
        if (basename_bytes) *basename_bytes = (uint32_t)count;
        if (*p == '/' && !*++p) return IFS_FS_INVALID;
    }
    return IFS_FS_OK;
}

static int fill(IfsFsEntryV2 *entry, const IfsExt2Inode *inode,
                const char *name, uint32_t name_bytes)
{
    IfsExt2NodeType t;
    if (!entry || entry->structure_bytes < sizeof(*entry) ||
        !entry->name || !name)
        return IFS_FS_INVALID;
    /* The structure is valid; only the caller-owned output buffer is small.
     * No entry fields or name bytes are modified on this failure. */
    if (name_bytes >= entry->name_capacity)
        return IFS_FS_NO_SPACE;
    t = ifs_ext2_inode_type(inode);
    uint32_t common_type=0u;
    switch(t){
    case IFS_EXT2_NODE_REGULAR:common_type=IFS_FS_ENTRY_FILE;break;
    case IFS_EXT2_NODE_DIRECTORY:common_type=IFS_FS_ENTRY_DIRECTORY;break;
    case IFS_EXT2_NODE_SYMLINK:common_type=IFS_FS_ENTRY_LINK;break;
    case IFS_EXT2_NODE_CHARACTER:common_type=IFS_FS_ENTRY_CHAR_DEVICE;break;
    case IFS_EXT2_NODE_BLOCK:common_type=IFS_FS_ENTRY_BLOCK_DEVICE;break;
    case IFS_EXT2_NODE_FIFO:common_type=IFS_FS_ENTRY_FIFO;break;
    case IFS_EXT2_NODE_SOCKET:common_type=IFS_FS_ENTRY_SOCKET;break;
    default:return IFS_FS_UNSUPPORTED;
    }
    memcpy(entry->name, name, name_bytes);
    entry->name[name_bytes] = '\0';
    entry->name_bytes = name_bytes;
    entry->size_bytes = inode->size;
    entry->attributes = inode->mode;
    entry->type=common_type;
    return IFS_FS_OK;
}

static int stat_path(void *volume, const char *path, IfsFsEntryV2 *entry)
{
    CommonVolume *v = session_lookup(volume);
    IfsExt2Inode inode;
    const char *name = NULL;
    uint32_t len = 0u;
    int result;
    void *work;
    if (!valid(v) || !entry) return IFS_FS_INVALID;
    work = scratch(v);
    if (!work) return IFS_FS_NO_MEMORY;
    result = resolve(v, path, &inode, &name, &len, work);
    if (!result) result = fill(entry, &inode, name, len);
    unscratch(v, work);
    return result;
}
static int guarded_stat_path(void *volume, const char *path, IfsFsEntryV2 *entry)
{
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(stat_path(volume,path,entry));
}


typedef struct {
    CommonVolume *volume;
    IfsFsEntryV2 *entry;
    uint32_t skip, current;
    void *lookup_scratch;
    int result;
    int found;
} EnumerateState;

static int enumerate_callback(void *opaque, ifs_ext2_u32 number,
                              IfsExt2NodeType type, const char *name,
                              ifs_ext2_u8 bytes)
{
    EnumerateState *s = (EnumerateState *)opaque;
    IfsExt2Inode inode;
    (void)type;
    /* POSIX dot entries are not volume children. */
    if ((bytes == 1u && name[0] == '.') ||
        (bytes == 2u && name[0] == '.' && name[1] == '.'))
        return 0;
    if (s->current++ != s->skip) return 0;
    s->found = 1;
    {
        IfsExt2Status result = ifs_ext2_read_inode(
            &s->volume->media.fs, number, &inode, s->lookup_scratch,
            s->volume->media.fs.block_size);
        s->result = result == IFS_EXT2_OK ?
            fill(s->entry, &inode, name, bytes) : status(result);
    }
    return 1;
}

static int directory_entry(void *volume, const char *path,
                           uint32_t index, IfsFsEntryV2 *entry)
{
    CommonVolume *v = session_lookup(volume);
    IfsExt2Inode parent;
    void *work = NULL, *callback_work = NULL;
    EnumerateState state = {0};
    IfsExt2Status result;
    int rc;
    if (!valid(v) || !entry) return IFS_FS_INVALID;
    work = scratch(v);
    callback_work = scratch(v);
    if (!work || !callback_work) {
        rc = IFS_FS_NO_MEMORY; goto done;
    }
    rc = resolve(v, path, &parent, NULL, NULL, work);
    if (rc) goto done;
    if (ifs_ext2_inode_type(&parent) != IFS_EXT2_NODE_DIRECTORY) {
        rc = IFS_FS_INVALID; goto done;
    }
    state.volume = v;
    state.entry = entry;
    state.skip = index;
    state.lookup_scratch = callback_work;
    state.result = IFS_FS_END;
    result = ifs_ext2_iterate_directory(&v->media.fs, &parent,
        enumerate_callback, &state, work, v->media.fs.block_size);
    if (state.found && result == IFS_EXT2_STOP) rc = state.result;
    else if (result == IFS_EXT2_OK) rc = IFS_FS_END;
    else rc = status(result);
done:
    unscratch(v, callback_work);
    unscratch(v, work);
    return rc;
}
static int guarded_directory_entry(void *volume, const char *path,
                           uint32_t index, IfsFsEntryV2 *entry)
{
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(directory_entry(volume,path,index,entry));
}


static int file_io(void *volume, const char *path, uint64_t offset,
                   void *buffer, uint32_t length, int write)
{
    CommonVolume *v = session_lookup(volume);
    IfsExt2Inode inode;
    ifs_ext2_u32 done = 0u;
    void *work;
    int rc;
    IfsExt2Status result;
    if (!valid(v) || (!buffer && length)) return IFS_FS_INVALID;
    if (write && !v->media.writable) return IFS_FS_ACCESS;
    work = scratch(v);
    if (!work) return IFS_FS_NO_MEMORY;
    rc = resolve(v, path, &inode, NULL, NULL, work);
    if (rc) goto finish;
    if (ifs_ext2_inode_type(&inode) != IFS_EXT2_NODE_REGULAR) {
        rc = IFS_FS_INVALID; goto finish;
    }
    if (offset > inode.size || length > inode.size - offset) {
        /* Reads outside the file are invalid; extending writes remain
         * unsupported until a qualified allocation transaction exists. */
        rc = write ? IFS_FS_UNSUPPORTED : IFS_FS_INVALID;
        goto finish;
    }
    if (write)
        result = engine()->write_existing(&v->media, inode.number, offset,
            buffer, length, work, v->media.fs.block_size, &done);
    else
        result = engine()->read(&v->media, inode.number, offset,
            buffer, length, work, v->media.fs.block_size, &done);
    rc = result != IFS_EXT2_OK ? status(result) :
        done == length ? IFS_FS_OK : IFS_FS_IO_ERROR;
finish:
    unscratch(v, work);
    return rc;
}
static int read_file(void *v, const char *path, uint64_t pos, void *b, uint32_t n)
{
    return file_io(v, path, pos, b, n, 0);
}
static int guarded_read_file(void *v, const char *path, uint64_t pos, void *b, uint32_t n)
{
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(read_file(v,path,pos,b,n));
}

#if !defined(IFS_EXT2_FIRMWARE_BUILD)
/* Bounded native EXT2 allocation for the formatter's classic 4 KiB
 * profile. Stage full blocks before writing, including allocation maps,
 * inode records, directory records and indirect blocks. Ordinary I/O
 * failures restore the attempted blocks; power-loss atomicity is not
 * claimed for this non-journalled filesystem. */
enum { ALLOC_BS=4096, ALLOC_PATCHES=96 };
typedef struct { uint32_t number; uint8_t *before,*after; int dirty; } AllocPatch;
typedef struct {
    CommonVolume *v;
    AllocPatch patches[ALLOC_PATCHES];
    uint8_t verified[16];
    unsigned count;
    uint32_t blocks,inodes,freed_blocks,freed_inodes,hint;
} AllocTxn;
static int native_reloc_state(AllocTxn *t,uint16_t state);
static int native_reloc_gdt(CommonVolume *v,const uint8_t gdt[ALLOC_BS]);
static int native_reloc_super(CommonVolume *v,const uint8_t primary[ALLOC_BS]);
static int native_reloc_transition(const AllocTxn *t,uint32_t block,
                                   int before,int after);
static int xattr_release_block(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                               uint32_t number);
static int xattr_read_inode_raw(CommonVolume *v,uint32_t inode,uint8_t raw[256u]);
static int xattr_inherit(AllocTxn *t,const uint8_t *parent_raw,
                         AllocPatch *child_inode,uint8_t *child_raw,
                         int directory);
static uint32_t alloc_u16(const uint8_t *p)
{return (uint32_t)p[0]|((uint32_t)p[1]<<8);}
static uint32_t alloc_u32(const uint8_t *p)
{return alloc_u16(p)|(alloc_u16(p+2)<<16);}
static void alloc_p16(uint8_t *p,uint32_t n)
{p[0]=(uint8_t)n;p[1]=(uint8_t)(n>>8);}
static void alloc_p32(uint8_t *p,uint32_t n)
{alloc_p16(p,n);alloc_p16(p+2,n>>16);}
static int xattr_block_valid(const uint8_t block[ALLOC_BS])
{
    if(ifs_ext2_validate_xattr_block(block,ALLOC_BS)!=IFS_EXT2_OK)return 0;
    uint32_t offset=IFS_EXT2_XATTR_HEADER_SIZE;
    while(alloc_u32(block+offset)){
        uint32_t name_bytes=block[offset],value_offset=alloc_u16(block+offset+2u);
        uint32_t value_bytes=alloc_u32(block+offset+8u),stored=alloc_u32(block+offset+12u);
        uint32_t expected=ifs_ext2_xattr_entry_hash(block+offset+16u,name_bytes,
                             value_bytes?block+value_offset:NULL,value_bytes);
        if(stored && stored!=expected)return 0;
        offset+=(16u+name_bytes+3u)&~3u;
    }
    uint32_t hash=0u;
    return ifs_ext2_xattr_block_hash(block,ALLOC_BS,&hash)==IFS_EXT2_OK &&
           alloc_u32(block+12u)==hash;
}
static int alloc_regular_raw(const uint8_t *raw)
{return (alloc_u16(raw)&0170000u)==0100000u;}
static uint64_t alloc_size_raw(const uint8_t *raw)
{
    uint64_t size=alloc_u32(raw+4u);
    if(alloc_regular_raw(raw))size|=(uint64_t)alloc_u32(raw+108u)<<32;
    return size;
}
static void alloc_set_size_raw(uint8_t *raw,uint64_t size)
{
    alloc_p32(raw+4u,(uint32_t)size);
    if(alloc_regular_raw(raw))alloc_p32(raw+108u,(uint32_t)(size>>32));
}
static void alloc_touch(CommonVolume *v,uint8_t *raw,int modified)
{
    if(!v->host.realtime_ns)return;
    uint64_t now=v->host.realtime_ns(v->host.context)/UINT64_C(1000000000);
    if(now>UINT32_MAX)return;
    alloc_p32(raw+12u,(uint32_t)now);
    if(modified)alloc_p32(raw+16u,(uint32_t)now);
}
static int alloc_geometry_state(CommonVolume *v,int recovering)
{
    if(!mounted_session(v))return IFS_FS_INVALID;
    if(v->mutation_fault)return IFS_FS_IO_ERROR;
    const IfsExt2Volume *f=&v->media.fs;
    if(f->block_size!=ALLOC_BS || f->inode_size!=256u ||
       f->first_data_block || f->blocks_per_group!=32768u ||
       f->inodes_per_group!=1024u || f->group_count>128u ||
       f->descriptor_size!=32u ||
       (f->feature_compat&~IFS_EXT2_FEATURE_COMPAT_EXT_ATTR) ||
       f->feature_incompat!=2u || f->feature_ro_compat!=2u ||
       (f->state!=1u && !(recovering && f->state==2u)) ||
       f->super.first_inode!=11u ||
       v->host.logical_sector_bytes>ALLOC_BS)return IFS_FS_UNSUPPORTED;
    return IFS_FS_OK;
}
static int alloc_geometry(CommonVolume *v)
{return alloc_geometry_state(v,0);}
static int alloc_profile(CommonVolume *v)
{
    const int rc=alloc_geometry(v);
    if(rc!=IFS_FS_OK)return rc;
    if(!v->media.writable || (v->host.capabilities&IFS_FS_HOST_READ_ONLY))
        return IFS_FS_ACCESS;
    return IFS_FS_OK;
}
/* A clean mke2fs sparse-super volume has a different inode density,
 * backup policy and reserved GDT area. Qualify namespace changes here.
 * Recovery, resize, defrag and raw attribute walkers retain their own
 * original bounds and never infer those offsets from a read-only probe. */
static int sparse_layout(const CommonVolume *v)
{return (v->media.fs.feature_ro_compat&IFS_EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER)!=0;}
static int namespace_profile(CommonVolume *v)
{
    int rc=alloc_profile(v);
    if(rc!=IFS_FS_UNSUPPORTED || !sparse_layout(v))return rc;
    const IfsExt2Volume *f=&v->media.fs;
    if(f->block_size!=ALLOC_BS || f->inode_size!=256u ||
       f->first_data_block || f->blocks_per_group!=32768u ||
       !f->group_count || f->group_count>128u || f->descriptor_size!=32u ||
       f->inodes_per_group<16u || f->inodes_per_group>32768u ||
       f->inodes_per_group%16u || f->total_inodes!=f->group_count*f->inodes_per_group ||
       f->super.inode_table_blocks_per_group!=f->inodes_per_group/16u ||
       (f->feature_compat&~0x38u) || f->feature_incompat!=2u ||
       f->feature_ro_compat!=3u || f->super.first_inode!=11u ||
       f->state!=1u || v->host.logical_sector_bytes>ALLOC_BS)
        return IFS_FS_UNSUPPORTED;
    if(!v->media.writable || (v->host.capabilities&IFS_FS_HOST_READ_ONLY) ||
       !(v->host.capabilities&IFS_FS_HOST_EXCLUSIVE) ||
       !(v->host.capabilities&IFS_FS_HOST_DURABLE))return IFS_FS_ACCESS;
    return IFS_FS_OK;
}
static int sparse_copy_group(uint32_t group)
{
    if(group<=1u)return 1;
    for(uint32_t divisor=3;divisor<=7;divisor+=2){
        uint32_t n=group;
        while(!(n%divisor))n/=divisor;
        if(n==1)return 1;
    }
    return 0;
}
/* All allocated/dirty payload blocks pass through alloc_group, which
 * stages the single primary descriptor block before any reference. */
static uint32_t group_map(const AllocTxn *t,uint32_t group,unsigned inode)
{
    if(!sparse_layout(t->v))return group*32768u+2u+inode;
    for(unsigned i=0;i<t->count;++i)
        if(t->patches[i].number==1u)
            return alloc_u32(t->patches[i].before+group*32u+inode*4u);
    return UINT32_MAX;
}
static int alloc_control(const AllocTxn *t,uint32_t block)
{
    return block<=1u || block==group_map(t,block/32768u,0u) ||
           block==group_map(t,block/32768u,1u);
}
static void alloc_release(AllocTxn *t)
{
    for(unsigned i=0;i<t->count;++i)
        t->v->host.release(t->v->host.context,t->patches[i].before);
}
static int alloc_patch(AllocTxn *t,uint32_t number,AllocPatch **out)
{
    if(number>=t->v->media.fs.total_blocks)return IFS_FS_CORRUPT;
    for(unsigned i=0;i<t->count;++i)
        if(t->patches[i].number==number){*out=&t->patches[i];return IFS_FS_OK;}
    if(t->count>=ALLOC_PATCHES)return IFS_FS_NO_MEMORY;
    const IfsFsHostRuntimeV2 *h=&t->v->host;
    uint8_t *p=h->allocate(h->context,2u*ALLOC_BS);
    if(!p)return IFS_FS_NO_MEMORY;
    int rc=ifs_fs_host_read_bytes_v2(h,(uint64_t)number*ALLOC_BS,p,ALLOC_BS);
    if(rc!=IFS_FS_OK){h->release(h->context,p);return rc;}
    memcpy(p+ALLOC_BS,p,ALLOC_BS);
    AllocPatch *a=&t->patches[t->count++];
    *a=(AllocPatch){.number=number,.before=p,.after=p+ALLOC_BS};
    *out=a;return IFS_FS_OK;
}
static int alloc_commit(AllocTxn *t)
{
    CommonVolume *v=t->v;
    const IfsFsHostRuntimeV2 *h=&v->host;
    int rc=IFS_FS_OK;
    if(t->blocks>v->media.fs.free_blocks ||
       t->inodes>v->media.fs.super.free_inodes_count)return IFS_FS_CORRUPT;
    rc=native_reloc_state(t,2u);
    if(rc!=IFS_FS_OK){
        /* Only the dirty markers have been touched. Restore the clean
         * state on every copy before allowing further operations. */
        if(v->media.fs.state!=1u || native_reloc_state(t,1u)!=IFS_FS_OK)
            v->mutation_fault=1;
        return rc;
    }
    /* Replacement payload must be durable before ownership or an inode
     * pointer can expose it. */
    for(unsigned i=0;i<t->count;++i) {
        AllocPatch *p=&t->patches[i];
        if(!p->dirty || !native_reloc_transition(t,p->number,0,1))continue;
        if(p->number==0u)alloc_p16(p->after+1024u+58u,2u);
        if(h->cancelled && h->cancelled(h->context)){rc=IFS_FS_BUSY;break;}
        rc=ifs_fs_host_write_bytes_v2(h,(uint64_t)p->number*ALLOC_BS,p->after,ALLOC_BS);
        if(rc!=IFS_FS_OK)break;
    }
    if(rc==IFS_FS_OK && h->flush(h->context)!=0)rc=IFS_FS_IO_ERROR;
    /* Allocation maps and counters precede all newly reachable inode and
     * directory pointers.  An interruption here can leak ownership, which
     * native recovery reconstructs, but cannot expose unallocated data. */
    for(unsigned i=0u;rc==IFS_FS_OK && (t->blocks || t->inodes) && i<t->count;++i){
        AllocPatch *p=&t->patches[i];
        if(!p->dirty || !alloc_control(t,p->number))continue;
        if(p->number==0u)alloc_p16(p->after+1024u+58u,2u);
        rc=ifs_fs_host_write_bytes_v2(h,(uint64_t)p->number*ALLOC_BS,p->after,ALLOC_BS);
        if(rc!=IFS_FS_OK)break;
        if(p->number==1u)rc=native_reloc_gdt(v,p->after);
        if(p->number==0u)rc=native_reloc_super(v,p->after);
    }
    if(rc==IFS_FS_OK && h->flush(h->context)!=0)rc=IFS_FS_IO_ERROR;
    for(unsigned i=0u;rc==IFS_FS_OK && i<t->count;++i){
        AllocPatch *p=&t->patches[i];
        if(!p->dirty || native_reloc_transition(t,p->number,0,1) ||
           native_reloc_transition(t,p->number,1,0) ||
           alloc_control(t,p->number))continue;
        rc=ifs_fs_host_write_bytes_v2(h,(uint64_t)p->number*ALLOC_BS,p->after,ALLOC_BS);
    }
    if(rc==IFS_FS_OK && h->flush(h->context)!=0)rc=IFS_FS_IO_ERROR;
    /* Once no inode or directory pointer can reach released storage, publish
     * the deallocation maps and their counters. */
    for(unsigned i=0u;rc==IFS_FS_OK && (t->freed_blocks || t->freed_inodes) &&
                         i<t->count;++i){
        AllocPatch *p=&t->patches[i];
        if(!p->dirty || !alloc_control(t,p->number))continue;
        rc=ifs_fs_host_write_bytes_v2(h,(uint64_t)p->number*ALLOC_BS,p->after,ALLOC_BS);
        if(rc!=IFS_FS_OK)break;
        if(p->number==1u)rc=native_reloc_gdt(v,p->after);
        if(p->number==0u)rc=native_reloc_super(v,p->after);
    }
    if(rc==IFS_FS_OK && h->flush(h->context)!=0)rc=IFS_FS_IO_ERROR;
    if(rc==IFS_FS_OK)rc=native_reloc_state(t,1u);
    if(rc!=IFS_FS_OK) {
        int bad=0;
        for(unsigned i=0u;i<t->count;++i){
            AllocPatch *p=&t->patches[i];
            if(p->dirty && ifs_fs_host_write_bytes_v2(h,(uint64_t)p->number*ALLOC_BS,
                                      p->before,ALLOC_BS)!=IFS_FS_OK)bad=1;
        }
        for(unsigned i=0u;i<t->count;++i){
            AllocPatch *p=&t->patches[i];
            if(!p->dirty)continue;
            if(p->number==1u && native_reloc_gdt(v,p->before)!=IFS_FS_OK)bad=1;
            if(p->number==0u && native_reloc_super(v,p->before)!=IFS_FS_OK)bad=1;
        }
        if(h->flush(h->context)!=0)bad=1;
        if(!bad && native_reloc_state(t,1u)!=IFS_FS_OK)bad=1;
        if(bad)v->mutation_fault=1;
        return rc;
    }
    v->media.fs.free_blocks=v->media.fs.free_blocks-t->blocks+t->freed_blocks;
    v->media.fs.super.free_blocks_count=
        v->media.fs.super.free_blocks_count-t->blocks+t->freed_blocks;
    v->media.fs.super.free_inodes_count=
        v->media.fs.super.free_inodes_count-t->inodes+t->freed_inodes;
    v->allocation_hint=t->hint;
    return IFS_FS_OK;
}
static int native_reloc_state(AllocTxn *t,uint16_t state)
{
    const IfsFsHostRuntimeV2 *h=&t->v->host;
    uint8_t raw[1024u];
    /* Linux maintains the live counters and state in the primary.
     * Groups without superblocks can start with a live allocation map. */
    const uint32_t copies=sparse_layout(t->v)?1u:t->v->media.fs.group_count;
    for(uint32_t g=0u;g<copies;++g){
        uint64_t at=g?(uint64_t)g*32768u*ALLOC_BS:1024u;
        int rc=ifs_fs_host_read_bytes_v2(h,at,raw,sizeof(raw));
        if(rc!=IFS_FS_OK)return rc;
        alloc_p16(raw+58u,state);
        rc=ifs_fs_host_write_bytes_v2(h,at,raw,sizeof(raw));
        if(rc!=IFS_FS_OK)return rc;
    }
    return h->flush(h->context)==0?IFS_FS_OK:IFS_FS_IO_ERROR;
}
static int native_reloc_gdt(CommonVolume *v,const uint8_t gdt[ALLOC_BS])
{
    if(sparse_layout(v))return IFS_FS_OK;
    const IfsFsHostRuntimeV2 *h=&v->host;
    for(uint32_t g=1u;g<v->media.fs.group_count;++g){
        int rc=ifs_fs_host_write_bytes_v2(h,
            ((uint64_t)g*32768u+1u)*ALLOC_BS,gdt,ALLOC_BS);
        if(rc!=IFS_FS_OK)return rc;
    }
    return IFS_FS_OK;
}
static int native_reloc_super(CommonVolume *v,const uint8_t primary[ALLOC_BS])
{
    if(sparse_layout(v))return IFS_FS_OK;
    const IfsFsHostRuntimeV2 *h=&v->host;uint8_t backup[1024u];
    for(uint32_t g=1u;g<v->media.fs.group_count;++g){
        uint64_t at=(uint64_t)g*32768u*ALLOC_BS;
        int rc=ifs_fs_host_read_bytes_v2(h,at,backup,sizeof(backup));
        if(rc!=IFS_FS_OK)return rc;
        memcpy(backup+12u,primary+1024u+12u,8u);
        memcpy(backup+92u,primary+1024u+92u,12u);
        rc=ifs_fs_host_write_bytes_v2(h,at,backup,sizeof(backup));
        if(rc!=IFS_FS_OK)return rc;
    }
    return IFS_FS_OK;
}
static int native_reloc_transition(const AllocTxn *t,uint32_t block,
                                   int before,int after)
{
    const uint32_t bitmap=group_map(t,block/32768u,0u),bit=block%32768u;
    for(unsigned i=0u;i<t->count;++i){
        const AllocPatch *p=&t->patches[i];
        if(p->number!=bitmap)continue;
        int a=(p->before[bit/8u]&(1u<<(bit%8u)))!=0u;
        int b=(p->after[bit/8u]&(1u<<(bit%8u)))!=0u;
        return a==before && b==after;
    }
    return 0;
}
/* Conventional ext2 has no journal.  Publish replacement data before a
 * union allocation bitmap, then publish inode/indirect references, and
 * retire source ownership last.  The native ERROR state remains visible
 * across interruption until recovery reconstructs ownership. */
static int native_reloc_commit(AllocTxn *t)
{
    CommonVolume *v=t->v;const IfsFsHostRuntimeV2 *h=&v->host;
    uint8_t both[ALLOC_BS];int rc=native_reloc_state(t,2u);
    if(rc!=IFS_FS_OK)goto fail;
    for(unsigned i=0u;i<t->count;++i){
        AllocPatch *p=&t->patches[i];
        if(!p->dirty || !native_reloc_transition(t,p->number,0,1))continue;
        rc=ifs_fs_host_write_bytes_v2(h,(uint64_t)p->number*ALLOC_BS,p->after,ALLOC_BS);
        if(rc!=IFS_FS_OK)goto fail;
    }
    for(unsigned i=0u;i<t->count;++i){
        AllocPatch *p=&t->patches[i];
        if(!p->dirty || p->number%32768u!=2u)continue;
        for(uint32_t n=0u;n<ALLOC_BS;++n)both[n]=p->before[n]|p->after[n];
        rc=ifs_fs_host_write_bytes_v2(h,(uint64_t)p->number*ALLOC_BS,both,ALLOC_BS);
        if(rc!=IFS_FS_OK)goto fail;
    }
    if(h->flush(h->context)!=0){rc=IFS_FS_IO_ERROR;goto fail;}
    for(unsigned i=0u;i<t->count;++i){
        AllocPatch *p=&t->patches[i];
        if(!p->dirty || p->number==1u || p->number%32768u==2u ||
           native_reloc_transition(t,p->number,0,1))continue;
        rc=ifs_fs_host_write_bytes_v2(h,(uint64_t)p->number*ALLOC_BS,p->after,ALLOC_BS);
        if(rc!=IFS_FS_OK)goto fail;
    }
    if(h->flush(h->context)!=0){rc=IFS_FS_IO_ERROR;goto fail;}
    for(unsigned i=0u;i<t->count;++i){
        AllocPatch *p=&t->patches[i];
        if(!p->dirty || (p->number!=1u && p->number%32768u!=2u))continue;
        rc=ifs_fs_host_write_bytes_v2(h,(uint64_t)p->number*ALLOC_BS,p->after,ALLOC_BS);
        if(rc!=IFS_FS_OK)goto fail;
        if(p->number==1u){rc=native_reloc_gdt(v,p->after);if(rc!=IFS_FS_OK)goto fail;}
    }
    if(h->flush(h->context)!=0){rc=IFS_FS_IO_ERROR;goto fail;}
    rc=native_reloc_state(t,1u);if(rc!=IFS_FS_OK)goto fail;
    return IFS_FS_OK;
fail:
    v->mutation_fault=1;return rc;
}
/* Legacy volumes keep their UUID-bound redo replay so an older interrupted
 * transaction can be completed; conventional volumes use native ordering. */
static int ej_commit(AllocTxn *t)
{
    CommonVolume *v=t->v;
    const IfsFsHostRuntimeV2 *h=&v->host;
    uint8_t sb[EJ_BS],header[EJ_BS];uint32_t total=0u,count=0u;
    if(t->blocks || t->inodes)return IFS_FS_CORRUPT;
    int rc=ej_load(h,sb,header,&total);
    if(rc==IFS_FS_NOT_FOUND)return native_reloc_commit(t);
    if(rc!=IFS_FS_OK)return rc;
    if(ej_u32(header+12u))return IFS_FS_CORRUPT;
    for(unsigned i=0u;i<t->count;++i)if(t->patches[i].dirty)++count;
    rc=ej_header(header,total,sb+1024u+104u,count);if(rc!=IFS_FS_OK)return rc;
    uint32_t index=0u;
    for(unsigned i=0u;i<t->count;++i) {
        AllocPatch *p=&t->patches[i];if(!p->dirty)continue;
        uint8_t *record=header+EJ_RECORD+index*36u;
        ej_p32(record,p->number);
        rc=ej_hash(p->after,EJ_BS,record+4u);if(rc!=IFS_FS_OK)return rc;
        ++index;
    }
    rc=ej_targets(header,total);if(rc!=IFS_FS_OK)return rc;
    if(h->cancelled && h->cancelled(h->context))return IFS_FS_BUSY;
    index=0u;
    for(unsigned i=0u;i<t->count;++i) {
        AllocPatch *p=&t->patches[i];if(!p->dirty)continue;
        rc=jwrite(h,total+2u+index++,p->after);if(rc!=IFS_FS_OK)goto fail;
    }
    rc=jflush(h);if(rc!=IFS_FS_OK)goto fail;
    rc=ej_seal(header);if(rc!=IFS_FS_OK)goto fail;
    rc=ej_publish(h,total,header);if(rc!=IFS_FS_OK)goto fail;
    rc=ej_checkpoint(h,total,sb,header);if(rc!=IFS_FS_OK)goto fail;
    return IFS_FS_OK;
fail:
    v->mutation_fault=1;return rc;
}

static uint32_t group_prefix(const IfsExt2Volume *f,const uint8_t *d,uint32_t group)
{return alloc_u32(d+8u)-group*32768u+f->super.inode_table_blocks_per_group;}

/* Check both bitmaps including the reserved GDT, padding bits, inode
 * table and group counters before touching an mke2fs allocation group. */
static int sparse_group(AllocTxn *t,uint32_t group,const uint8_t *d,uint32_t span)
{
    const IfsExt2Volume *f=&t->v->media.fs;
    const uint8_t mask=(uint8_t)(1u<<(group%8u));
    if(t->verified[group/8u]&mask)return IFS_FS_OK;
    AllocPatch *sb;
    int rc=alloc_patch(t,0u,&sb);if(rc)return rc;
    const uint8_t *super=sb->before+1024u;
    const uint32_t reserved=alloc_u16(super+206u);
    if(alloc_u16(super+56u)!=0xef53u || alloc_u16(super+58u)!=1u ||
       alloc_u32(super+12u)!=f->free_blocks ||
       alloc_u32(super+16u)!=f->super.free_inodes_count ||
       (reserved && !(f->feature_compat&0x10u)) || reserved>1024u)
        return IFS_FS_CORRUPT;
    const uint32_t head=sparse_copy_group(group)?2u+reserved:0u;
    const uint32_t bitmap=group*32768u+head;
    const uint32_t prefix=head+2u+f->super.inode_table_blocks_per_group;
    if(span<=prefix || alloc_u32(d)!=bitmap || alloc_u32(d+4)!=bitmap+1u ||
       alloc_u32(d+8)!=bitmap+2u || alloc_u16(d+16u)>f->inodes_per_group ||
       (alloc_u16(d+18u)&~4u))return IFS_FS_CORRUPT;
    for(unsigned inode=0;inode<2;++inode){
        AllocPatch *map;
        rc=alloc_patch(t,bitmap+inode,&map);if(rc)return rc;
        uint32_t free_count=0;
        uint32_t lo=inode?(group?0u:10u):prefix;
        uint32_t hi=inode?f->inodes_per_group:span;
        for(uint32_t k=0;k<32768u;++k){
            if(map->before[k/8u]&(1u<<(k%8u)))continue;
            if(k<lo || k>=hi)return IFS_FS_CORRUPT;
            ++free_count;
        }
        if(free_count!=alloc_u16(d+12u+inode*2u))return IFS_FS_CORRUPT;
    }
    t->verified[group/8u]|=mask;
    return IFS_FS_OK;
}

/* Validate primary descriptors against the exact native formatter
 * layout, and require reserved metadata bits to remain allocated. */
static int alloc_group(AllocTxn *t,uint32_t group,AllocPatch **gdt,
                        uint8_t **d,uint32_t *span)
{
    const IfsExt2Volume *f=&t->v->media.fs;
    if(group>=f->group_count)return IFS_FS_CORRUPT;
    int rc=alloc_patch(t,1u,gdt);if(rc!=IFS_FS_OK)return rc;
    *d=(*gdt)->after+group*32u;
    const uint32_t base=group*32768u;
    uint64_t left=f->total_blocks-base;
    *span=left>32768u?32768u:(uint32_t)left;
    if(sparse_layout(t->v))return sparse_group(t,group,*d,*span);
    if(*span<=68u || alloc_u32(*d)!=base+2u ||
       alloc_u32(*d+4)!=base+3u || alloc_u32(*d+8)!=base+4u ||
       alloc_u16(*d+12)>*span-68u || alloc_u16(*d+14)>1024u)
        return IFS_FS_CORRUPT;
    return IFS_FS_OK;
}
static int alloc_new(AllocTxn *t,int inode,uint32_t *number)
{
    const IfsExt2Volume *f=&t->v->media.fs;
    const uint32_t groups=f->group_count;
    const uint32_t start=inode?0u:t->hint/32768u;
    for(uint32_t i=0;i<groups;++i) {
        const uint32_t g=(start+i)%groups;
        AllocPatch *gd,*map,*sb;uint8_t *d;uint32_t span;
        int rc=alloc_group(t,g,&gd,&d,&span);if(rc!=IFS_FS_OK)return rc;
        uint32_t count=alloc_u16(d+(inode?14u:12u));
        if(!count)continue;
        rc=alloc_patch(t,alloc_u32(d+(inode?4u:0u)),&map);
        if(rc!=IFS_FS_OK)return rc;
        uint32_t lo=inode?(g?0u:10u):group_prefix(f,d,g);
        uint32_t hi=inode?f->inodes_per_group:span;
        for(uint32_t k=0;k<lo;++k)
            if(!(map->after[k/8u]&(1u<<(k%8u))))return IFS_FS_CORRUPT;
        uint32_t first=!inode && g==start && t->hint%32768u>=lo &&
                       t->hint%32768u<hi?t->hint%32768u:lo;
        for(uint32_t j=0;j<hi-lo;++j) {
            const uint32_t k=lo+(first-lo+j)%(hi-lo);
            uint8_t mask=(uint8_t)(1u<<(k%8u));
            if(map->after[k/8u]&mask)continue;
            rc=alloc_patch(t,0,&sb);if(rc!=IFS_FS_OK)return rc;
            uint8_t *total=sb->after+1024u+(inode?16u:12u);
            if(!alloc_u32(total))return IFS_FS_CORRUPT;
            map->after[k/8u]|=mask;map->dirty=1;
            alloc_p16(d+(inode?14u:12u),count-1u);gd->dirty=1;
            alloc_p32(total,alloc_u32(total)-1u);sb->dirty=1;
            if(inode){*number=g*f->inodes_per_group+k+1u;++t->inodes;}
            else {
                *number=g*32768u+k;t->hint=*number+1u;++t->blocks;
                AllocPatch *p;rc=alloc_patch(t,*number,&p);
                if(rc!=IFS_FS_OK)return rc;
                memset(p->after,0,ALLOC_BS);p->dirty=1;
            }
            return IFS_FS_OK;
        }
        return IFS_FS_CORRUPT; /* descriptor free count disagrees */
    }
    return IFS_FS_NO_SPACE;
}
static int alloc_inode(AllocTxn *t,uint32_t n,AllocPatch **p,uint8_t **raw)
{
    if(!n || n>t->v->media.fs.total_inodes)return IFS_FS_CORRUPT;
    const uint32_t ipg=t->v->media.fs.inodes_per_group;
    const uint32_t g=(n-1u)/ipg,k=(n-1u)%ipg;
    AllocPatch *gd;uint8_t *d;uint32_t span;
    int rc=alloc_group(t,g,&gd,&d,&span);if(rc!=IFS_FS_OK)return rc;
    if(sparse_layout(t->v)){
        if(n<11u && n!=2u)return IFS_FS_CORRUPT;
        AllocPatch *allocated;
        rc=alloc_patch(t,alloc_u32(d+4u),&allocated);if(rc)return rc;
        if(!(allocated->after[k/8u]&(1u<<(k%8u))))return IFS_FS_CORRUPT;
    }
    rc=alloc_patch(t,alloc_u32(d+8)+k/16u,p);
    if(rc==IFS_FS_OK)*raw=(*p)->after+(k%16u)*256u;
    return rc;
}
static int alloc_checked(AllocTxn *t,uint32_t n,AllocPatch **out)
{
    const IfsExt2Volume *f=&t->v->media.fs;
    if(n>=f->total_blocks)return IFS_FS_CORRUPT;
    AllocPatch *gd,*map;uint8_t *d;uint32_t span;
    int rc=alloc_group(t,n/32768u,&gd,&d,&span);if(rc!=IFS_FS_OK)return rc;
    rc=alloc_patch(t,alloc_u32(d),&map);if(rc!=IFS_FS_OK)return rc;
    uint32_t k=n%32768u;
    if(k<group_prefix(f,d,n/32768u))return IFS_FS_CORRUPT;
    if(!(map->after[k/8u]&(1u<<(k%8u))))return IFS_FS_CORRUPT;
    return alloc_patch(t,n,out);
}
static int alloc_free_block(AllocTxn *t,uint32_t n)
{
    const IfsExt2Volume *f=&t->v->media.fs;
    if(n>=f->total_blocks)return IFS_FS_CORRUPT;
    AllocPatch *gd,*map,*sb;uint8_t *d;uint32_t span;
    int rc=alloc_group(t,n/32768u,&gd,&d,&span);if(rc!=IFS_FS_OK)return rc;
    const uint32_t k=n%32768u;
    uint32_t prefix=group_prefix(f,d,n/32768u);
    if(k<prefix || k>=span)return IFS_FS_CORRUPT;
    rc=alloc_patch(t,alloc_u32(d),&map);if(rc!=IFS_FS_OK)return rc;
    const uint8_t mask=(uint8_t)(1u<<(k%8u));
    if(!(map->after[k/8u]&mask) || alloc_u16(d+12u)>=span-prefix)
        return IFS_FS_CORRUPT;
    rc=alloc_patch(t,0u,&sb);if(rc!=IFS_FS_OK)return rc;
    uint32_t total=alloc_u32(sb->after+1024u+12u);
    if(total>=f->total_blocks)return IFS_FS_CORRUPT;
    map->after[k/8u]&=(uint8_t)~mask;map->dirty=1;
    alloc_p16(d+12u,alloc_u16(d+12u)+1u);gd->dirty=1;
    alloc_p32(sb->after+1024u+12u,total+1u);sb->dirty=1;
    ++t->freed_blocks;return IFS_FS_OK;
}
static int alloc_free_inode(AllocTxn *t,uint32_t n,int directory)
{
    if(n<11u || n>t->v->media.fs.total_inodes)return IFS_FS_CORRUPT;
    const uint32_t ipg=t->v->media.fs.inodes_per_group;
    const uint32_t g=(n-1u)/ipg,k=(n-1u)%ipg;
    AllocPatch *gd,*map,*sb;uint8_t *d;uint32_t span;
    int rc=alloc_group(t,g,&gd,&d,&span);if(rc!=IFS_FS_OK)return rc;
    rc=alloc_patch(t,alloc_u32(d+4u),&map);if(rc!=IFS_FS_OK)return rc;
    const uint8_t mask=(uint8_t)(1u<<(k%8u));
    if(!(map->after[k/8u]&mask) || alloc_u16(d+14u)>=ipg)
        return IFS_FS_CORRUPT;
    uint32_t dirs=alloc_u16(d+16u);
    if(directory && !dirs)return IFS_FS_CORRUPT;
    rc=alloc_patch(t,0u,&sb);if(rc!=IFS_FS_OK)return rc;
    uint32_t total=alloc_u32(sb->after+1024u+16u);
    if(total>=t->v->media.fs.total_inodes)return IFS_FS_CORRUPT;
    map->after[k/8u]&=(uint8_t)~mask;map->dirty=1;
    alloc_p16(d+14u,alloc_u16(d+14u)+1u);
    if(directory)alloc_p16(d+16u,dirs-1u);
    gd->dirty=1;
    alloc_p32(sb->after+1024u+16u,total+1u);sb->dirty=1;
    ++t->freed_inodes;return IFS_FS_OK;
}
/* Allocate through the canonical direct/single/double/triple path.
 * i_blocks counts both data and indirect sectors, not logical length. */
static int alloc_data(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                     uint32_t logical,AllocPatch **out)
{
    IfsExt2BlockPath path;
    IfsExt2Status st=ifs_ext2_block_to_path(ALLOC_BS,logical,&path);
    if(st!=IFS_EXT2_OK || !path.depth || path.depth>4u)return IFS_FS_UNSUPPORTED;
    AllocPatch *owner=ip;
    uint8_t *ptr=raw+40u+4u*path.offsets[0];
    for(unsigned level=0;level<path.depth;++level) {
        uint32_t n=alloc_u32(ptr);
        if(!n) {
            int rc=alloc_new(t,0,&n);if(rc!=IFS_FS_OK)return rc;
            if(alloc_u32(raw+28)>UINT32_MAX-8u)return IFS_FS_NO_SPACE;
            alloc_p32(raw+28,alloc_u32(raw+28)+8u);ip->dirty=1;
            alloc_p32(ptr,n);owner->dirty=1;
        }
        AllocPatch *block;
        int rc=alloc_checked(t,n,&block);if(rc!=IFS_FS_OK)return rc;
        if(level+1u==path.depth){*out=block;return IFS_FS_OK;}
        owner=block;ptr=block->after+4u*path.offsets[level+1u];
    }
    return IFS_FS_CORRUPT;
}
static int alloc_release_logical(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                                 uint32_t logical)
{
    IfsExt2BlockPath path;
    if(ifs_ext2_block_to_path(ALLOC_BS,logical,&path)!=IFS_EXT2_OK ||
       !path.depth || path.depth>4u)return IFS_FS_UNSUPPORTED;
    AllocPatch *owners[4]={0},*blocks[4]={0};
    uint8_t *pointers[4]={0};uint32_t numbers[4]={0};
    AllocPatch *owner=ip;uint8_t *ptr=raw+40u+4u*path.offsets[0];
    for(unsigned level=0u;level<path.depth;++level){
        const uint32_t n=alloc_u32(ptr);
        if(!n)return IFS_FS_OK; /* sparse file hole */
        owners[level]=owner;pointers[level]=ptr;numbers[level]=n;
        int rc=alloc_checked(t,n,&blocks[level]);if(rc!=IFS_FS_OK)return rc;
        if(level+1u<path.depth){
            owner=blocks[level];ptr=owner->after+4u*path.offsets[level+1u];
        }
    }
    alloc_p32(pointers[path.depth-1u],0u);owners[path.depth-1u]->dirty=1;
    int rc=alloc_free_block(t,numbers[path.depth-1u]);if(rc!=IFS_FS_OK)return rc;
    uint32_t sectors=alloc_u32(raw+28u);
    if(sectors<8u)return IFS_FS_CORRUPT;
    sectors-=8u;alloc_p32(raw+28u,sectors);ip->dirty=1;
    for(int level=(int)path.depth-2;level>=0;--level){
        int empty=1;
        for(uint32_t i=0u;i<ALLOC_BS;i+=4u)
            if(alloc_u32(blocks[level]->after+i)){empty=0;break;}
        if(!empty)break;
        alloc_p32(pointers[level],0u);owners[level]->dirty=1;
        rc=alloc_free_block(t,numbers[level]);if(rc!=IFS_FS_OK)return rc;
        if(sectors<8u)return IFS_FS_CORRUPT;
        sectors-=8u;alloc_p32(raw+28u,sectors);ip->dirty=1;
    }
    return IFS_FS_OK;
}
static int alloc_lookup_logical(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                                uint32_t logical,AllocPatch **out)
{
    IfsExt2BlockPath path;
    if(ifs_ext2_block_to_path(ALLOC_BS,logical,&path)!=IFS_EXT2_OK ||
       !path.depth || path.depth>4u)return IFS_FS_UNSUPPORTED;
    AllocPatch *owner=ip;uint8_t *ptr=raw+40u+4u*path.offsets[0];
    *out=NULL;
    for(unsigned level=0u;level<path.depth;++level){
        uint32_t n=alloc_u32(ptr);if(!n)return IFS_FS_OK;
        AllocPatch *block;int rc=alloc_checked(t,n,&block);if(rc!=IFS_FS_OK)return rc;
        if(level+1u==path.depth){*out=block;return IFS_FS_OK;}
        owner=block;ptr=owner->after+4u*path.offsets[level+1u];
    }
    return IFS_FS_CORRUPT;
}
static int alloc_shrink_inode(CommonVolume *v,uint32_t number,uint64_t minimum)
{
    for(;;){
        AllocTxn t={.v=v,.hint=v->allocation_hint};
        AllocPatch *ip;uint8_t *raw;
        int rc=alloc_inode(&t,number,&ip,&raw);if(rc!=IFS_FS_OK){alloc_release(&t);return rc;}
        if((!alloc_regular_raw(raw) && alloc_u32(raw+108u)) ||
           alloc_u32(raw+112u)){
            alloc_release(&t);return IFS_FS_UNSUPPORTED;
        }
        uint64_t size=alloc_size_raw(raw);
        if(size<=minimum){alloc_release(&t);return size==minimum?IFS_FS_OK:IFS_FS_CORRUPT;}
        uint64_t blocks=(size+ALLOC_BS-1u)/ALLOC_BS;
        uint64_t floor=(minimum+ALLOC_BS-1u)/ALLOC_BS;
        if(blocks>UINT32_MAX){alloc_release(&t);return IFS_FS_UNSUPPORTED;}
        uint32_t take=(uint32_t)(blocks-floor);if(take>16u)take=16u;
        for(uint32_t i=0u;i<take;++i){
            rc=alloc_release_logical(&t,ip,raw,(uint32_t)(blocks-1u-i));
            if(rc!=IFS_FS_OK)break;
        }
        if(rc==IFS_FS_OK){
            uint64_t left=blocks-take;
            if(left==floor && minimum%ALLOC_BS){
                AllocPatch *tail=NULL;
                rc=alloc_lookup_logical(&t,ip,raw,(uint32_t)(floor-1u),&tail);
                if(rc==IFS_FS_OK && tail){
                    memset(tail->after+minimum%ALLOC_BS,0,
                           ALLOC_BS-minimum%ALLOC_BS);tail->dirty=1;
                }
            }
            if(rc!=IFS_FS_OK){alloc_release(&t);return rc;}
            alloc_set_size_raw(raw,left==floor?minimum:left*ALLOC_BS);
            alloc_touch(v,raw,1);ip->dirty=1;
            rc=alloc_commit(&t);
        }
        alloc_release(&t);if(rc!=IFS_FS_OK)return rc;
    }
}
static int alloc_parent(CommonVolume *v,const char *path,IfsExt2Inode *parent,
                        const char **name,uint32_t *name_bytes,void *work)
{
    if(!path || path[0]!='/' || !path[1])return IFS_FS_INVALID;
    size_t length=0u;while(length<4096u && path[length])++length;
    if(length==4096u)return IFS_FS_INVALID;
    const char *last=strrchr(path,'/');
    if(!last || !last[1] || !strcmp(last+1,".") || !strcmp(last+1,".."))
        return IFS_FS_INVALID;
    size_t leaf=length-(size_t)(last+1-path);
    if(!leaf || leaf>IFS_EXT2_MAX_NAME_LENGTH)return IFS_FS_INVALID;
    char parent_path[4096];size_t prefix=(size_t)(last-path);
    if(!prefix){parent_path[0]='/';parent_path[1]=0;}
    else {memcpy(parent_path,path,prefix);parent_path[prefix]=0;}
    int rc=resolve(v,parent_path,parent,NULL,NULL,work);if(rc!=IFS_FS_OK)return rc;
    if(ifs_ext2_inode_type(parent)!=IFS_EXT2_NODE_DIRECTORY)return IFS_FS_INVALID;
    *name=last+1;*name_bytes=(uint32_t)leaf;return IFS_FS_OK;
}
static int alloc_create(void *volume,const char *path,uint32_t type)
{
    CommonVolume *v=session_lookup(volume);
    int rc=namespace_profile(v);if(rc!=IFS_FS_OK)return rc;
    if(v->reloc_plan)return IFS_FS_BUSY;
    const int directory=type==IFS_FS_ENTRY_DIRECTORY;
    uint32_t mode=0u;uint8_t dir_type=0u;
    switch(type){
    case IFS_FS_ENTRY_FILE:mode=0100644u;dir_type=1u;break;
    case IFS_FS_ENTRY_DIRECTORY:mode=0040755u;dir_type=2u;break;
    case IFS_FS_ENTRY_CHAR_DEVICE:mode=0020600u;dir_type=3u;break;
    case IFS_FS_ENTRY_BLOCK_DEVICE:mode=0060600u;dir_type=4u;break;
    case IFS_FS_ENTRY_FIFO:mode=0010600u;dir_type=5u;break;
    case IFS_FS_ENTRY_SOCKET:mode=0140600u;dir_type=6u;break;
    default:return IFS_FS_UNSUPPORTED;
    }
    void *work=scratch(v);if(!work)return IFS_FS_NO_MEMORY;
    IfsExt2Inode found,parent;const char *name=NULL;uint32_t len=0u;
    rc=alloc_parent(v,path,&parent,&name,&len,work);if(rc!=IFS_FS_OK)goto done;
    IfsExt2Status lookup=engine()->lookup(&v->media,parent.number,name,len,
                                          &found,work,ALLOC_BS);
    if(lookup==IFS_EXT2_OK){rc=IFS_FS_EXISTS;goto done;}
    if(lookup!=IFS_EXT2_ERROR_NOT_FOUND){rc=status(lookup);goto done;}
    if(parent.flags || !parent.size || parent.size%ALLOC_BS ||
       parent.size>UINT32_MAX) {
        rc=IFS_FS_UNSUPPORTED;goto done;
    }
    AllocTxn t={.v=v,.hint=v->allocation_hint};
    AllocPatch *rp,*fp,*dp=NULL;uint8_t *rr,*fr;uint32_t ino;
    rc=alloc_inode(&t,parent.number,&rp,&rr);if(rc!=IFS_FS_OK)goto release;
    rc=alloc_new(&t,1,&ino);if(rc!=IFS_FS_OK)goto release;
    rc=alloc_inode(&t,ino,&fp,&fr);if(rc!=IFS_FS_OK)goto release;
    memset(fr,0,256u);alloc_p16(fr,mode);
    alloc_p16(fr+26,directory?2u:1u);
    uint32_t now=0u;
    if(v->host.realtime_ns){
        uint64_t seconds=v->host.realtime_ns(v->host.context)/UINT64_C(1000000000);
        if(seconds<=UINT32_MAX)now=(uint32_t)seconds;
    }
    alloc_p32(fr+8,now);alloc_p32(fr+12,now);alloc_p32(fr+16,now);fp->dirty=1;
    if(directory){
        AllocPatch *child;rc=alloc_data(&t,fp,fr,0u,&child);
        if(rc!=IFS_FS_OK)goto release;
        alloc_p32(fr+4,ALLOC_BS);fp->dirty=1;
        memset(child->after,0,ALLOC_BS);
        alloc_p32(child->after,ino);alloc_p16(child->after+4,12u);
        child->after[6]=1u;child->after[7]=2u;child->after[8]='.';
        alloc_p32(child->after+12,parent.number);
        alloc_p16(child->after+16,ALLOC_BS-12u);
        child->after[18]=2u;child->after[19]=2u;
        child->after[20]='.';child->after[21]='.';child->dirty=1;
        uint32_t links=alloc_u16(rr+26u);
        if(links==UINT16_MAX){rc=IFS_FS_NO_SPACE;goto release;}
        alloc_p16(rr+26u,links+1u);rp->dirty=1;
        AllocPatch *gd;uint8_t *desc;uint32_t span;
        rc=alloc_group(&t,(ino-1u)/v->media.fs.inodes_per_group,&gd,&desc,&span);
        if(rc!=IFS_FS_OK)goto release;
        uint32_t used=alloc_u16(desc+16u);
        if(used==UINT16_MAX){rc=IFS_FS_CORRUPT;goto release;}
        alloc_p16(desc+16u,used+1u);gd->dirty=1;
    }
    rc=xattr_inherit(&t,rr,fp,fr,directory);if(rc!=IFS_FS_OK)goto release;
    uint32_t at=0,rec=0;
    /* A directory insertion reuses a validated record's slack.
     * If none fits, append one native directory block. */
    for(uint32_t logical=0;logical<parent.size/ALLOC_BS && !rec;++logical) {
        uint64_t physical;int hole;
        rc=status(ifs_ext2_map_file_block(&v->media.fs,&parent,logical,&physical,
                                        &hole,work,ALLOC_BS));
        if(rc!=IFS_FS_OK || hole || physical>UINT32_MAX) {
            if(rc==IFS_FS_OK)rc=IFS_FS_CORRUPT;
            goto release;
        }
        rc=alloc_checked(&t,(uint32_t)physical,&dp);if(rc!=IFS_FS_OK)goto release;
        for(uint32_t pos=0;pos<ALLOC_BS;) {
            uint8_t *d=dp->after+pos;
            uint32_t n=alloc_u32(d),r=alloc_u16(d+4),nl=d[6],occupied=0;
            if(ifs_ext2_validate_directory_record(pos,r,nl,n,ALLOC_BS,
                       v->media.fs.total_inodes)!=IFS_EXT2_DIRECTORY_RECORD_OK) {
                rc=IFS_FS_CORRUPT;goto release;
            }
            if(ifs_ext2_directory_record_can_insert(r,nl,n,(uint32_t)len,&occupied)) {
                if(n)alloc_p16(d+4,occupied);
                at=pos+occupied;rec=r-occupied;break;
            }
            pos+=r;
        }
    }
    if(!rec) {
        rc=alloc_data(&t,rp,rr,(uint32_t)(parent.size/ALLOC_BS),&dp);
        if(rc!=IFS_FS_OK)goto release;
        alloc_p32(rr+4,(uint32_t)parent.size+ALLOC_BS);rp->dirty=1;
        at=0;rec=ALLOC_BS;
    }
    uint8_t *d=dp->after+at;memset(d,0,rec);
    alloc_p32(d,ino);alloc_p16(d+4,rec);d[6]=(uint8_t)len;
    d[7]=dir_type;
    memcpy(d+8,name,len);dp->dirty=1;
    alloc_touch(v,rr,1);rp->dirty=1;
    rc=alloc_commit(&t);
release:
    alloc_release(&t);
done:
    unscratch(v,work);return rc;
}
typedef struct {
    uint32_t self,parent,dot,dotdot,other;
    int bad;
} RemoveDirectoryScan;
static int remove_directory_entry(void *opaque,ifs_ext2_u32 number,
                                  IfsExt2NodeType type,const char *name,
                                  ifs_ext2_u8 bytes)
{
    RemoveDirectoryScan *s=opaque;(void)type;
    if(bytes==1u && name[0]=='.'){
        if(number!=s->self || s->dot++)s->bad=1;
    }else if(bytes==2u && name[0]=='.' && name[1]=='.'){
        if(number!=s->parent || s->dotdot++)s->bad=1;
    }else ++s->other;
    return s->bad || s->other;
}
static int rename_remove_entry(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                               uint32_t size,uint32_t inode,const char *name,
                               uint32_t length);
static int alloc_remove(void *volume,const char *path)
{
    CommonVolume *v=session_lookup(volume);
    int rc=namespace_profile(v);if(rc!=IFS_FS_OK)return rc;
    if(v->reloc_plan)return IFS_FS_BUSY;
    if(v->open_handles)return IFS_FS_BUSY;
    void *work=scratch(v);if(!work)return IFS_FS_NO_MEMORY;
    IfsExt2Inode parent,target;const char *name=NULL;uint32_t len=0u;
    rc=alloc_parent(v,path,&parent,&name,&len,work);if(rc!=IFS_FS_OK)goto done;
    if(parent.flags || !parent.size || parent.size%ALLOC_BS ||
       parent.size>UINT32_MAX){rc=IFS_FS_UNSUPPORTED;goto done;}
    IfsExt2Status lookup=engine()->lookup(&v->media,parent.number,name,len,
                                          &target,work,ALLOC_BS);
    if(lookup!=IFS_EXT2_OK){rc=status(lookup);goto done;}
    const IfsExt2NodeType kind=ifs_ext2_inode_type(&target);
    const int directory=kind==IFS_EXT2_NODE_DIRECTORY;
    const int symlink=kind==IFS_EXT2_NODE_SYMLINK;
    const int special=kind==IFS_EXT2_NODE_CHARACTER || kind==IFS_EXT2_NODE_BLOCK ||
        kind==IFS_EXT2_NODE_FIFO || kind==IFS_EXT2_NODE_SOCKET;
    if((kind!=IFS_EXT2_NODE_REGULAR && !directory && !symlink && !special) ||
       target.flags ||
       ((directory || symlink) && target.size>UINT32_MAX) ||
       (special && target.size) ||
       target.number<11u){rc=IFS_FS_UNSUPPORTED;goto done;}
    if((directory && target.links_count!=2u) ||
       (!directory && !target.links_count)){rc=IFS_FS_CORRUPT;goto done;}
    if(directory){
        RemoveDirectoryScan scan={.self=target.number,.parent=parent.number};
        IfsExt2Status st=ifs_ext2_iterate_directory(&v->media.fs,&target,
                              remove_directory_entry,&scan,work,ALLOC_BS);
        if(scan.bad || scan.dot!=1u || scan.dotdot!=1u){rc=IFS_FS_CORRUPT;goto done;}
        if(scan.other){rc=IFS_FS_BUSY;goto done;}
        if(st!=IFS_EXT2_OK){rc=status(st);goto done;}
    }
    if(!directory && target.links_count>1u){
        AllocTxn links={.v=v,.hint=v->allocation_hint};
        AllocPatch *pp,*tp;uint8_t *pr,*tr;
        rc=alloc_inode(&links,parent.number,&pp,&pr);
        if(rc==IFS_FS_OK)rc=alloc_inode(&links,target.number,&tp,&tr);
        if(rc==IFS_FS_OK)rc=rename_remove_entry(&links,pp,pr,
             (uint32_t)parent.size,target.number,name,len);
        if(rc==IFS_FS_OK){
            alloc_p16(tr+26u,target.links_count-1u);alloc_touch(v,tr,0);tp->dirty=1;
            alloc_touch(v,pr,1);pp->dirty=1;
            rc=alloc_commit(&links);
        }
        alloc_release(&links);goto done;
    }
    uint8_t target_raw[256u];int inline_symlink=0;
    if(symlink){
        rc=xattr_read_inode_raw(v,target.number,target_raw);if(rc!=IFS_FS_OK)goto done;
        uint32_t attributes=alloc_u32(target_raw+104u);
        inline_symlink=target.size<=60u &&
            target.sectors_512==(attributes?8u:0u);
    }
    if(!inline_symlink && !special)
        rc=alloc_shrink_inode(v,target.number,directory?ALLOC_BS:0u);
    else rc=IFS_FS_OK;
    if(rc!=IFS_FS_OK)goto done;
    /* Re-read after any bounded shrink commits before the final unlink. */
    lookup=engine()->lookup(&v->media,parent.number,name,len,&target,work,ALLOC_BS);
    if(lookup!=IFS_EXT2_OK){rc=status(lookup);goto done;}
    AllocTxn t={.v=v,.hint=v->allocation_hint};
    AllocPatch *pp,*tp,*dp=NULL;uint8_t *pr,*tr;
    rc=alloc_inode(&t,parent.number,&pp,&pr);if(rc!=IFS_FS_OK)goto release;
    rc=alloc_inode(&t,target.number,&tp,&tr);if(rc!=IFS_FS_OK)goto release;
    int found=0;
    for(uint32_t logical=0u;logical<parent.size/ALLOC_BS && !found;++logical){
        uint64_t physical=0u;int hole=0;
        rc=status(ifs_ext2_map_file_block(&v->media.fs,&parent,logical,
                                          &physical,&hole,work,ALLOC_BS));
        if(rc!=IFS_FS_OK || hole || physical>UINT32_MAX){
            if(rc==IFS_FS_OK)rc=IFS_FS_CORRUPT;
            goto release;
        }
        rc=alloc_checked(&t,(uint32_t)physical,&dp);if(rc!=IFS_FS_OK)goto release;
        uint32_t previous=UINT32_MAX;
        for(uint32_t pos=0u;pos<ALLOC_BS;){
            uint8_t *d=dp->after+pos;
            uint32_t ino=alloc_u32(d),rec=alloc_u16(d+4u),bytes=d[6];
            if(ifs_ext2_validate_directory_record(pos,rec,bytes,ino,ALLOC_BS,
                         v->media.fs.total_inodes)!=IFS_EXT2_DIRECTORY_RECORD_OK){
                rc=IFS_FS_CORRUPT;goto release;
            }
            if(ino==target.number && bytes==len && !memcmp(d+8u,name,len)){
                if(previous!=UINT32_MAX){
                    uint8_t *before=dp->after+previous;
                    uint32_t joined=alloc_u16(before+4u)+rec;
                    memset(d,0,rec);alloc_p16(before+4u,joined);
                }else{
                    memset(d,0,rec);alloc_p16(d+4u,rec);
                }
                dp->dirty=1;found=1;break;
            }
            previous=pos;pos+=rec;
        }
    }
    if(!found){rc=IFS_FS_CORRUPT;goto release;}
    alloc_touch(v,pr,1);pp->dirty=1;
    if(directory){
        rc=alloc_release_logical(&t,tp,tr,0u);if(rc!=IFS_FS_OK)goto release;
        uint32_t links=alloc_u16(pr+26u);
        if(!links){rc=IFS_FS_CORRUPT;goto release;}
        alloc_p16(pr+26u,links-1u);pp->dirty=1;
    }
    if(inline_symlink){
        alloc_p32(tr+4u,0u);memset(tr+40u,0,60u);tp->dirty=1;
    }
    if(alloc_u32(tr+104u)){
        rc=xattr_release_block(&t,tp,tr,alloc_u32(tr+104u));
        if(rc!=IFS_FS_OK)goto release;
    }
    if(special){
        unsigned first=(kind==IFS_EXT2_NODE_CHARACTER || kind==IFS_EXT2_NODE_BLOCK)?2u:0u;
        for(unsigned i=first;i<15u;++i)if(alloc_u32(tr+40u+4u*i)){
            rc=IFS_FS_CORRUPT;goto release;
        }
        memset(tr+40u,0,60u);tp->dirty=1;
    }
    int pointers=0;
    for(unsigned i=0u;i<15u;++i)if(alloc_u32(tr+40u+4u*i))pointers=1;
    if((directory && alloc_u32(tr+4u)!=ALLOC_BS) ||
       (!directory && alloc_u32(tr+4u)) || alloc_u32(tr+28u) || pointers){
        rc=IFS_FS_CORRUPT;goto release;
    }
    memset(tr,0,256u);tp->dirty=1;
    rc=alloc_free_inode(&t,target.number,directory);if(rc!=IFS_FS_OK)goto release;
    rc=alloc_commit(&t);
release:
    alloc_release(&t);
done:
    unscratch(v,work);return rc;
}
static int guarded_alloc_create(void *volume,const char *path,uint32_t type)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    return v2_leave_operation(alloc_create(volume,path,type));
}
static int guarded_alloc_remove(void *volume,const char *path)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    return v2_leave_operation(alloc_remove(volume,path));
}
static int alloc_resize_inode(CommonVolume *v,const IfsExt2Inode *inode,
                              uint64_t bytes)
{
    int rc=namespace_profile(v);if(rc!=IFS_FS_OK)return rc;
    if(v->reloc_plan)return IFS_FS_BUSY;
    if(!inode || ifs_ext2_inode_type(inode)!=IFS_EXT2_NODE_REGULAR || inode->flags ||
       (bytes && (bytes-1u)/ALLOC_BS>UINT32_MAX))return IFS_FS_UNSUPPORTED;
    if(bytes<inode->size)return alloc_shrink_inode(v,inode->number,bytes);
    if(bytes==inode->size)return IFS_FS_OK;
    AllocTxn t={.v=v,.hint=v->allocation_hint};AllocPatch *ip;uint8_t *raw;
    rc=alloc_inode(&t,inode->number,&ip,&raw);
    if(rc==IFS_FS_OK && alloc_u32(raw+112u))
        rc=IFS_FS_UNSUPPORTED;
    if(rc==IFS_FS_OK){
        alloc_set_size_raw(raw,bytes);alloc_touch(v,raw,1);ip->dirty=1;
        rc=alloc_commit(&t);
    }
    alloc_release(&t);
    return rc;
}
static int alloc_truncate(void *volume,const char *path,uint64_t bytes)
{
    CommonVolume *v=session_lookup(volume);
    int rc=namespace_profile(v);if(rc!=IFS_FS_OK)return rc;
    void *work=scratch(v);if(!work)return IFS_FS_NO_MEMORY;
    IfsExt2Inode inode;rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc==IFS_FS_OK)rc=alloc_resize_inode(v,&inode,bytes);
    unscratch(v,work);return rc;
}
static int guarded_alloc_truncate(void *volume,const char *path,uint64_t bytes)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    return v2_leave_operation(alloc_truncate(volume,path,bytes));
}
static int rename_remove_entry(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                               uint32_t size,uint32_t inode,const char *name,
                               uint32_t length)
{
    for(uint32_t logical=0u;logical<size/ALLOC_BS;++logical){
        AllocPatch *block=NULL;
        int rc=alloc_lookup_logical(t,ip,raw,logical,&block);
        if(rc!=IFS_FS_OK)return rc;
        if(!block)return IFS_FS_CORRUPT;
        uint32_t previous=UINT32_MAX;
        for(uint32_t pos=0u;pos<ALLOC_BS;){
            uint8_t *d=block->after+pos;
            uint32_t ino=alloc_u32(d),rec=alloc_u16(d+4u),bytes=d[6];
            if(ifs_ext2_validate_directory_record(pos,rec,bytes,ino,ALLOC_BS,
                         t->v->media.fs.total_inodes)!=IFS_EXT2_DIRECTORY_RECORD_OK)
                return IFS_FS_CORRUPT;
            if(ino==inode && bytes==length && !memcmp(d+8u,name,length)){
                if(previous!=UINT32_MAX){
                    uint8_t *before=block->after+previous;
                    uint32_t joined=alloc_u16(before+4u)+rec;
                    memset(d,0,rec);alloc_p16(before+4u,joined);
                }else{memset(d,0,rec);alloc_p16(d+4u,rec);}
                block->dirty=1;return IFS_FS_OK;
            }
            previous=pos;pos+=rec;
        }
    }
    return IFS_FS_CORRUPT;
}
static int rename_insert_entry(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                               uint32_t size,uint32_t inode,uint8_t type,
                               const char *name,uint32_t length)
{
    AllocPatch *block=NULL;uint32_t at=0u,record=0u;
    for(uint32_t logical=0u;logical<size/ALLOC_BS && !record;++logical){
        int rc=alloc_lookup_logical(t,ip,raw,logical,&block);
        if(rc!=IFS_FS_OK)return rc;
        if(!block)return IFS_FS_CORRUPT;
        for(uint32_t pos=0u;pos<ALLOC_BS;){
            uint8_t *d=block->after+pos;
            uint32_t ino=alloc_u32(d),rec=alloc_u16(d+4u),bytes=d[6],used=0u;
            if(ifs_ext2_validate_directory_record(pos,rec,bytes,ino,ALLOC_BS,
                         t->v->media.fs.total_inodes)!=IFS_EXT2_DIRECTORY_RECORD_OK)
                return IFS_FS_CORRUPT;
            if(ifs_ext2_directory_record_can_insert(rec,bytes,ino,length,&used)){
                if(ino)alloc_p16(d+4u,used);
                at=pos+used;record=rec-used;break;
            }
            pos+=rec;
        }
    }
    if(!record){
        int rc=alloc_data(t,ip,raw,size/ALLOC_BS,&block);
        if(rc!=IFS_FS_OK)return rc;
        if(size>UINT32_MAX-ALLOC_BS)return IFS_FS_NO_SPACE;
        alloc_p32(raw+4u,size+ALLOC_BS);ip->dirty=1;
        at=0u;record=ALLOC_BS;
    }
    uint8_t *d=block->after+at;memset(d,0,record);
    alloc_p32(d,inode);alloc_p16(d+4u,record);d[6]=(uint8_t)length;d[7]=type;
    memcpy(d+8u,name,length);block->dirty=1;return IFS_FS_OK;
}
static int rename_dotdot(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                         uint32_t size,uint32_t self,uint32_t old_parent,
                         uint32_t new_parent)
{
    unsigned dot=0u,dotdot=0u;
    for(uint32_t logical=0u;logical<size/ALLOC_BS;++logical){
        AllocPatch *block=NULL;
        int rc=alloc_lookup_logical(t,ip,raw,logical,&block);
        if(rc!=IFS_FS_OK)return rc;
        if(!block)return IFS_FS_CORRUPT;
        for(uint32_t pos=0u;pos<ALLOC_BS;){
            uint8_t *d=block->after+pos;
            uint32_t ino=alloc_u32(d),rec=alloc_u16(d+4u),bytes=d[6];
            if(ifs_ext2_validate_directory_record(pos,rec,bytes,ino,ALLOC_BS,
                         t->v->media.fs.total_inodes)!=IFS_EXT2_DIRECTORY_RECORD_OK)
                return IFS_FS_CORRUPT;
            if(bytes==1u && d[8]=='.'){
                if(ino!=self || dot++)return IFS_FS_CORRUPT;
            }else if(bytes==2u && d[8]=='.' && d[9]=='.'){
                if(ino!=old_parent || dotdot++)return IFS_FS_CORRUPT;
                alloc_p32(d,new_parent);block->dirty=1;
            }
            pos+=rec;
        }
    }
    return dot==1u && dotdot==1u?IFS_FS_OK:IFS_FS_CORRUPT;
}
static int alloc_rename(void *volume,const char *old_path,const char *new_path)
{
    CommonVolume *v=session_lookup(volume);
    int rc=namespace_profile(v);if(rc!=IFS_FS_OK)return rc;
    if(v->reloc_plan)return IFS_FS_BUSY;
    if(!old_path || !new_path)return IFS_FS_INVALID;
    if(!strcmp(old_path,new_path))return IFS_FS_OK;
    void *work=scratch(v);if(!work)return IFS_FS_NO_MEMORY;
    IfsExt2Inode old_parent,new_parent,source,found,destination_inode;
    const char *old_name=NULL,*new_name=NULL;uint32_t old_len=0u,new_len=0u;
    rc=alloc_parent(v,old_path,&old_parent,&old_name,&old_len,work);
    if(rc!=IFS_FS_OK)goto done;
    rc=alloc_parent(v,new_path,&new_parent,&new_name,&new_len,work);
    if(rc!=IFS_FS_OK)goto done;
    if(old_parent.flags || new_parent.flags || !old_parent.size ||
       !new_parent.size || old_parent.size%ALLOC_BS || new_parent.size%ALLOC_BS ||
       old_parent.size>UINT32_MAX || new_parent.size>UINT32_MAX){
        rc=IFS_FS_UNSUPPORTED;goto done;
    }
    IfsExt2Status st=engine()->lookup(&v->media,old_parent.number,old_name,
                                      old_len,&source,work,ALLOC_BS);
    if(st!=IFS_EXT2_OK){rc=status(st);goto done;}
    const IfsExt2NodeType kind=ifs_ext2_inode_type(&source);
    const int source_special=kind==IFS_EXT2_NODE_CHARACTER ||
        kind==IFS_EXT2_NODE_BLOCK || kind==IFS_EXT2_NODE_FIFO ||
        kind==IFS_EXT2_NODE_SOCKET;
    uint8_t source_dir_type=kind==IFS_EXT2_NODE_DIRECTORY?2u:
        kind==IFS_EXT2_NODE_CHARACTER?3u:kind==IFS_EXT2_NODE_BLOCK?4u:
        kind==IFS_EXT2_NODE_FIFO?5u:kind==IFS_EXT2_NODE_SOCKET?6u:
        kind==IFS_EXT2_NODE_SYMLINK?7u:1u;
    if((kind!=IFS_EXT2_NODE_REGULAR && kind!=IFS_EXT2_NODE_DIRECTORY &&
        kind!=IFS_EXT2_NODE_SYMLINK && !source_special) ||
       (source_special && (source.size || !source.links_count)) ||
       source.number<11u){rc=IFS_FS_UNSUPPORTED;goto done;}
    if(kind==IFS_EXT2_NODE_DIRECTORY && old_parent.number!=new_parent.number){
        IfsExt2Inode cursor=new_parent;
        for(uint32_t depth=0u;;++depth){
            if(cursor.number==source.number){rc=IFS_FS_INVALID;goto done;}
            if(cursor.number==2u)break;
            if(depth>=v->media.fs.total_inodes){rc=IFS_FS_CORRUPT;goto done;}
            st=engine()->lookup(&v->media,cursor.number,"..",2u,&found,
                                work,ALLOC_BS);
            if(st!=IFS_EXT2_OK || ifs_ext2_inode_type(&found)!=IFS_EXT2_NODE_DIRECTORY){
                rc=st==IFS_EXT2_OK?IFS_FS_CORRUPT:status(st);goto done;
            }
            cursor=found;
        }
    }
    st=engine()->lookup(&v->media,new_parent.number,new_name,new_len,
                        &found,work,ALLOC_BS);
    int replacing=st==IFS_EXT2_OK,destination_inline=0,destination_special=0;
    if(!replacing && st!=IFS_EXT2_ERROR_NOT_FOUND){rc=status(st);goto done;}
    if(replacing){
        if(v->open_handles){rc=IFS_FS_BUSY;goto done;}
        if(found.number==source.number){rc=IFS_FS_OK;goto done;}
        const IfsExt2NodeType destination=ifs_ext2_inode_type(&found);
        destination_special=destination==IFS_EXT2_NODE_CHARACTER ||
            destination==IFS_EXT2_NODE_BLOCK || destination==IFS_EXT2_NODE_FIFO ||
            destination==IFS_EXT2_NODE_SOCKET;
        if(destination!=kind || found.number<11u || found.flags ||
           ((destination==IFS_EXT2_NODE_DIRECTORY ||
             destination==IFS_EXT2_NODE_SYMLINK) && found.size>UINT32_MAX) ||
           (destination==IFS_EXT2_NODE_DIRECTORY && found.links_count!=2u) ||
           ((destination==IFS_EXT2_NODE_REGULAR ||
             destination==IFS_EXT2_NODE_SYMLINK || destination_special) &&
             !found.links_count)){
            rc=destination==kind?IFS_FS_UNSUPPORTED:IFS_FS_INVALID;goto done;
        }
        if(destination_special && found.size){rc=IFS_FS_UNSUPPORTED;goto done;}
        if(destination==IFS_EXT2_NODE_DIRECTORY){
            RemoveDirectoryScan scan={.self=found.number,.parent=new_parent.number};
            IfsExt2Status empty=ifs_ext2_iterate_directory(&v->media.fs,&found,
                                      remove_directory_entry,&scan,work,ALLOC_BS);
            if(scan.bad || scan.dot!=1u || scan.dotdot!=1u){
                rc=IFS_FS_CORRUPT;goto done;
            }
            if(scan.other){rc=IFS_FS_BUSY;goto done;}
            if(empty!=IFS_EXT2_OK){rc=status(empty);goto done;}
        }
        if(found.links_count>1u)rc=IFS_FS_OK;
        else{
            if(destination==IFS_EXT2_NODE_SYMLINK){
                uint8_t destination_raw[256u];
                rc=xattr_read_inode_raw(v,found.number,destination_raw);
                if(rc!=IFS_FS_OK)goto done;
                uint32_t attributes=alloc_u32(destination_raw+104u);
                destination_inline=found.size<=60u &&
                    found.sectors_512==(attributes?8u:0u);
            }
            if(!destination_inline && !destination_special)
            rc=alloc_shrink_inode(v,found.number,
                 destination==IFS_EXT2_NODE_DIRECTORY?ALLOC_BS:0u);
            else rc=IFS_FS_OK;
        }
        if(rc!=IFS_FS_OK)goto done;
        st=engine()->lookup(&v->media,new_parent.number,new_name,new_len,
                            &found,work,ALLOC_BS);
        if(st!=IFS_EXT2_OK){rc=status(st);goto done;}
        destination_inode=found;
    }
    AllocTxn t={.v=v,.hint=v->allocation_hint};
    AllocPatch *op,*np,*sp,*dp=NULL;uint8_t *oraw,*nraw,*sraw,*draw=NULL;
    rc=alloc_inode(&t,old_parent.number,&op,&oraw);if(rc!=IFS_FS_OK)goto release;
    rc=alloc_inode(&t,new_parent.number,&np,&nraw);if(rc!=IFS_FS_OK)goto release;
    rc=alloc_inode(&t,source.number,&sp,&sraw);if(rc!=IFS_FS_OK)goto release;
    rc=rename_remove_entry(&t,op,oraw,(uint32_t)old_parent.size,source.number,
                           old_name,old_len);if(rc!=IFS_FS_OK)goto release;
    if(replacing){
        rc=rename_remove_entry(&t,np,nraw,(uint32_t)new_parent.size,
                               destination_inode.number,
                               new_name,new_len);if(rc!=IFS_FS_OK)goto release;
    }
    rc=rename_insert_entry(&t,np,nraw,(uint32_t)new_parent.size,source.number,
                           source_dir_type,new_name,new_len);
    if(rc!=IFS_FS_OK)goto release;
    if(kind==IFS_EXT2_NODE_DIRECTORY && old_parent.number!=new_parent.number){
        if(source.flags || !source.size || source.size%ALLOC_BS ||
           source.size>UINT32_MAX){rc=IFS_FS_UNSUPPORTED;goto release;}
        rc=rename_dotdot(&t,sp,sraw,(uint32_t)source.size,source.number,
                         old_parent.number,new_parent.number);
        if(rc!=IFS_FS_OK)goto release;
        uint32_t old_links=alloc_u16(oraw+26u),new_links=alloc_u16(nraw+26u);
        if(!old_links || new_links==UINT16_MAX){rc=IFS_FS_CORRUPT;goto release;}
        alloc_p16(oraw+26u,old_links-1u);op->dirty=1;
        alloc_p16(nraw+26u,new_links+1u);np->dirty=1;
    }
    if(replacing){
        const int destination_directory=
            ifs_ext2_inode_type(&destination_inode)==IFS_EXT2_NODE_DIRECTORY;
        rc=alloc_inode(&t,destination_inode.number,&dp,&draw);
        if(rc!=IFS_FS_OK)goto release;
        if(!destination_directory && destination_inode.links_count>1u){
            alloc_p16(draw+26u,destination_inode.links_count-1u);
            alloc_touch(v,draw,0);dp->dirty=1;
            goto destination_done;
        }
        if(destination_directory){
            rc=alloc_release_logical(&t,dp,draw,0u);if(rc!=IFS_FS_OK)goto release;
            uint32_t links=alloc_u16(nraw+26u);
            if(!links){rc=IFS_FS_CORRUPT;goto release;}
            alloc_p16(nraw+26u,links-1u);np->dirty=1;
        }
        if(destination_inline){
            alloc_p32(draw+4u,0u);memset(draw+40u,0,60u);dp->dirty=1;
        }
        if(alloc_u32(draw+104u)){
            rc=xattr_release_block(&t,dp,draw,alloc_u32(draw+104u));
            if(rc!=IFS_FS_OK)goto release;
        }
        if(destination_special){
            unsigned first=(kind==IFS_EXT2_NODE_CHARACTER ||
                            kind==IFS_EXT2_NODE_BLOCK)?2u:0u;
            for(unsigned i=first;i<15u;++i)if(alloc_u32(draw+40u+4u*i)){
                rc=IFS_FS_CORRUPT;goto release;
            }
            memset(draw+40u,0,60u);dp->dirty=1;
        }
        int pointers=0;
        for(unsigned i=0u;i<15u;++i)if(alloc_u32(draw+40u+4u*i))pointers=1;
        if((destination_directory && alloc_u32(draw+4u)!=ALLOC_BS) ||
           (!destination_directory && alloc_u32(draw+4u)) ||
           alloc_u32(draw+28u) || pointers){rc=IFS_FS_CORRUPT;goto release;}
        memset(draw,0,256u);dp->dirty=1;
        rc=alloc_free_inode(&t,destination_inode.number,destination_directory);
        if(rc!=IFS_FS_OK)goto release;
destination_done:;
    }
    alloc_touch(v,oraw,1);op->dirty=1;
    alloc_touch(v,nraw,1);np->dirty=1;
    alloc_touch(v,sraw,0);sp->dirty=1;
    rc=alloc_commit(&t);
release:
    alloc_release(&t);
done:
    unscratch(v,work);return rc;
}
static int guarded_alloc_rename(void *volume,const char *old_path,
                                const char *new_path)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    return v2_leave_operation(alloc_rename(volume,old_path,new_path));
}
static int alloc_write_inode(CommonVolume *v,const IfsExt2Inode *inode,
                             uint64_t pos,const void *data,uint32_t length)
{
    int rc=namespace_profile(v);if(rc!=IFS_FS_OK)return rc;
    if(v->reloc_plan)return IFS_FS_BUSY;
    if(!length)return IFS_FS_OK;
    if(!data)return IFS_FS_INVALID;
    if(!inode || ifs_ext2_inode_type(inode)!=IFS_EXT2_NODE_REGULAR ||
       inode->flags || pos>UINT64_MAX-length ||
       (length && (pos+length-1u)/ALLOC_BS>UINT32_MAX))return IFS_FS_UNSUPPORTED;
    const uint8_t *source=data;uint32_t remaining=length;uint64_t size=inode->size;
    while(remaining){
        uint32_t chunk=remaining>65536u?65536u:remaining;
        AllocTxn t={.v=v,.hint=v->allocation_hint};
        AllocPatch *ip=NULL;uint8_t *raw=NULL;
        rc=alloc_inode(&t,inode->number,&ip,&raw);
        if(rc==IFS_FS_OK && alloc_size_raw(raw)!=size)rc=IFS_FS_BUSY;
        if(rc==IFS_FS_OK && alloc_u32(raw+112u))rc=IFS_FS_UNSUPPORTED;
        if(rc==IFS_FS_OK && pos>size && size%ALLOC_BS){
            AllocPatch *tail=NULL;
            rc=alloc_lookup_logical(&t,ip,raw,(uint32_t)(size/ALLOC_BS),&tail);
            if(rc==IFS_FS_OK && tail){
                memset(tail->after+(uint32_t)(size%ALLOC_BS),0,
                       ALLOC_BS-(uint32_t)(size%ALLOC_BS));tail->dirty=1;
            }
        }
        uint64_t cursor=pos,end=pos+chunk;uint32_t left=chunk;
        while(rc==IFS_FS_OK && left){
            uint32_t logical=(uint32_t)(cursor/ALLOC_BS);
            uint32_t skip=(uint32_t)(cursor%ALLOC_BS),take=ALLOC_BS-skip;
            if(take>left)take=left;
            AllocPatch *block=NULL;rc=alloc_data(&t,ip,raw,logical,&block);
            if(rc!=IFS_FS_OK)break;
            memcpy(block->after+skip,source+(cursor-pos),take);block->dirty=1;
            cursor+=take;left-=take;
        }
        if(rc==IFS_FS_OK){
            if(end>size)alloc_set_size_raw(raw,end);
            alloc_touch(v,raw,1);ip->dirty=1;rc=alloc_commit(&t);
        }
        alloc_release(&t);if(rc!=IFS_FS_OK)return rc;
        if(end>size)size=end;
        pos=end;source+=chunk;remaining-=chunk;
    }
    return IFS_FS_OK;
}

static int write_file(void *v, const char *path, uint64_t pos,
                      const void *b, uint32_t n)
{
    CommonVolume *mounted=session_lookup(v);
    if(mounted_session(mounted) && mounted->mutation_fault)return IFS_FS_IO_ERROR;
    if(valid(mounted) && mounted->reloc_plan)return IFS_FS_BUSY;
    if(!valid(mounted) || !path)return IFS_FS_INVALID;
    if(!mounted->media.writable || (mounted->host.capabilities & IFS_FS_HOST_READ_ONLY))
        return IFS_FS_ACCESS;
    /* Foreign 1 KiB layouts support bounded overwrites through the
     * existing engine. Never run the 4 KiB allocator on those blocks. */
    if(mounted->media.fs.block_size==1024u)
        return file_io(v,path,pos,(void *)b,n,1);
    void *work=scratch(mounted);if(!work)return IFS_FS_NO_MEMORY;
    IfsExt2Inode inode;int rc=resolve(mounted,path,&inode,NULL,NULL,work);
    if(rc==IFS_FS_OK)rc=alloc_write_inode(mounted,&inode,pos,b,n);
    unscratch(mounted,work);return rc;
}
static int guarded_write_file(void *v, const char *path, uint64_t pos,
                      const void *b, uint32_t n)
{
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(write_file(v,path,pos,b,n));
}

#define EXT2_HANDLE_MAGIC UINT64_C(0x45585432484e444c)
typedef struct {
    uint64_t magic;
    uintptr_t owner;
    uint32_t inode,generation,flags;
} Ext2FileHandle;
static int handle_inode(void *volume,void *opaque,uint32_t access,
                        CommonVolume **mounted,Ext2FileHandle **handle,
                        IfsExt2Inode *inode,void *work)
{
    CommonVolume *v=session_lookup(volume);Ext2FileHandle *h=opaque;
    if(!valid(v) || !h || h->magic!=EXT2_HANDLE_MAGIC ||
       h->owner!=(uintptr_t)volume || !(h->flags&access))return IFS_FS_INVALID;
    int rc=status(ifs_ext2_read_inode(&v->media.fs,h->inode,inode,work,ALLOC_BS));
    if(rc!=IFS_FS_OK)return rc;
    if(inode->generation!=h->generation ||
       ifs_ext2_inode_type(inode)!=IFS_EXT2_NODE_REGULAR)return IFS_FS_INVALID;
    *mounted=v;*handle=h;return IFS_FS_OK;
}
static int handles_open(void *volume,const char *path,uint32_t flags,void **out)
{
    if(out)*out=NULL;
    if(!out || !path || !ifs_fs_open_flags_valid(flags))return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);
    if(!valid(v))return v2_leave_operation(IFS_FS_INVALID);
    if((flags&IFS_FS_OPEN_WRITE) && !v->media.writable)
        return v2_leave_operation(IFS_FS_ACCESS);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    IfsExt2Inode inode;int rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc==IFS_FS_NOT_FOUND && (flags&IFS_FS_OPEN_CREATE)){
        rc=alloc_create(volume,path,IFS_FS_ENTRY_FILE);
        if(rc==IFS_FS_OK)rc=resolve(v,path,&inode,NULL,NULL,work);
    }else if(rc==IFS_FS_OK && (flags&(IFS_FS_OPEN_CREATE|IFS_FS_OPEN_EXCLUSIVE))==
                              (IFS_FS_OPEN_CREATE|IFS_FS_OPEN_EXCLUSIVE))
        rc=IFS_FS_EXISTS;
    if(rc!=IFS_FS_OK)goto done;
    if(ifs_ext2_inode_type(&inode)!=IFS_EXT2_NODE_REGULAR){
        /* Native resolution never traverses a symbolic link, so NOFOLLOW is
         * fully enforced rather than an unsupported open mode. */
        rc=IFS_FS_INVALID;goto done;
    }
    if(flags&IFS_FS_OPEN_TRUNCATE){
        rc=alloc_resize_inode(v,&inode,0u);if(rc!=IFS_FS_OK)goto done;
        rc=status(ifs_ext2_read_inode(&v->media.fs,inode.number,&inode,work,ALLOC_BS));
        if(rc!=IFS_FS_OK)goto done;
    }
    if(v->open_handles==UINT32_MAX){rc=IFS_FS_NO_MEMORY;goto done;}
    Ext2FileHandle *h=v->host.allocate(v->host.context,sizeof(*h));
    if(!h){rc=IFS_FS_NO_MEMORY;goto done;}
    *h=(Ext2FileHandle){.magic=EXT2_HANDLE_MAGIC,.owner=(uintptr_t)volume,
        .inode=inode.number,.generation=inode.generation,.flags=flags};
    ++v->open_handles;*out=h;rc=IFS_FS_OK;
done:
    unscratch(v,work);return v2_leave_operation(rc);
}
static int handles_close(void *volume,void *opaque)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);Ext2FileHandle *h=opaque;
    if(!mounted_session(v) || !h || h->magic!=EXT2_HANDLE_MAGIC ||
       h->owner!=(uintptr_t)volume || !v->open_handles)
        return v2_leave_operation(IFS_FS_INVALID);
    h->magic=0u;--v->open_handles;v->host.release(v->host.context,h);
    return v2_leave_operation(IFS_FS_OK);
}
static int handles_pread(void *volume,void *opaque,uint64_t offset,
                         void *destination,uint32_t capacity,uint32_t *read_bytes)
{
    if(read_bytes)*read_bytes=0u;
    if(!read_bytes || (!destination && capacity))return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);if(!valid(v))return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    Ext2FileHandle *h=NULL;IfsExt2Inode inode;
    int rc=handle_inode(volume,opaque,IFS_FS_OPEN_READ,&v,&h,&inode,work);
    if(rc==IFS_FS_OK && capacity){
        IfsExt2Status st=ifs_ext2_read_file(&v->media.fs,&inode,offset,destination,
                                            capacity,work,ALLOC_BS,read_bytes);
        rc=status(st);
    }
    unscratch(v,work);return v2_leave_operation(rc);
}
static int handles_pwrite(void *volume,void *opaque,uint64_t offset,
                          const void *source,uint32_t length,uint32_t *written)
{
    if(written)*written=0u;
    if(!written || (!source && length))return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);if(!valid(v))return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    Ext2FileHandle *h=NULL;IfsExt2Inode inode;
    int rc=handle_inode(volume,opaque,IFS_FS_OPEN_WRITE,&v,&h,&inode,work);
    if(rc==IFS_FS_OK)rc=alloc_write_inode(v,&inode,offset,source,length);
    if(rc==IFS_FS_OK)*written=length;
    unscratch(v,work);return v2_leave_operation(rc);
}
static int handles_resize(void *volume,void *opaque,uint64_t length)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);if(!valid(v))return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    Ext2FileHandle *h=NULL;IfsExt2Inode inode;
    int rc=handle_inode(volume,opaque,IFS_FS_OPEN_WRITE,&v,&h,&inode,work);
    if(rc==IFS_FS_OK)rc=alloc_resize_inode(v,&inode,length);
    unscratch(v,work);return v2_leave_operation(rc);
}
static int handles_sync(void *volume,void *opaque,uint32_t flags)
{
    if(flags&~IFS_FS_SYNC_ALL)return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);if(!valid(v))return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    Ext2FileHandle *h=NULL;IfsExt2Inode inode;
    int rc=handle_inode(volume,opaque,IFS_FS_OPEN_READ|IFS_FS_OPEN_WRITE,
                        &v,&h,&inode,work);
    if(rc==IFS_FS_INVALID){
        rc=handle_inode(volume,opaque,IFS_FS_OPEN_READ,&v,&h,&inode,work);
        if(rc==IFS_FS_INVALID)
            rc=handle_inode(volume,opaque,IFS_FS_OPEN_WRITE,&v,&h,&inode,work);
    }
    if(rc==IFS_FS_OK)rc=v->host.flush(v->host.context)==0?IFS_FS_OK:IFS_FS_IO_ERROR;
    unscratch(v,work);return v2_leave_operation(rc);
}
#define EXT2_CURSOR_MAGIC UINT64_C(0x4558543244495243)
typedef struct {
    uint64_t magic;
    uintptr_t owner;
    uint32_t inode,generation,index;
} Ext2DirectoryCursor;
static int handles_open_dir(void *volume,const char *path,void **out)
{
    if(out)*out=NULL;
    if(!out || !path)return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);if(!valid(v))return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    IfsExt2Inode inode;int rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc==IFS_FS_OK && ifs_ext2_inode_type(&inode)!=IFS_EXT2_NODE_DIRECTORY)
        rc=IFS_FS_INVALID;
    if(rc==IFS_FS_OK && v->open_handles==UINT32_MAX)rc=IFS_FS_NO_MEMORY;
    if(rc==IFS_FS_OK){
        Ext2DirectoryCursor *cursor=v->host.allocate(v->host.context,sizeof(*cursor));
        if(!cursor)rc=IFS_FS_NO_MEMORY;
        else{
            *cursor=(Ext2DirectoryCursor){.magic=EXT2_CURSOR_MAGIC,
                .owner=(uintptr_t)volume,.inode=inode.number,
                .generation=inode.generation};
            ++v->open_handles;*out=cursor;
        }
    }
    unscratch(v,work);return v2_leave_operation(rc);
}
static int handles_next_dir(void *volume,void *opaque,IfsFsEntryV2 *entry)
{
    if(!entry)return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);Ext2DirectoryCursor *cursor=opaque;
    if(!valid(v) || !cursor || cursor->magic!=EXT2_CURSOR_MAGIC ||
       cursor->owner!=(uintptr_t)volume)return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v),*lookup=scratch(v);int rc=IFS_FS_NO_MEMORY;
    if(!work || !lookup)goto done;
    IfsExt2Inode inode;
    rc=status(ifs_ext2_read_inode(&v->media.fs,cursor->inode,&inode,work,ALLOC_BS));
    if(rc!=IFS_FS_OK)goto done;
    if(inode.generation!=cursor->generation ||
       ifs_ext2_inode_type(&inode)!=IFS_EXT2_NODE_DIRECTORY){rc=IFS_FS_INVALID;goto done;}
    EnumerateState state={.volume=v,.entry=entry,.skip=cursor->index,
                          .lookup_scratch=lookup,.result=IFS_FS_END};
    IfsExt2Status st=ifs_ext2_iterate_directory(&v->media.fs,&inode,
                              enumerate_callback,&state,work,ALLOC_BS);
    if(state.found && st==IFS_EXT2_STOP){rc=state.result;if(rc==IFS_FS_OK)++cursor->index;}
    else if(st==IFS_EXT2_OK)rc=IFS_FS_END;
    else rc=status(st);
done:
    unscratch(v,lookup);unscratch(v,work);return v2_leave_operation(rc);
}
static int handles_close_dir(void *volume,void *opaque)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);Ext2DirectoryCursor *cursor=opaque;
    if(!mounted_session(v) || !cursor || cursor->magic!=EXT2_CURSOR_MAGIC ||
       cursor->owner!=(uintptr_t)volume || !v->open_handles)
        return v2_leave_operation(IFS_FS_INVALID);
    cursor->magic=0u;--v->open_handles;v->host.release(v->host.context,cursor);
    return v2_leave_operation(IFS_FS_OK);
}
static const IfsFsHandlesV2 handles_group={
    .header={IFS_FS_GROUP_ABI_V2,sizeof(IfsFsHandlesV2),IFS_FS_GROUP_HANDLES,0u,
             IFS_FS_HANDLE_OPEN|IFS_FS_HANDLE_READ|IFS_FS_HANDLE_WRITE|
             IFS_FS_HANDLE_RESIZE|IFS_FS_HANDLE_SYNC|IFS_FS_HANDLE_DIR},
    .open=handles_open,.close=handles_close,.pread=handles_pread,
    .pwrite=handles_pwrite,.resize=handles_resize,.sync=handles_sync,
    .open_dir=handles_open_dir,.next_dir=handles_next_dir,
    .close_dir=handles_close_dir
};

typedef struct {
    uint32_t inode,blocks,data_blocks,target,reserve;
    uint64_t size;
    unsigned char digest[32];
    uint8_t *present;
} RelocFile;
typedef struct {
    RelocFile *files;
    uint32_t count,capacity,total;
    uint64_t free_blocks;
    int executed;
} RelocPlan;
typedef struct {uint32_t inode,parent;} RelocDirectory;
typedef struct {
    CommonVolume *v;
    RelocPlan *plan;
    uint8_t *used,*owned,*inodes;
    uint32_t *links;
    uint16_t *xrefs;
    void *scratch;
    RelocDirectory *directories;
    uint32_t queued,current,parent,children,dot,dotdot;
    int rc;
} RelocScan;
static uintptr_t reloc_generation;
static int reloc_bit(const uint8_t *map,uint32_t n)
{return (map[n/8u]>>(n%8u))&1u;}
static void reloc_mark(uint8_t *map,uint32_t n)
{map[n/8u]|=(uint8_t)(1u<<(n%8u));}
static void reloc_free(CommonVolume *v,RelocPlan *p)
{
    if(!p)return;
    if(p->files){
        for(uint32_t i=0u;i<p->capacity;++i)
            if(p->files[i].present)
                v->host.release(v->host.context,p->files[i].present);
        v->host.release(v->host.context,p->files);
    }
    v->host.release(v->host.context,p);
}
static void reloc_discard(CommonVolume *v)
{
    reloc_free(v,v->reloc_plan);
    v->reloc_plan=NULL;v->reloc_token=0;
}
static int reloc_cancel(CommonVolume *v)
{return v->host.cancelled && v->host.cancelled(v->host.context);}
static int reloc_claim(RelocScan *s,uint32_t n)
{
    if(n>=s->plan->total || !reloc_bit(s->used,n) ||
       reloc_bit(s->owned,n))return IFS_FS_CORRUPT;
    reloc_mark(s->owned,n);return IFS_FS_OK;
}
/* Account for every direct, single-, double- and triple-indirect block.
 * Every pointer outside the logical file length must be zero. This prevents
 * moving an ambiguous or cross-linked allocation, even on a corrupt image. */
static int reloc_tree(RelocScan *s,uint32_t n,unsigned depth,uint64_t need,
                      int holes,FsDigest *md,uint32_t *count)
{
    if(!need)return n?IFS_FS_CORRUPT:IFS_FS_OK;
    if(reloc_cancel(s->v))return IFS_FS_BUSY;
    if(!n){
        if(!holes)return IFS_FS_UNSUPPORTED;
        if(md){
            static const uint8_t zero[ALLOC_BS]={0};
            for(uint64_t i=0u;i<need;++i)
                fs_digest_update(md,zero,sizeof(zero));
        }
        return IFS_FS_OK;
    }
    int rc=reloc_claim(s,n);if(rc!=IFS_FS_OK)return rc;
    ++*count;
    uint8_t block[ALLOC_BS];
    rc=jread(&s->v->host,n,block);if(rc!=IFS_FS_OK)return rc;
    if(!depth) {
        if(need!=1u)return IFS_FS_CORRUPT;
        if(md)fs_digest_update(md,block,sizeof(block));
        return IFS_FS_OK;
    }
    uint64_t span=1u;
    for(unsigned i=1;i<depth;++i)span*=1024u;
    for(unsigned i=0;i<1024u;++i) {
        const uint64_t take=need<span?need:span;
        rc=reloc_tree(s,alloc_u32(block+4u*i),depth-1u,take,holes,md,count);
        if(rc!=IFS_FS_OK)return rc;
        need-=take;
    }
    return need?IFS_FS_CORRUPT:IFS_FS_OK;
}
static int reloc_inode(RelocScan *s,const IfsExt2Inode *inode,RelocFile *file)
{
    if(inode->flags)return IFS_FS_UNSUPPORTED;
    const uint32_t n=inode->number;
    if(!n || n>s->v->media.fs.total_inodes ||
       reloc_bit(s->inodes,n-1u))return IFS_FS_CORRUPT;
    reloc_mark(s->inodes,n-1u);
    const uint32_t group=(n-1u)/1024u,k=(n-1u)%1024u;
    uint8_t table[ALLOC_BS];
    int rc=jread(&s->v->host,group*32768u+4u+k/16u,table);
    if(rc!=IFS_FS_OK)return rc;
    const uint8_t *raw=table+(k%16u)*256u;
    if(alloc_u32(raw+112u))return IFS_FS_UNSUPPORTED;
    uint32_t xattr=alloc_u32(raw+104u),xattr_blocks=0u;
    if(xattr){
        if(!(s->v->media.fs.feature_compat&IFS_EXT2_FEATURE_COMPAT_EXT_ATTR))
            return IFS_FS_CORRUPT;
        if(xattr>=s->plan->total || !reloc_bit(s->used,xattr) ||
           s->xrefs[xattr]==UINT16_MAX)return IFS_FS_CORRUPT;
        uint8_t attributes[ALLOC_BS];
        rc=jread(&s->v->host,xattr,attributes);if(rc!=IFS_FS_OK)return rc;
        if(!xattr_block_valid(attributes))return IFS_FS_CORRUPT;
        uint32_t references=alloc_u32(attributes+4u);
        if(++s->xrefs[xattr]>references)return IFS_FS_CORRUPT;
        if(s->xrefs[xattr]==1u){rc=reloc_claim(s,xattr);if(rc!=IFS_FS_OK)return rc;}
        xattr_blocks=1u;
    }
    const IfsExt2NodeType type=ifs_ext2_inode_type(inode);
    const int special=type==IFS_EXT2_NODE_CHARACTER || type==IFS_EXT2_NODE_BLOCK ||
        type==IFS_EXT2_NODE_FIFO || type==IFS_EXT2_NODE_SOCKET;
    if(special){
        unsigned first=(type==IFS_EXT2_NODE_CHARACTER || type==IFS_EXT2_NODE_BLOCK)?2u:0u;
        if(inode->size || inode->sectors_512!=xattr_blocks*8u || alloc_u32(raw+108u))
            return IFS_FS_CORRUPT;
        for(unsigned i=first;i<15u;++i)
            if(alloc_u32(raw+40u+4u*i))return IFS_FS_CORRUPT;
        if(file){
            file->inode=n;file->size=0u;file->blocks=0u;
            if(!fs_digest(NULL,0u,file->digest))return IFS_FS_IO_ERROR;
        }
        return IFS_FS_OK;
    }
    if(type==IFS_EXT2_NODE_SYMLINK && inode->sectors_512==xattr_blocks*8u){
        if(inode->size>60u || alloc_u32(raw+28u)!=xattr_blocks*8u)
            return IFS_FS_CORRUPT;
        if(file){
            file->inode=n;file->size=inode->size;file->blocks=0u;
            if(!fs_digest(raw+40u,(size_t)inode->size,file->digest))return IFS_FS_IO_ERROR;
        }
        return IFS_FS_OK;
    }
    uint64_t left=(inode->size+ALLOC_BS-1u)/ALLOC_BS;
    uint32_t count=0;
    FsDigest state;
    FsDigest *md=file?&state:NULL;
    if(md)fs_digest_start(md);
    for(unsigned i=0;i<15u;++i) {
        unsigned depth=i<12u?0u:i-11u;
        uint64_t span=1u;
        for(unsigned j=0;j<depth;++j)span*=1024u;
        const uint64_t take=left<span?left:span;
        rc=reloc_tree(s,alloc_u32(raw+40u+4u*i),depth,take,
                      type!=IFS_EXT2_NODE_DIRECTORY,md,&count);
        if(rc!=IFS_FS_OK)goto done;
        left-=take;
    }
    if(count>UINT32_MAX-xattr_blocks) {rc=IFS_FS_CORRUPT;goto done;}
    count+=xattr_blocks;
    if(left || count>UINT32_MAX/8u || alloc_u32(raw+28u)!=count*8u) {
        rc=IFS_FS_CORRUPT;goto done;
    }
    if(file) {
        file->inode=n;file->size=inode->size;
        uint64_t blocks=(inode->size+ALLOC_BS-1u)/ALLOC_BS;
        if(blocks>UINT32_MAX){rc=IFS_FS_UNSUPPORTED;goto done;}
        file->blocks=(uint32_t)blocks;
        if(file->blocks){
            size_t bytes=((size_t)file->blocks+7u)/8u;
            file->present=s->v->host.allocate(s->v->host.context,bytes);
            if(!file->present){rc=IFS_FS_NO_MEMORY;goto done;}
            memset(file->present,0,bytes);
        }
        for(uint32_t logical=0u;logical<file->blocks;++logical){
            ifs_ext2_u64 physical=0u;int hole=0;
            IfsExt2Status map=ifs_ext2_map_file_block(&s->v->media.fs,inode,
                                logical,&physical,&hole,s->scratch,ALLOC_BS);
            if(map!=IFS_EXT2_OK){rc=status(map);goto done;}
            if(!hole){reloc_mark(file->present,logical);++file->data_blocks;}
        }
        fs_digest_finish(md,file->digest);
    }
done:
    return rc;
}
static int reloc_dirent(void *opaque,ifs_ext2_u32 number,IfsExt2NodeType type,
                        const char *name,ifs_ext2_u8 bytes)
{
    RelocScan *s=opaque;
    if(bytes==1u && name[0]=='.') {
        if(number!=s->current || s->dot++){s->rc=IFS_FS_CORRUPT;return 1;}
        return 0;
    }
    if(bytes==2u && name[0]=='.' && name[1]=='.') {
        if(number!=s->parent || s->dotdot++){s->rc=IFS_FS_CORRUPT;return 1;}
        return 0;
    }
    if(!bytes || number<11u || s->plan->count>=s->plan->capacity) {
        s->rc=IFS_FS_CORRUPT;return 1;
    }
    IfsExt2Inode inode;
    s->rc=status(ifs_ext2_read_inode(&s->v->media.fs,number,&inode,
                                   s->scratch,ALLOC_BS));
    if(s->rc!=IFS_FS_OK)return 1;
    const IfsExt2NodeType actual=ifs_ext2_inode_type(&inode);
    if((type!=IFS_EXT2_NODE_UNKNOWN && type!=actual) ||
       (actual!=IFS_EXT2_NODE_REGULAR && actual!=IFS_EXT2_NODE_DIRECTORY &&
        actual!=IFS_EXT2_NODE_SYMLINK && actual!=IFS_EXT2_NODE_CHARACTER &&
        actual!=IFS_EXT2_NODE_BLOCK && actual!=IFS_EXT2_NODE_FIFO &&
        actual!=IFS_EXT2_NODE_SOCKET) ||
       (actual!=IFS_EXT2_NODE_DIRECTORY && !inode.links_count)) {
        s->rc=IFS_FS_UNSUPPORTED;return 1;
    }
    if(actual!=IFS_EXT2_NODE_DIRECTORY && reloc_bit(s->inodes,number-1u)){
        uint32_t state=s->links[number-1u],seen=(state&0xffffu)+1u;
        if(!state || seen>(state>>16)){s->rc=IFS_FS_CORRUPT;return 1;}
        s->links[number-1u]=(state&0xffff0000u)|seen;return 0;
    }
    /* Claim the full directory chain just like a file; directory bytes
     * are hashed and moved without changing the inode or its references.
     * The root itself remains pinned during relocation. */
    s->rc=reloc_inode(s,&inode,&s->plan->files[s->plan->count]);
    if(s->rc!=IFS_FS_OK)return 1;
    if(actual!=IFS_EXT2_NODE_DIRECTORY)
        s->links[number-1u]=((uint32_t)inode.links_count<<16)|1u;
    ++s->plan->count;
    if(actual==IFS_EXT2_NODE_DIRECTORY) {
        if(s->queued>=s->plan->capacity){s->rc=IFS_FS_CORRUPT;return 1;}
        s->directories[s->queued++]=(RelocDirectory){number,s->current};
        ++s->children;
    }
    return 0;
}
/* Reconstruct the complete native allocation ownership, checking free
 * counters and reserved blocks before any relocation is permitted. */
static int reloc_snapshot(CommonVolume *v,RelocPlan **out,uint8_t **bitmap,
                          int recovering)
{
    *out=NULL;*bitmap=NULL;
    int rc=alloc_geometry_state(v,recovering);if(rc!=IFS_FS_OK)return rc;
    uint8_t sb[ALLOC_BS],journal[ALLOC_BS],gdt[ALLOC_BS],map[ALLOC_BS];
    uint32_t total=0;
    rc=ej_load(&v->host,sb,journal,&total);
    if(rc==IFS_FS_NOT_FOUND){
        total=v->media.fs.total_blocks;
        rc=jread(&v->host,0u,sb);if(rc!=IFS_FS_OK)return rc;
    } else {
        if(rc!=IFS_FS_OK)return rc;
        if(ej_u32(journal+12u))return IFS_FS_CORRUPT;
    }
    if(total!=v->media.fs.total_blocks)return IFS_FS_CORRUPT;
    const uint32_t cap=v->media.fs.total_inodes;
    if(!cap || cap>128u*1024u)return IFS_FS_UNSUPPORTED;
    const size_t nb=((size_t)total+7u)/8u,ib=((size_t)cap+7u)/8u;
    RelocPlan *p=v->host.allocate(v->host.context,sizeof(*p));
    if(!p)return IFS_FS_NO_MEMORY;
    memset(p,0,sizeof(*p));p->capacity=cap;p->total=total;
    p->files=v->host.allocate(v->host.context,(size_t)cap*sizeof(*p->files));
    if(p->files)memset(p->files,0,(size_t)cap*sizeof(*p->files));
    uint8_t *used=v->host.allocate(v->host.context,nb);
    uint8_t *owned=v->host.allocate(v->host.context,nb);
    uint8_t *inodes=v->host.allocate(v->host.context,ib);
    uint32_t *links=v->host.allocate(v->host.context,
                                     (size_t)v->media.fs.total_inodes*sizeof(*links));
    uint16_t *xrefs=v->host.allocate(v->host.context,(size_t)total*sizeof(*xrefs));
    RelocDirectory *dirs=v->host.allocate(v->host.context,(size_t)cap*sizeof(*dirs));
    void *work=scratch(v),*lookup=scratch(v);
    if(!p->files || !used || !owned || !inodes || !links || !xrefs || !dirs ||
       !work || !lookup) {
        rc=IFS_FS_NO_MEMORY;goto done;
    }
    memset(used,0,nb);memset(owned,0,nb);memset(inodes,0,ib);
    memset(links,0,(size_t)v->media.fs.total_inodes*sizeof(*links));
    memset(xrefs,0,(size_t)total*sizeof(*xrefs));
    rc=jread(&v->host,1u,gdt);if(rc!=IFS_FS_OK)goto done;
    const uint32_t groups=v->media.fs.group_count;
    for(uint32_t g=0;g<groups;++g) {
        const uint32_t base=g*32768u;
        const uint32_t span=total-base>32768u?32768u:total-base;
        const uint8_t *d=gdt+g*32u;
        if(span<=68u || alloc_u32(d)!=base+2u ||
           alloc_u32(d+4u)!=base+3u || alloc_u32(d+8u)!=base+4u) {
            rc=IFS_FS_CORRUPT;goto done;
        }
        rc=jread(&v->host,base+2u,map);if(rc!=IFS_FS_OK)goto done;
        uint32_t free_count=0;
        for(uint32_t k=0;k<span;++k) {
            const uint32_t n=base+k;
            const int bit=reloc_bit(map,k);
            if(bit)reloc_mark(used,n);else ++free_count;
            if(k<68u) {
                if(!bit){rc=IFS_FS_CORRUPT;goto done;}
                reloc_mark(owned,n);
            }
        }
        if(!recovering && free_count!=alloc_u16(d+12u)){
            rc=IFS_FS_CORRUPT;goto done;
        }
        p->free_blocks+=free_count;
    }
    if(!recovering && (p->free_blocks!=v->media.fs.free_blocks ||
       p->free_blocks!=alloc_u32(sb+1024u+12u))) {
        rc=IFS_FS_CORRUPT;goto done;
    }
    RelocScan scan={.v=v,.plan=p,.used=used,.owned=owned,
                    .inodes=inodes,.links=links,.xrefs=xrefs,.scratch=lookup,
                    .directories=dirs,
                    .queued=1u,.rc=IFS_FS_OK};
    IfsExt2Inode root;
    rc=status(engine()->root(&v->media,&root,work,ALLOC_BS));
    if(rc!=IFS_FS_OK)goto done;
    if(root.number!=2u || ifs_ext2_inode_type(&root)!=IFS_EXT2_NODE_DIRECTORY) {
        rc=IFS_FS_CORRUPT;goto done;
    }
    rc=reloc_inode(&scan,&root,NULL);if(rc!=IFS_FS_OK)goto done;
    dirs[0]=(RelocDirectory){2u,2u};
    /* Iterative traversal bounds memory and cannot recurse through a
     * corrupt directory graph. Inode ownership rejects aliases/cycles. */
    uint32_t group_dirs[128]={0};
    for(uint32_t head=0u;head<scan.queued;++head) {
        IfsExt2Inode dir;
        rc=status(ifs_ext2_read_inode(&v->media.fs,dirs[head].inode,&dir,lookup,ALLOC_BS));
        if(rc!=IFS_FS_OK)goto done;
        scan.current=dir.number;scan.parent=dirs[head].parent;
        scan.dot=scan.dotdot=scan.children=0u;
        IfsExt2Status st=ifs_ext2_iterate_directory(&v->media.fs,&dir,
                             reloc_dirent,&scan,work,ALLOC_BS);
        if(scan.rc!=IFS_FS_OK){rc=scan.rc;goto done;}
        if(st!=IFS_EXT2_OK){rc=status(st);goto done;}
        if(scan.dot!=1u || scan.dotdot!=1u ||
           dir.links_count!=scan.children+2u){rc=IFS_FS_CORRUPT;goto done;}
        ++group_dirs[(dir.number-1u)/1024u];
    }
    for(uint32_t block=0u;block<total;++block)if(xrefs[block]){
        rc=jread(&v->host,block,map);if(rc!=IFS_FS_OK)goto done;
        if(!xattr_block_valid(map) ||
           alloc_u32(map+4u)!=xrefs[block]){rc=IFS_FS_CORRUPT;goto done;}
    }
    /* Reserved inode numbers are fixed in the native format; any other
     * allocated inode must have been seen exactly once in the directory tree. */
    uint64_t free_inodes=0;
    for(uint32_t g=0;g<groups;++g) {
        rc=jread(&v->host,g*32768u+3u,map);if(rc!=IFS_FS_OK)goto done;
        uint32_t count=0;
        for(uint32_t k=0;k<1024u;++k) {
            const uint32_t i=g*1024u+k;
            const int bit=reloc_bit(map,k);
            /* A block move cannot legitimately orphan an inode. Refuse
             * ambiguous allocation rather than silently freeing a file. */
            if(bit!=(i<10u || reloc_bit(inodes,i))) {
                rc=IFS_FS_CORRUPT;goto done;
            }
            if(!(i<10u || reloc_bit(inodes,i)))++count;
            if(reloc_bit(inodes,i) && links[i] &&
               (links[i]&0xffffu)!=(links[i]>>16)){
                rc=IFS_FS_CORRUPT;goto done;
            }
        }
        if(!recovering && (count!=alloc_u16(gdt+g*32u+14u) ||
           group_dirs[g]!=alloc_u16(gdt+g*32u+16u))){
            rc=IFS_FS_CORRUPT;goto done;
        }
        free_inodes+=count;
    }
    if((!recovering && free_inodes!=alloc_u32(sb+1024u+16u)) ||
       (!recovering && memcmp(used,owned,nb))) {
        rc=IFS_FS_CORRUPT;goto done;
    }
    if(recovering){
        uint64_t free_total=0u;
        for(uint32_t g=0u;g<groups;++g){
            const uint32_t base=g*32768u;
            const uint32_t span=total-base>32768u?32768u:total-base;
            memset(map,0,sizeof(map));uint32_t free_count=0u;
            for(uint32_t k=0u;k<32768u;++k){
                int allocated=k>=span || reloc_bit(owned,base+k);
                if(allocated)reloc_mark(map,k);else ++free_count;
            }
            rc=jwrite(&v->host,base+2u,map);if(rc!=IFS_FS_OK)goto done;
            alloc_p16(gdt+g*32u+12u,free_count);free_total+=free_count;
            /* Bits beyond the 1024 usable inodes are reserved on disk. */
            memset(map,0,128u);memset(map+128u,0xff,sizeof(map)-128u);
            uint32_t free_inode_count=0u;
            for(uint32_t k=0u;k<1024u;++k){
                const uint32_t inode=g*1024u+k;
                if(inode<10u || reloc_bit(inodes,inode))reloc_mark(map,k);
                else ++free_inode_count;
            }
            rc=jwrite(&v->host,base+3u,map);if(rc!=IFS_FS_OK)goto done;
            alloc_p16(gdt+g*32u+14u,free_inode_count);
            alloc_p16(gdt+g*32u+16u,group_dirs[g]);
        }
        rc=jwrite(&v->host,1u,gdt);if(rc!=IFS_FS_OK)goto done;
        rc=native_reloc_gdt(v,gdt);if(rc!=IFS_FS_OK)goto done;
        alloc_p32(sb+1024u+12u,(uint32_t)free_total);
        alloc_p32(sb+1024u+16u,(uint32_t)free_inodes);
        rc=jwrite(&v->host,0u,sb);if(rc!=IFS_FS_OK)goto done;
        rc=native_reloc_super(v,sb);if(rc!=IFS_FS_OK)goto done;
        if(v->host.flush(v->host.context)!=0){rc=IFS_FS_IO_ERROR;goto done;}
        AllocTxn state={.v=v};rc=native_reloc_state(&state,1u);
        if(rc!=IFS_FS_OK)goto done;
        v->media.fs.free_blocks=free_total;
        v->media.fs.super.free_blocks_count=(uint32_t)free_total;
        v->media.fs.super.free_inodes_count=(uint32_t)free_inodes;
        v->media.fs.state=1u;memcpy(used,owned,nb);
    }
    *out=p;*bitmap=used;p=NULL;used=NULL;rc=IFS_FS_OK;
done:
    unscratch(v,work);unscratch(v,lookup);
    if(used)v->host.release(v->host.context,used);
    if(owned)v->host.release(v->host.context,owned);
    if(inodes)v->host.release(v->host.context,inodes);
    if(links)v->host.release(v->host.context,links);
    if(xrefs)v->host.release(v->host.context,xrefs);
    if(dirs)v->host.release(v->host.context,dirs);
    reloc_free(v,p);return rc;
}
/* Native ownership snapshot: never infer free space from file extents. */
static int allocation_map(void *session,uint64_t first,IfsFsAllocationRangeV2 *ranges,
                          uint32_t capacity,uint32_t *written)
{
    if(!written)return IFS_FS_INVALID;
    *written=0u;
    CommonVolume *v=session_lookup(session);
    if(!valid(v)||!ranges||!capacity||first>v->host.volume_bytes)
        return IFS_FS_INVALID;
    RelocPlan *p=NULL;uint8_t *used=NULL;
    int rc=reloc_snapshot(v,&p,&used,0);
    if(rc!=IFS_FS_OK)return rc;
    uint64_t end=(uint64_t)p->total*ALLOC_BS,limit=v->host.volume_bytes,at=first;
    if(end>limit){rc=IFS_FS_CORRUPT;goto done;}
    if(at==limit){rc=IFS_FS_END;goto done;}
    while(at<limit && *written<capacity) {
        if(reloc_cancel(v)){rc=IFS_FS_BUSY;goto done;}
        uint64_t next;uint32_t state;
        if(at>=end){next=limit;state=IFS_FS_SPACE_RESERVED;}
        else {
            uint32_t block=(uint32_t)(at/ALLOC_BS);
            int allocated=reloc_bit(used,block);
            state=allocated?IFS_FS_SPACE_ALLOCATED:IFS_FS_SPACE_FREE;
            ++block;
            while(block<p->total && reloc_bit(used,block)==allocated)++block;
            next=(uint64_t)block*ALLOC_BS;
        }
        ranges[(*written)++]=(IfsFsAllocationRangeV2){at,next-at,state,0u};
        at=next;
    }
    rc=IFS_FS_OK;
done:
    if(rc!=IFS_FS_OK)*written=0u;
    v->host.release(v->host.context,used);reloc_free(v,p);
    return rc;
}
static int guarded_allocation_map(void *v,uint64_t first,IfsFsAllocationRangeV2 *ranges,
                                  uint32_t capacity,uint32_t *written)
{
    if(written)*written=0u;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    return v2_leave_operation(allocation_map(v,first,ranges,capacity,written));
}
static const IfsFsAllocationOpsV2 allocation_group={
    .header={IFS_FS_GROUP_ABI_V2,sizeof(IfsFsAllocationOpsV2),
             IFS_FS_GROUP_ALLOCATION,0u,IFS_FS_ALLOCATION_ALL},
    .map=guarded_allocation_map
};

static int reloc_plan(void *volume,const char *path,uint32_t policy,void **out)
{
    if(!out)return IFS_FS_INVALID;
    *out=NULL;
    CommonVolume *v=session_lookup(volume);
    if(!valid(v) || !path)return IFS_FS_INVALID;
    if(strcmp(path,"/") || (policy!=0u && policy!=10u))return IFS_FS_UNSUPPORTED;
    if(v->reloc_plan || reloc_generation==UINTPTR_MAX)return IFS_FS_BUSY;
    RelocPlan *p=NULL;uint8_t *used=NULL;
    int rc=reloc_snapshot(v,&p,&used,0);if(rc!=IFS_FS_OK)return rc;
    uint32_t cursor=0;
    for(uint32_t i=0;i<p->count;++i) {
        RelocFile *f=&p->files[i];
        if(!f->data_blocks)continue;
        f->reserve=policy?(f->data_blocks+9u)/10u:0u;
        const uint32_t need=f->data_blocks+f->reserve;
        uint32_t run=0;
        for(;cursor<p->total;++cursor) {
            if(reloc_cancel(v)){rc=IFS_FS_BUSY;goto done;}
            run=reloc_bit(used,cursor)?0u:run+1u;
            if(run==need)break;
        }
        if(cursor==p->total){rc=IFS_FS_NO_SPACE;goto done;}
        f->target=cursor+1u-need;
        for(uint32_t n=f->target;n<=cursor;++n)reloc_mark(used,n);
        ++cursor;
    }
    v->reloc_plan=p;v->reloc_token=++reloc_generation;
    *out=(void*)v->reloc_token;p=NULL;rc=IFS_FS_OK;
done:
    v->host.release(v->host.context,used);reloc_free(v,p);return rc;
}
static int reloc_set_allocated(AllocTxn *t,uint32_t n,int allocate)
{
    if(n>=t->v->media.fs.total_blocks || n%32768u<68u)return IFS_FS_CORRUPT;
    AllocPatch *gd,*map;uint8_t *d;uint32_t span;
    int rc=alloc_group(t,n/32768u,&gd,&d,&span);
    if(rc!=IFS_FS_OK)return rc;
    rc=alloc_patch(t,alloc_u32(d),&map);if(rc!=IFS_FS_OK)return rc;
    const uint32_t k=n%32768u;
    if(k>=span || reloc_bit(map->after,k)==allocate)return IFS_FS_CORRUPT;
    uint32_t free_count=alloc_u16(d+12u);
    const uint8_t mask=(uint8_t)(1u<<(k%8u));
    if(allocate) {
        if(!free_count)return IFS_FS_CORRUPT;
        map->after[k/8u]|=mask;--free_count;
    } else {
        if(free_count>=span-68u)return IFS_FS_CORRUPT;
        map->after[k/8u]&=(uint8_t)~mask;++free_count;
    }
    alloc_p16(d+12u,free_count);gd->dirty=1;map->dirty=1;
    return IFS_FS_OK;
}
static int reloc_one(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                     uint32_t logical,uint32_t dest)
{
    IfsExt2BlockPath path;
    if(ifs_ext2_block_to_path(ALLOC_BS,logical,&path)!=IFS_EXT2_OK ||
       !path.depth || path.depth>4u)return IFS_FS_CORRUPT;
    AllocPatch *owner=ip;
    uint8_t *ptr=raw+40u+4u*path.offsets[0];
    for(unsigned level=0;level<path.depth;++level) {
        const uint32_t n=alloc_u32(ptr);
        if(!n || n==dest)return IFS_FS_CORRUPT;
        AllocPatch *src;
        int rc=alloc_checked(t,n,&src);if(rc!=IFS_FS_OK)return rc;
        if(level+1u==path.depth) {
            AllocPatch *dst;
            rc=reloc_set_allocated(t,dest,1);if(rc!=IFS_FS_OK)return rc;
            rc=alloc_patch(t,dest,&dst);if(rc!=IFS_FS_OK)return rc;
            memcpy(dst->after,src->after,ALLOC_BS);dst->dirty=1;
            alloc_p32(ptr,dest);owner->dirty=1;
            return reloc_set_allocated(t,n,0);
        }
        owner=src;ptr=src->after+4u*path.offsets[level+1u];
    }
    return IFS_FS_CORRUPT;
}
static int reloc_execute(void *volume,void *token,uint64_t *moved)
{
    if(!moved)return IFS_FS_INVALID;
    *moved=0;
    CommonVolume *v=session_lookup(volume);
    int rc=alloc_profile(v);if(rc!=IFS_FS_OK)return rc;
    if(!token || (uintptr_t)token!=v->reloc_token || !v->reloc_plan)
        return IFS_FS_INVALID;
    RelocPlan *p=v->reloc_plan;
    if(p->executed)return IFS_FS_BUSY;
    /* A plan belongs to this exclusive mount only. CREATE/WRITE are
     * blocked while it exists; no allocator can consume reserved targets. */
    p->executed=-1;
    for(uint32_t i=0;i<p->count;++i) {
        RelocFile *f=&p->files[i];
        uint32_t logical=0u,ordinal=0u;
        while(ordinal<f->data_blocks) {
            uint64_t batch_moved=0u;
            AllocTxn t={.v=v,.hint=v->allocation_hint};
            AllocPatch *ip;uint8_t *raw;
            rc=alloc_inode(&t,f->inode,&ip,&raw);
            if(rc==IFS_FS_OK) {
                uint32_t batch=0u;
                while(logical<f->blocks && batch<24u){
                    uint32_t current=logical++;
                    if(!reloc_bit(f->present,current))continue;
                    rc=reloc_one(&t,ip,raw,current,f->target+ordinal);
                    if(rc!=IFS_FS_OK)break;
                    uint64_t offset=(uint64_t)current*ALLOC_BS;
                    uint64_t bytes=f->size-offset;
                    batch_moved+=bytes<ALLOC_BS?bytes:ALLOC_BS;
                    ++ordinal;++batch;
                }
                if(rc==IFS_FS_OK && !batch)rc=IFS_FS_CORRUPT;
            }
            /* Net allocation is zero. The UUID-bound native redo area
             * checkpoints destination, pointer and both bitmaps. */
            if(rc==IFS_FS_OK)rc=ej_commit(&t);
            alloc_release(&t);
            if(rc!=IFS_FS_OK)return rc;
            *moved+=batch_moved;
        }
    }
    p->executed=1;return IFS_FS_OK;
}
static int reloc_verify(void *volume,void *token)
{
    CommonVolume *v=session_lookup(volume);
    if(!valid(v) || !token || (uintptr_t)token!=v->reloc_token ||
       !v->reloc_plan)return IFS_FS_INVALID;
    RelocPlan *p=v->reloc_plan;
    if(p->executed!=1)return IFS_FS_INVALID;
    RelocPlan *now=NULL;uint8_t *used=NULL;
    int rc=reloc_snapshot(v,&now,&used,0);if(rc!=IFS_FS_OK)return rc;
    void *work=scratch(v);
    if(!work){rc=IFS_FS_NO_MEMORY;goto done;}
    if(now->count!=p->count || now->free_blocks!=p->free_blocks) {
        rc=IFS_FS_CORRUPT;goto done;
    }
    for(uint32_t i=0;i<p->count;++i) {
        const RelocFile *f=&p->files[i],*g=&now->files[i];
        if(f->inode!=g->inode || f->size!=g->size ||
           memcmp(f->digest,g->digest,32u)) {
            rc=IFS_FS_CORRUPT;goto done;
        }
        IfsExt2Inode inode;
        rc=status(ifs_ext2_read_inode(&v->media.fs,f->inode,&inode,work,ALLOC_BS));
        if(rc!=IFS_FS_OK)goto done;
        uint32_t ordinal=0u;
        for(uint32_t j=0;j<f->blocks;++j) {
            ifs_ext2_u64 physical=0;int hole=0;
            rc=status(ifs_ext2_map_file_block(&v->media.fs,&inode,j,
                                              &physical,&hole,work,ALLOC_BS));
            if(rc!=IFS_FS_OK)goto done;
            if(reloc_bit(f->present,j)){
                if(hole || physical!=f->target+ordinal){rc=IFS_FS_CORRUPT;goto done;}
                ++ordinal;
            }else if(!hole){rc=IFS_FS_CORRUPT;goto done;}
        }
        if(ordinal!=f->data_blocks){rc=IFS_FS_CORRUPT;goto done;}
        for(uint32_t j=0;j<f->reserve;++j)
            if(reloc_bit(used,f->target+f->data_blocks+j)) {
                rc=IFS_FS_CORRUPT;goto done;
            }
    }
    rc=IFS_FS_OK;
done:
    unscratch(v,work);v->host.release(v->host.context,used);
    reloc_free(v,now);return rc;
}
/* Mount owns replay before the reader observes metadata. The explicit
 * V2 recovery operation reports the actual transaction completed under
 * this lease, once, and confirms that no dirty journal remains. A failed
 * in-session mutation requires a fresh exclusive mount to discard stale
 * caches before replay; never recover under a live relocation plan. */
static int recover_native_mount(CommonVolume *v)
{
    RelocPlan *snapshot=NULL;
    uint8_t *used=NULL,sb[ALLOC_BS],journal[ALLOC_BS];
    uint32_t total=0;
    int rc=ej_load(&v->host,sb,journal,&total);
    if(rc!=IFS_FS_NOT_FOUND)return rc==IFS_FS_OK?IFS_FS_CORRUPT:rc;
    rc=reloc_snapshot(v,&snapshot,&used,1);
    if(used)v->host.release(v->host.context,used);
    reloc_free(v,snapshot);
    return rc;
}

static int guarded_reloc_recover(void *volume,uint32_t flags,uint64_t *repaired)
{
    if(repaired)*repaired=0u;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);
    int rc=IFS_FS_INVALID;
    if(!repaired || flags || !valid(v))goto done;
    if(v->host.capabilities&IFS_FS_HOST_READ_ONLY){rc=IFS_FS_ACCESS;goto done;}
    if(v->reloc_plan || v->mutation_fault){rc=IFS_FS_BUSY;goto done;}
    uint8_t sb[ALLOC_BS],journal[ALLOC_BS];uint32_t total=0;
    rc=ej_load(&v->host,sb,journal,&total);
    if(rc==IFS_FS_NOT_FOUND){
        if(v->media.fs.state==1u){rc=IFS_FS_OK;goto report;}
        if(v->media.fs.state!=2u){rc=IFS_FS_CORRUPT;goto done;}
        RelocPlan *snapshot=NULL;uint8_t *used=NULL;
        rc=reloc_snapshot(v,&snapshot,&used,1);
        if(used)v->host.release(v->host.context,used);
        reloc_free(v,snapshot);
        if(rc==IFS_FS_OK)*repaired=1u;
        goto done;
    }
    if(rc!=IFS_FS_OK)goto done;
    if(ej_u32(journal+12u)){
        rc=IFS_FS_CORRUPT;goto done;
    }
report:
    *repaired=v->mount_recovered;v->mount_recovered=0u;
done:
    return v2_leave_operation(rc);
}
static int guarded_reloc_plan(void *v,const char *path,uint32_t policy,void **out)
{
    if(out)*out=NULL;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    return v2_leave_operation(reloc_plan(v,path,policy,out));
}
static int guarded_reloc_execute(void *v,void *plan,uint64_t *moved)
{
    if(moved)*moved=0;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    return v2_leave_operation(reloc_execute(v,plan,moved));
}
static int guarded_reloc_verify(void *v,void *plan)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    return v2_leave_operation(reloc_verify(v,plan));
}
static void guarded_reloc_release(void *volume,void *plan)
{
    if(!v2_enter_operation())return;
    CommonVolume *v=session_lookup(volume);
    if(mounted_session(v) && plan && (uintptr_t)plan==v->reloc_token)reloc_discard(v);
    (void)v2_leave_operation(IFS_FS_OK);
}

#endif

/* Expose verified physical allocation runs through Common V2. */
/* Publish maximal physically contiguous extents, not individual blocks.
 * Pagination is by extent number. Scan through EOF even if the page is
 * already full: a later corrupt block must never qualify a prefix. */
static void emit_map_run(const IfsFsExtentV2 *run,uint64_t first,
                         uint64_t *index,IfsFsExtentV2 *out,
                         uint32_t capacity,uint32_t *count)
{
    if(!run->length)return;
    if(*index>=first && *count<capacity)out[(*count)++]=*run;
    ++*index;
}
static int extent_map(void *volume,const char *path,uint64_t first_extent,
                      IfsFsExtentV2 *extents,uint32_t capacity,uint32_t *written)
{
    CommonVolume *v=session_lookup(volume);
    IfsExt2Inode inode;
    uint64_t index=0u;
    uint32_t count=0u;
    IfsFsExtentV2 run={0};
    if(written)*written=0u;
    if(!valid(v) || !path || !written || !capacity || !extents)
        return IFS_FS_INVALID;
    void *work=scratch(v);
    if(!work)return IFS_FS_NO_MEMORY;
    int rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc!=IFS_FS_OK)goto done;
    const IfsExt2NodeType type=ifs_ext2_inode_type(&inode);
    if(type!=IFS_EXT2_NODE_REGULAR && type!=IFS_EXT2_NODE_DIRECTORY){
        rc=IFS_FS_UNSUPPORTED;goto done;
    }
    const uint64_t unit=v->media.fs.block_size;
    if(!unit){rc=IFS_FS_CORRUPT;goto done;}
    const uint64_t blocks=inode.size/unit+(inode.size%unit!=0u);
    if(blocks>UINT32_MAX){rc=IFS_FS_UNSUPPORTED;goto done;}
    for(uint64_t logical=0u;logical<blocks;++logical){
        ifs_ext2_u64 physical=0u;
        int hole=0;
        if(v->host.cancelled && !(logical&255u) &&
           v->host.cancelled(v->host.context)){rc=IFS_FS_BUSY;goto done;}
        IfsExt2Status st=ifs_ext2_map_file_block(&v->media.fs,&inode,
            (ifs_ext2_u32)logical,&physical,&hole,work,(uint32_t)unit);
        if(st!=IFS_EXT2_OK){rc=status(st);goto done;}
        const uint64_t off=logical*unit;
        const uint64_t bytes=inode.size-off<unit?inode.size-off:unit;
        if(hole){
            if(type==IFS_EXT2_NODE_DIRECTORY){rc=IFS_FS_CORRUPT;goto done;}
            if((run.flags&IFS_FS_EXTENT_HOLE) &&
               run.logical_offset+run.length==off){run.length+=bytes;continue;}
            emit_map_run(&run,first_extent,&index,extents,capacity,&count);
            run=(IfsFsExtentV2){.logical_offset=off,.length=bytes,
                                .flags=IFS_FS_EXTENT_HOLE};continue;
        }
        st=ifs_ext2_validate_allocated_data_block(&v->media.fs,physical,work,(uint32_t)unit);
        if(st!=IFS_EXT2_OK){rc=status(st);goto done;}
        if(physical>UINT64_MAX/unit){rc=IFS_FS_CORRUPT;goto done;}
        const uint64_t at=physical*unit;
        if(at>v->host.volume_bytes || bytes>v->host.volume_bytes-at){
            rc=IFS_FS_CORRUPT;goto done;
        }
        if(run.length && !run.flags && run.logical_offset+run.length==off &&
           run.physical_offset+run.length==at){
            run.length+=bytes;continue;
        }
        emit_map_run(&run,first_extent,&index,extents,capacity,&count);
        run=(IfsFsExtentV2){.logical_offset=off,.physical_offset=at,.length=bytes};
    }
    emit_map_run(&run,first_extent,&index,extents,capacity,&count);
    *written=count;
    rc=count?IFS_FS_OK:IFS_FS_END;
done:
    unscratch(v,work);return rc;
}
static int guarded_extent_map(void *volume, const char *path, uint64_t first_extent,
                      IfsFsExtentV2 *extents, uint32_t capacity,
                      uint32_t *written)
{
    if (written) *written=0u;
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(extent_map(volume,path,first_extent,extents,capacity,written));
}


static const IfsFsDefragOpsV2 defrag_group = {
    .header = { IFS_FS_GROUP_ABI_V2, sizeof(IfsFsDefragOpsV2),
        IFS_FS_GROUP_DEFRAG, 0u, IFS_FS_DEFRAG_MAP
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
        | IFS_FS_DEFRAG_PLAN | IFS_FS_DEFRAG_EXECUTE | IFS_FS_DEFRAG_VERIFY | IFS_FS_DEFRAG_RECOVER
#endif
    },
    .map = guarded_extent_map
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
    , .plan=guarded_reloc_plan,.execute=guarded_reloc_execute,
    .verify=guarded_reloc_verify,.recover=guarded_reloc_recover,
    .release_plan=guarded_reloc_release
#endif
};

/* Volume accounting includes committed native allocation changes.
 * Repair remains unadvertised. */
static int volume_query(void *mounted, IfsFsVolumeInfoV2 *out)
{
    CommonVolume *v = session_lookup(mounted);
    if (!valid(v) || !out || out->structure_bytes < sizeof(*out))
        return IFS_FS_INVALID;
    out->variant = 2u;
    out->block_bytes = v->media.fs.block_size;
    out->max_name_bytes = IFS_EXT2_MAX_NAME_LENGTH;
    out->total_bytes = v->media.fs.byte_size;
    out->free_bytes = v->media.fs.free_blocks * v->media.fs.block_size;
    return IFS_FS_OK;
}
static int guarded_volume_query(void *mounted, IfsFsVolumeInfoV2 *out)
{
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(volume_query(mounted,out));
}

static int volume_sync(void *mounted)
{
    CommonVolume *v = session_lookup(mounted);
    if (!valid(v)) return IFS_FS_INVALID;
    if (!v->media.writable) return IFS_FS_OK;
    return v->host.flush && v->host.flush(v->host.context) == 0 ?
        IFS_FS_OK : IFS_FS_IO_ERROR;
}
static int guarded_volume_sync(void *mounted)
{
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(volume_sync(mounted));
}
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
static int volume_check(void *mounted,uint32_t flags,uint64_t *errors)
{
    if(errors)*errors=0u;
    if(!errors || flags)return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(mounted);
    if(!valid(v))return v2_leave_operation(IFS_FS_INVALID);
    RelocPlan *snapshot=NULL;uint8_t *used=NULL;
    int rc=reloc_snapshot(v,&snapshot,&used,0);
    if(rc==IFS_FS_CORRUPT){*errors=1u;rc=IFS_FS_OK;}
    if(used)v->host.release(v->host.context,used);
    reloc_free(v,snapshot);return v2_leave_operation(rc);
}
static int volume_repair(void *mounted,uint32_t flags,uint64_t *repairs)
{
    if(repairs)*repairs=0u;
    if(!repairs || flags)return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(mounted);int rc=alloc_geometry_state(v,1);
    if(rc!=IFS_FS_OK)return v2_leave_operation(rc);
    if(!v->media.writable || (v->host.capabilities&IFS_FS_HOST_READ_ONLY))
        return v2_leave_operation(IFS_FS_ACCESS);
    if(v->reloc_plan || v->mutation_fault)return v2_leave_operation(IFS_FS_BUSY);
    if(v->media.fs.state==1u)return v2_leave_operation(IFS_FS_OK);
    if(v->media.fs.state!=2u)return v2_leave_operation(IFS_FS_CORRUPT);
    RelocPlan *snapshot=NULL;uint8_t *used=NULL;
    rc=reloc_snapshot(v,&snapshot,&used,1);
    if(rc==IFS_FS_OK)*repairs=1u;
    if(used)v->host.release(v->host.context,used);
    reloc_free(v,snapshot);return v2_leave_operation(rc);
}
static int volume_scrub(void *mounted,uint32_t flags,uint64_t *errors)
{
    if(errors)*errors=0u;
    if(!errors || flags)return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(mounted);
    if(!valid(v))return v2_leave_operation(IFS_FS_INVALID);
    RelocPlan *snapshot=NULL;uint8_t *used=NULL;
    int rc=reloc_snapshot(v,&snapshot,&used,0);
    if(rc==IFS_FS_CORRUPT){*errors=1u;rc=IFS_FS_OK;}
    if(used)v->host.release(v->host.context,used);
    reloc_free(v,snapshot);return v2_leave_operation(rc);
}
static int volume_trim(void *mounted,uint64_t offset,uint64_t length)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(mounted);int rc=alloc_profile(v);
    if(rc!=IFS_FS_OK)return v2_leave_operation(rc);
    if(!length || offset>v->host.volume_bytes ||
       length>v->host.volume_bytes-offset)return v2_leave_operation(IFS_FS_INVALID);
    if(!v->host.discard)return v2_leave_operation(IFS_FS_UNSUPPORTED);
    if(v->reloc_plan || v->mutation_fault)return v2_leave_operation(IFS_FS_BUSY);
    RelocPlan *snapshot=NULL;uint8_t *used=NULL;
    rc=reloc_snapshot(v,&snapshot,&used,0);if(rc!=IFS_FS_OK)goto done;
    uint64_t first=(offset+ALLOC_BS-1u)/ALLOC_BS;
    uint64_t limit=(offset+length)/ALLOC_BS;
    if(limit>v->media.fs.total_blocks)limit=v->media.fs.total_blocks;
    for(uint64_t block=first;block<limit;){
        while(block<limit && reloc_bit(used,(uint32_t)block))++block;
        uint64_t start=block;
        while(block<limit && !reloc_bit(used,(uint32_t)block))++block;
        if(block==start)continue;
        if(v->host.cancelled && v->host.cancelled(v->host.context)){
            rc=IFS_FS_BUSY;goto done;
        }
        if(v->host.discard(v->host.context,start*ALLOC_BS,
                           (block-start)*ALLOC_BS)!=0){rc=IFS_FS_IO_ERROR;goto done;}
    }
    rc=v->host.flush(v->host.context)==0?IFS_FS_OK:IFS_FS_IO_ERROR;
done:
    if(used)v->host.release(v->host.context,used);
    reloc_free(v,snapshot);return v2_leave_operation(rc);
}
static int volume_resize(void *mounted,uint64_t bytes,uint32_t flags)
{
    if(flags || bytes%ALLOC_BS)return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(mounted);int rc=alloc_profile(v);
    if(rc!=IFS_FS_OK)return v2_leave_operation(rc);
    if(v->reloc_plan || v->open_handles || v->mutation_fault)
        return v2_leave_operation(IFS_FS_BUSY);
    uint64_t old_blocks=v->media.fs.total_blocks,new_blocks=bytes/ALLOC_BS;
    if(new_blocks==old_blocks)return v2_leave_operation(IFS_FS_OK);
    if(!new_blocks || old_blocks%32768u || new_blocks%32768u ||
       new_blocks>128ull*32768u || bytes>v->host.volume_bytes)
        return v2_leave_operation(IFS_FS_UNSUPPORTED);
    uint32_t old_groups=(uint32_t)(old_blocks/32768u);
    uint32_t new_groups=(uint32_t)(new_blocks/32768u);
    if(new_blocks<old_blocks){
        int dirtied=0;
        RelocPlan *snapshot=NULL;uint8_t *used=NULL;
        rc=reloc_snapshot(v,&snapshot,&used,0);if(rc!=IFS_FS_OK)goto fail;
        for(uint32_t g=new_groups;g<old_groups;++g){
            for(uint32_t k=68u;k<32768u;++k)
                if(reloc_bit(used,g*32768u+k)){rc=IFS_FS_BUSY;goto shrink_done;}
            uint8_t inode_map[ALLOC_BS];
            rc=jread(&v->host,g*32768u+3u,inode_map);if(rc!=IFS_FS_OK)goto shrink_done;
            for(uint32_t i=0u;i<128u;++i)
                if(inode_map[i]){rc=IFS_FS_BUSY;goto shrink_done;}
        }
        uint8_t shrink_sb[ALLOC_BS],shrink_gdt[ALLOC_BS];
        rc=jread(&v->host,0u,shrink_sb);if(rc!=IFS_FS_OK)goto shrink_done;
        rc=jread(&v->host,1u,shrink_gdt);if(rc!=IFS_FS_OK)goto shrink_done;
        for(uint32_t g=new_groups;g<old_groups;++g){
            uint8_t *d=shrink_gdt+g*32u;
            if(alloc_u16(d+12u)!=32768u-68u || alloc_u16(d+14u)!=1024u ||
               alloc_u16(d+16u)){rc=IFS_FS_CORRUPT;goto shrink_done;}
            memset(d,0,32u);
        }
        AllocTxn dirty={.v=v};rc=native_reloc_state(&dirty,2u);
        if(rc!=IFS_FS_OK)goto shrink_done;
        dirtied=1;
        uint32_t removed=old_groups-new_groups;
        uint32_t free_blocks=alloc_u32(shrink_sb+1024u+12u)-removed*(32768u-68u);
        uint32_t free_inodes=alloc_u32(shrink_sb+1024u+16u)-removed*1024u;
        alloc_p32(shrink_sb+1024u,new_groups*1024u);
        alloc_p32(shrink_sb+1024u+4u,(uint32_t)new_blocks);
        alloc_p32(shrink_sb+1024u+12u,free_blocks);
        alloc_p32(shrink_sb+1024u+16u,free_inodes);
        alloc_p16(shrink_sb+1024u+58u,2u);
        for(uint32_t g=1u;g<new_groups;++g){
            uint8_t backup[1024u];memcpy(backup,shrink_sb+1024u,sizeof(backup));
            alloc_p16(backup+90u,g);
            rc=ifs_fs_host_write_bytes_v2(&v->host,
                 (uint64_t)g*32768u*ALLOC_BS,backup,sizeof(backup));
            if(rc!=IFS_FS_OK)goto shrink_done;
            rc=ifs_fs_host_write_bytes_v2(&v->host,
                 ((uint64_t)g*32768u+1u)*ALLOC_BS,shrink_gdt,ALLOC_BS);
            if(rc!=IFS_FS_OK)goto shrink_done;
        }
        if(v->host.flush(v->host.context)!=0){rc=IFS_FS_IO_ERROR;goto shrink_done;}
        rc=jwrite(&v->host,1u,shrink_gdt);if(rc!=IFS_FS_OK)goto shrink_done;
        if(v->host.flush(v->host.context)!=0){rc=IFS_FS_IO_ERROR;goto shrink_done;}
        rc=jwrite(&v->host,0u,shrink_sb);if(rc!=IFS_FS_OK)goto shrink_done;
        if(v->host.flush(v->host.context)!=0){rc=IFS_FS_IO_ERROR;goto shrink_done;}
        v->media.fs.total_blocks=new_blocks;v->media.fs.byte_size=bytes;
        v->media.fs.group_count=new_groups;v->media.fs.total_inodes=new_groups*1024u;
        v->media.fs.free_blocks=free_blocks;
        v->media.fs.super.blocks_count=(uint32_t)new_blocks;
        v->media.fs.super.inodes_count=new_groups*1024u;
        v->media.fs.super.free_blocks_count=free_blocks;
        v->media.fs.super.free_inodes_count=free_inodes;
        v->media.fs.super.group_count=new_groups;
        rc=native_reloc_state(&dirty,1u);
        if(rc==IFS_FS_OK){v->media.fs.state=1u;v->media.fs.super.state=1u;}
shrink_done:
        if(used)v->host.release(v->host.context,used);
        reloc_free(v,snapshot);
        if(dirtied && rc!=IFS_FS_OK)v->mutation_fault=1;
        return v2_leave_operation(rc);
    }
    uint32_t added=new_groups-old_groups;
    uint8_t sb[ALLOC_BS],gdt[ALLOC_BS],block[ALLOC_BS];
    rc=jread(&v->host,0u,sb);if(rc!=IFS_FS_OK)goto fail;
    rc=jread(&v->host,1u,gdt);if(rc!=IFS_FS_OK)goto fail;
    AllocTxn state={.v=v};rc=native_reloc_state(&state,2u);
    if(rc!=IFS_FS_OK)goto fail;
    memset(block,0,sizeof(block));
    for(uint32_t g=old_groups;g<new_groups;++g){
        uint32_t base=g*32768u;uint8_t *d=gdt+g*32u;
        alloc_p32(d,base+2u);alloc_p32(d+4u,base+3u);
        alloc_p32(d+8u,base+4u);alloc_p16(d+12u,32768u-68u);
        alloc_p16(d+14u,1024u);alloc_p16(d+16u,0u);
        memset(block,0,sizeof(block));
        for(uint32_t bit=0u;bit<68u;++bit)reloc_mark(block,bit);
        rc=jwrite(&v->host,base+2u,block);if(rc!=IFS_FS_OK)goto fail;
        memset(block,0xff,sizeof(block));memset(block,0,128u);
        rc=jwrite(&v->host,base+3u,block);if(rc!=IFS_FS_OK)goto fail;
        memset(block,0,sizeof(block));
        for(uint32_t i=0u;i<64u;++i){
            rc=jwrite(&v->host,base+4u+i,block);if(rc!=IFS_FS_OK)goto fail;
        }
    }
    uint32_t free_blocks=alloc_u32(sb+1024u+12u)+added*(32768u-68u);
    uint32_t free_inodes=alloc_u32(sb+1024u+16u)+added*1024u;
    alloc_p32(sb+1024u,(uint32_t)new_groups*1024u);
    alloc_p32(sb+1024u+4u,(uint32_t)new_blocks);
    alloc_p32(sb+1024u+12u,free_blocks);
    alloc_p32(sb+1024u+16u,free_inodes);
    alloc_p16(sb+1024u+58u,2u);
    for(uint32_t g=1u;g<new_groups;++g){
        uint8_t backup[1024u];memcpy(backup,sb+1024u,sizeof(backup));
        alloc_p16(backup+90u,g);
        rc=ifs_fs_host_write_bytes_v2(&v->host,(uint64_t)g*32768u*ALLOC_BS,
                                      backup,sizeof(backup));
        if(rc!=IFS_FS_OK)goto fail;
        rc=ifs_fs_host_write_bytes_v2(&v->host,
             ((uint64_t)g*32768u+1u)*ALLOC_BS,gdt,ALLOC_BS);
        if(rc!=IFS_FS_OK)goto fail;
    }
    if(v->host.flush(v->host.context)!=0){rc=IFS_FS_IO_ERROR;goto fail;}
    rc=jwrite(&v->host,1u,gdt);if(rc!=IFS_FS_OK)goto fail;
    if(v->host.flush(v->host.context)!=0){rc=IFS_FS_IO_ERROR;goto fail;}
    rc=jwrite(&v->host,0u,sb);if(rc!=IFS_FS_OK)goto fail;
    if(v->host.flush(v->host.context)!=0){rc=IFS_FS_IO_ERROR;goto fail;}
    v->media.fs.total_blocks=new_blocks;v->media.fs.byte_size=bytes;
    v->media.fs.group_count=new_groups;v->media.fs.total_inodes=new_groups*1024u;
    v->media.fs.free_blocks=free_blocks;
    v->media.fs.super.blocks_count=(uint32_t)new_blocks;
    v->media.fs.super.inodes_count=new_groups*1024u;
    v->media.fs.super.free_blocks_count=free_blocks;
    v->media.fs.super.free_inodes_count=free_inodes;
    v->media.fs.super.group_count=new_groups;
    rc=native_reloc_state(&state,1u);if(rc!=IFS_FS_OK)goto fail;
    v->media.fs.state=1u;v->media.fs.super.state=1u;
    return v2_leave_operation(IFS_FS_OK);
fail:
    v->mutation_fault=1;return v2_leave_operation(rc);
}
#endif

#if !defined(IFS_EXT2_FIRMWARE_BUILD)
/* Native EXT2 empty-volume formatting. The filesystem owns every on-disk
 * record; the caller provides only the exclusive, durable Common V2 lease.
 * This initial profile uses 4 KiB blocks, 256-byte inodes and complete
 * superblock/descriptor backups (no sparse-super, journal or extents).
 * No pathname, external formatter or kernel mount is used. */
enum { FMT_BLOCK=4096u, FMT_BPG=32768u, FMT_IPG=1024u,
       FMT_INODE_BYTES=256u, FMT_ITABLE=64u, FMT_META=68u };
static void fmt16(uint8_t *p,uint32_t x)
{ p[0]=(uint8_t)x;p[1]=(uint8_t)(x>>8); }
static void fmt32(uint8_t *p,uint32_t x)
{ fmt16(p,x);fmt16(p+2,x>>16); }
static int fmt_write(const IfsFsHostRuntimeV2 *h,uint64_t at,
                     const void *data,uint32_t n)
{
    if(h->cancelled && h->cancelled(h->context))return IFS_FS_BUSY;
    return ifs_fs_host_write_bytes_v2(h,at,data,n);
}
static void fmt_bit(uint8_t *bitmap,uint32_t bit)
{ bitmap[bit/8u]|=(uint8_t)(1u<<(bit%8u)); }
static int format_ext2(const IfsFsHostRuntimeV2 *h,uint32_t variant,
                        const char *label,uint32_t flags)
{
    if(!io_usable(h))return IFS_FS_INVALID;
    if((h->capabilities&IFS_FS_HOST_READ_ONLY) ||
       !(h->capabilities&IFS_FS_HOST_EXCLUSIVE) ||
       !(h->capabilities&IFS_FS_HOST_DURABLE))return IFS_FS_ACCESS;
    /* Without stable device identities, conservatively require all local
     * sessions closed before modifying any volume. */
    for(size_t i=0;i<IFS_EXT_V2_MAX_SESSIONS;++i)
        if(sessions[i].token)return IFS_FS_BUSY;
    if((variant!=0u && variant!=2u) || flags || h->logical_sector_bytes>FMT_BLOCK ||
       h->physical_sector_bytes>FMT_BLOCK ||
       h->volume_bytes%FMT_BLOCK)return IFS_FS_UNSUPPORTED;
    const uint64_t count=h->volume_bytes/FMT_BLOCK;
    /* A one-block group descriptor table holds up to 128 entries.
     * Refuse a short final group instead of rounding off its capacity. */
    if(count<4096u || count>128ull*FMT_BPG)return IFS_FS_UNSUPPORTED;
    /* Conventional ext2 owns the complete supplied block device.  Older
     * provider releases shortened s_blocks_count and hid a private redo
     * area after the filesystem; retain only the reader for recovering
     * those existing volumes and never create that non-native layout. */
    const uint32_t blocks=(uint32_t)count;
    const uint32_t groups=(blocks+FMT_BPG-1u)/FMT_BPG;
    const uint32_t tail=blocks-(groups-1u)*FMT_BPG;
    if(tail<=FMT_META+1u)return IFS_FS_UNSUPPORTED;
    const size_t label_bytes=label?strlen(label):0u;
    if(label_bytes>16u)return IFS_FS_INVALID;

    /* A new volume needs an independent identity; a missing entropy
     * callback must fail before the first destructive write, never
     * silently create another all-zero UUID. */
    uint8_t uuid[16]={0};
    const int entropy_status=ifs_fs_host_random_bytes_v2(h,uuid,sizeof(uuid));
    if(entropy_status!=IFS_FS_OK)return entropy_status;
    uuid[6]=(uint8_t)((uuid[6]&15u)|64u);
    uuid[8]=(uint8_t)((uuid[8]&63u)|128u);
    uint32_t now=0u;
    if(h->realtime_ns) {
        const uint64_t seconds=h->realtime_ns(h->context)/1000000000ull;
        if(seconds<=UINT32_MAX)now=(uint32_t)seconds;
    }

    uint8_t block[FMT_BLOCK]={0},desc[FMT_BLOCK]={0},sb[1024]={0};
    uint32_t free_blocks=0u;
    int rc;
    /* Clear the primary signature first. No new valid superblock is
     * published until all allocation metadata and root data are durable. */
    for(uint32_t g=0u;g<groups;++g) {
        rc=fmt_write(h,(uint64_t)g*FMT_BPG*FMT_BLOCK,block,sizeof(block));
        if(rc!=IFS_FS_OK)return rc;
    }
    if(h->flush(h->context)!=0)return IFS_FS_IO_ERROR;

    for(uint32_t g=0u;g<groups;++g) {
        const uint32_t base=g*FMT_BPG;
        const uint32_t span=g+1u==groups?tail:FMT_BPG;
        const uint32_t used=FMT_META+(g==0u?1u:0u);
        const uint32_t available=span-used;
        uint8_t *d=desc+g*32u;
        fmt32(d,base+2u);fmt32(d+4,base+3u);fmt32(d+8,base+4u);
        fmt16(d+12,available);fmt16(d+14,FMT_IPG-(g==0u?10u:0u));
        fmt16(d+16,g==0u?1u:0u);
        free_blocks+=available;
        /* Mark metadata and nonexistent tail blocks allocated. */
        memset(block,0,sizeof(block));
        for(uint32_t bit=0u;bit<used;++bit)fmt_bit(block,bit);
        for(uint32_t bit=span;bit<FMT_BPG;++bit)fmt_bit(block,bit);
        rc=fmt_write(h,(uint64_t)(base+2u)*FMT_BLOCK,block,sizeof(block));
        if(rc!=IFS_FS_OK)return rc;
        /* Inode bits 0..9 are reserved in group zero (root is inode 2).
         * Bits beyond the declared inode count are unavailable. */
        memset(block,0xff,sizeof(block));
        memset(block,0,FMT_IPG/8u);
        if(!g){block[0]=0xffu;block[1]=3u;}
        rc=fmt_write(h,(uint64_t)(base+3u)*FMT_BLOCK,block,sizeof(block));
        if(rc!=IFS_FS_OK)return rc;
        for(uint32_t i=0u;i<FMT_ITABLE;++i) {
            memset(block,0,sizeof(block));
            if(!g && !i) {
                uint8_t *inode=block+FMT_INODE_BYTES;
                fmt16(inode,0040755u);
                fmt32(inode+4,FMT_BLOCK);
                fmt32(inode+8,now);fmt32(inode+12,now);fmt32(inode+16,now);
                fmt16(inode+26,2u);fmt32(inode+28,FMT_BLOCK/512u);
                fmt32(inode+40,FMT_META);
            }
            rc=fmt_write(h,(uint64_t)(base+4u+i)*FMT_BLOCK,block,sizeof(block));
            if(rc!=IFS_FS_OK)return rc;
        }
    }
    memset(block,0,sizeof(block));
    fmt32(block,2u);fmt16(block+4,12u);block[6]=1u;block[7]=2u;block[8]='.';
    fmt32(block+12,2u);fmt16(block+16,FMT_BLOCK-12u);
    block[18]=2u;block[19]=2u;block[20]='.';block[21]='.';
    rc=fmt_write(h,(uint64_t)FMT_META*FMT_BLOCK,block,sizeof(block));
    if(rc!=IFS_FS_OK)return rc;
    for(uint32_t g=0u;g<groups;++g) {
        rc=fmt_write(h,((uint64_t)g*FMT_BPG+1u)*FMT_BLOCK,desc,sizeof(desc));
        if(rc!=IFS_FS_OK)return rc;
    }
    if(h->flush(h->context)!=0)return IFS_FS_IO_ERROR;

    fmt32(sb,groups*FMT_IPG);fmt32(sb+4,blocks);
    fmt32(sb+12,free_blocks);fmt32(sb+16,groups*FMT_IPG-10u);
    fmt32(sb+24,2u);fmt32(sb+28,2u);
    fmt32(sb+32,FMT_BPG);fmt32(sb+36,FMT_BPG);fmt32(sb+40,FMT_IPG);
    fmt32(sb+48,now);fmt16(sb+54,0xffffu);
    fmt16(sb+56,0xef53u);fmt16(sb+58,1u);fmt16(sb+60,1u);
    fmt32(sb+64,now);fmt32(sb+76,1u);
    fmt32(sb+84,11u);fmt16(sb+88,FMT_INODE_BYTES);
    fmt32(sb+92,IFS_EXT2_FEATURE_COMPAT_EXT_ATTR);
    fmt32(sb+96,2u); /* directory entry file-type feature */
    fmt32(sb+100,2u); /* large-file read-only compatibility feature */
    memcpy(sb+104,uuid,sizeof(uuid));
    if(label_bytes)memcpy(sb+120,label,label_bytes);
    fmt16(sb+254,32u);
    for(uint32_t g=1u;g<groups;++g) {
        fmt16(sb+90,g);
        rc=fmt_write(h,(uint64_t)g*FMT_BPG*FMT_BLOCK,sb,sizeof(sb));
        if(rc!=IFS_FS_OK)return rc;
    }
    if(h->flush(h->context)!=0)return IFS_FS_IO_ERROR;
    fmt16(sb+90,0u);
    rc=fmt_write(h,1024u,sb,sizeof(sb));
    if(rc!=IFS_FS_OK)return rc;
    if(h->flush(h->context)!=0) {
        memset(sb,0,sizeof(sb));
        (void)ifs_fs_host_write_bytes_v2(h,1024u,sb,sizeof(sb));
        (void)h->flush(h->context);
        return IFS_FS_IO_ERROR;
    }
    uint32_t observed=0u;
    rc=probe(h,&observed);
    return rc!=IFS_FS_OK?rc:observed==2u?IFS_FS_OK:IFS_FS_CORRUPT;
}
static int guarded_format_ext2(const IfsFsHostRuntimeV2 *h,uint32_t variant,
                        const char *label,uint32_t flags)
{
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    return v2_leave_operation(format_ext2(h,variant,label,flags));
}

#endif /* hosted format */

/* The canonical mount parser retains the 16-byte superblock label.
 * Copy its bounded contents only when the entire name and terminator fit.
 * No on-disk label mutation is advertised. */
static int volume_label(void *mounted,char *out,uint32_t capacity,uint32_t *bytes)
{
    if (!bytes) return IFS_FS_INVALID;
    *bytes=0u;
    if (!out || !capacity) return IFS_FS_INVALID;
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(mounted);
    if (!valid(v)) return v2_leave_operation(IFS_FS_INVALID);
    uint32_t length=0u;
    while (length<16u && v->media.fs.label[length]) ++length;
    if (length>=capacity) return v2_leave_operation(IFS_FS_NO_SPACE);
    memcpy(out,v->media.fs.label,length);
    out[length]=0;
    *bytes=length;
    return v2_leave_operation(IFS_FS_OK);
}
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
static int volume_set_label(void *mounted,const char *label)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(mounted);int rc=alloc_profile(v);
    if(rc!=IFS_FS_OK || !label){
        if(rc==IFS_FS_OK)rc=IFS_FS_INVALID;
        return v2_leave_operation(rc);
    }
    if(v->reloc_plan)return v2_leave_operation(IFS_FS_BUSY);
    size_t length=0u;while(length<=16u && label[length])++length;
    if(length>16u)return v2_leave_operation(IFS_FS_INVALID);
    uint8_t raw[1024u];AllocTxn state={.v=v};
    rc=native_reloc_state(&state,2u);if(rc!=IFS_FS_OK)goto fault;
    for(uint32_t pass=v->media.fs.group_count;pass>0u;--pass){
        uint32_t group=pass-1u;
        uint64_t at=group?(uint64_t)group*32768u*ALLOC_BS:1024u;
        rc=ifs_fs_host_read_bytes_v2(&v->host,at,raw,sizeof(raw));
        if(rc!=IFS_FS_OK)goto fault;
        memset(raw+120u,0,16u);memcpy(raw+120u,label,length);
        rc=ifs_fs_host_write_bytes_v2(&v->host,at,raw,sizeof(raw));
        if(rc!=IFS_FS_OK)goto fault;
    }
    if(v->host.flush(v->host.context)!=0){rc=IFS_FS_IO_ERROR;goto fault;}
    rc=native_reloc_state(&state,1u);if(rc!=IFS_FS_OK)goto fault;
    memset(v->media.fs.label,0,sizeof(v->media.fs.label));
    memcpy(v->media.fs.label,label,length);
    return v2_leave_operation(IFS_FS_OK);
fault:
    v->mutation_fault=1;return v2_leave_operation(rc);
}
#endif

static const IfsFsVolumeOpsV2 volume_group = {
    .header = { IFS_FS_GROUP_ABI_V2, sizeof(IfsFsVolumeOpsV2),
        IFS_FS_GROUP_VOLUME, 0u, IFS_FS_VOLUME_QUERY | IFS_FS_VOLUME_SYNC | IFS_FS_VOLUME_LABEL_GET
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
        | IFS_FS_VOLUME_FORMAT | IFS_FS_VOLUME_LABEL_SET |
          IFS_FS_VOLUME_CHECK | IFS_FS_VOLUME_REPAIR
        | IFS_FS_VOLUME_RESIZE | IFS_FS_VOLUME_SCRUB | IFS_FS_VOLUME_TRIM
#endif
    },
    .query = guarded_volume_query,
    .label = volume_label,
    .sync = guarded_volume_sync
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
    , .format = guarded_format_ext2, .set_label = volume_set_label,
      .resize = volume_resize, .check = volume_check,
      .repair = volume_repair, .scrub = volume_scrub
      , .trim = volume_trim
#endif
};
/* Hosted CORE supports native creation, append, truncate, removal and
 * rename/move with type-compatible destination replacement;
 * the firmware descriptor retains its read-only contract. */
static const IfsFsCoreOpsV2 core_group = {
    .header = {IFS_FS_GROUP_ABI_V2, sizeof(IfsFsCoreOpsV2),
        IFS_FS_GROUP_CORE, 0u,
        IFS_FS_CORE_PROBE | IFS_FS_CORE_MOUNT |
        IFS_FS_CORE_STAT | IFS_FS_CORE_LIST |
#if defined(IFS_EXT2_FIRMWARE_BUILD)
        IFS_FS_CORE_READ},
#else
        IFS_FS_CORE_READ | IFS_FS_CORE_WRITE | IFS_FS_CORE_CREATE |
        IFS_FS_CORE_REMOVE | IFS_FS_CORE_RENAME | IFS_FS_CORE_TRUNCATE},
#endif
    .probe = guarded_probe,
    .mount = guarded_mount,
    .unmount = guarded_unmount,
    .stat = guarded_stat_path,
    .directory_entry = guarded_directory_entry,
    .read = guarded_read_file,
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
    .write = guarded_write_file,
    .create = guarded_alloc_create,
    .remove = guarded_alloc_remove,
    .rename = guarded_alloc_rename,
    .truncate = guarded_alloc_truncate
#endif
};
/* Expose classic access, modification and status-change times. EXT2 has no
 * creation timestamp, so that presence bit remains absent. */
static int metadata_get(void *volume,const char *path,IfsFsMetadataV2 *out)
{
    if (!out || out->structure_bytes<sizeof(*out)) return IFS_FS_INVALID;
    if (!v2_enter_operation()) return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);
    if (!valid(v)) return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v);
    if (!work) return v2_leave_operation(IFS_FS_NO_MEMORY);
    IfsExt2Inode inode;
    const char *name=NULL;
    uint32_t length=0;
    int rc=resolve(v,path,&inode,&name,&length,work);
    if (rc==IFS_FS_OK) {
        *out=(IfsFsMetadataV2){.structure_bytes=sizeof(*out),
            .mask=IFS_FS_METADATA_MODIFIED|IFS_FS_METADATA_ACCESSED|
                  IFS_FS_METADATA_CHANGED|IFS_FS_METADATA_MODE|
                  IFS_FS_METADATA_OWNER|IFS_FS_METADATA_GROUP|
                  IFS_FS_METADATA_ATTRIBUTES,
            .modified_ns=(int64_t)inode.modification_time*INT64_C(1000000000),
            .accessed_ns=(int64_t)inode.access_time*INT64_C(1000000000),
            .changed_ns=(int64_t)inode.change_time*INT64_C(1000000000),
            .mode=inode.mode,.owner=inode.uid,.group=inode.gid,
            .attributes=inode.flags};
    }
    unscratch(v,work);
    return v2_leave_operation(rc);
}
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
enum { EXT2_XATTR_CREATE=1u,EXT2_XATTR_REPLACE=2u,EXT2_XATTR_ITEMS=254u };
typedef struct {
    uint8_t name_index,name_length;
    const uint8_t *name,*value;
    uint32_t value_length;
} Ext2XattrItem;

static int xattr_key(const char *key,uint8_t *index,const uint8_t **name,
                     uint8_t *length)
{
    if(!key || !index || !name || !length)return IFS_FS_INVALID;
    const char *suffix=NULL;
    if(!strncmp(key,"user.",5u)){*index=1u;suffix=key+5u;}
    else if(!strcmp(key,"system.posix_acl_access")){*index=2u;suffix="";}
    else if(!strcmp(key,"system.posix_acl_default")){*index=3u;suffix="";}
    else if(!strncmp(key,"trusted.",8u)){*index=4u;suffix=key+8u;}
    else if(!strncmp(key,"security.",9u)){*index=6u;suffix=key+9u;}
    else return IFS_FS_UNSUPPORTED;
    size_t bytes=strnlen(suffix,256u);
    if(bytes>255u || (!bytes && (*index==1u || *index==4u || *index==6u)))
        return IFS_FS_INVALID;
    *name=(const uint8_t *)suffix;*length=(uint8_t)bytes;return IFS_FS_OK;
}
static int xattr_read_inode_raw(CommonVolume *v,uint32_t inode,uint8_t raw[256u])
{
    if(!inode || inode>v->media.fs.total_inodes)return IFS_FS_CORRUPT;
    uint8_t gdt[ALLOC_BS],table[ALLOC_BS];
    int rc=jread(&v->host,1u,gdt);if(rc!=IFS_FS_OK)return rc;
    uint32_t group=(inode-1u)/1024u,slot=(inode-1u)%1024u;
    const uint8_t *d=gdt+group*32u;
    uint32_t table_block=alloc_u32(d+8u);
    if(table_block!=group*32768u+4u)return IFS_FS_CORRUPT;
    rc=jread(&v->host,table_block+slot/16u,table);if(rc!=IFS_FS_OK)return rc;
    memcpy(raw,table+(slot%16u)*256u,256u);return IFS_FS_OK;
}
static int xattr_collect(const uint8_t block[ALLOC_BS],Ext2XattrItem *items,
                         uint32_t *count)
{
    if(!xattr_block_valid(block))return IFS_FS_CORRUPT;
    uint32_t offset=IFS_EXT2_XATTR_HEADER_SIZE,used=0u;
    while(alloc_u32(block+offset)){
        if(used>=EXT2_XATTR_ITEMS)return IFS_FS_CORRUPT;
        uint32_t names=block[offset],entry=(16u+names+3u)&~3u;
        uint32_t value_offset=alloc_u16(block+offset+2u);
        uint32_t value_bytes=alloc_u32(block+offset+8u);
        items[used++]=(Ext2XattrItem){.name_index=block[offset+1u],
            .name_length=(uint8_t)names,.name=block+offset+16u,
            .value=value_bytes?block+value_offset:NULL,
            .value_length=value_bytes};
        offset+=entry;
    }
    *count=used;return IFS_FS_OK;
}
static int xattr_find(const Ext2XattrItem *items,uint32_t count,uint8_t index,
                      const uint8_t *name,uint8_t length)
{
    for(uint32_t i=0u;i<count;++i)
        if(items[i].name_index==index && items[i].name_length==length &&
           (!length || !memcmp(items[i].name,name,length)))return (int)i;
    return -1;
}
static void xattr_sort(Ext2XattrItem *items,uint32_t count)
{
    for(uint32_t i=1u;i<count;++i){
        Ext2XattrItem item=items[i];uint32_t at=i;
        while(at && ifs_ext2_xattr_name_compare(item.name_index,item.name,
                    item.name_length,items[at-1u].name_index,
                    items[at-1u].name,items[at-1u].name_length)<0){
            items[at]=items[at-1u];--at;
        }
        items[at]=item;
    }
}
static int xattr_serialize(Ext2XattrItem *items,uint32_t count,
                           uint8_t block[ALLOC_BS])
{
    memset(block,0,ALLOC_BS);alloc_p32(block,IFS_EXT2_XATTR_MAGIC);
    alloc_p32(block+4u,1u);alloc_p32(block+8u,1u);xattr_sort(items,count);
    uint32_t entry=IFS_EXT2_XATTR_HEADER_SIZE,value=ALLOC_BS;
    for(uint32_t i=0u;i<count;++i){
        uint32_t next=0u,next_value=0u;
        IfsExt2Status st=ifs_ext2_xattr_packed_layout(ALLOC_BS,entry,
            items[i].name_length,items[i].value_length,value,&next,&next_value);
        if(st!=IFS_EXT2_OK)return st==IFS_EXT2_ERROR_NO_SPACE?
            IFS_FS_NO_SPACE:IFS_FS_CORRUPT;
        uint8_t *e=block+entry;e[0]=items[i].name_length;e[1]=items[i].name_index;
        alloc_p16(e+2u,items[i].value_length?next_value:0u);
        alloc_p32(e+8u,items[i].value_length);
        if(items[i].name_length)memcpy(e+16u,items[i].name,items[i].name_length);
        if(items[i].value_length)memcpy(block+next_value,items[i].value,
                                        items[i].value_length);
        alloc_p32(e+12u,ifs_ext2_xattr_entry_hash(items[i].name,
                    items[i].name_length,items[i].value,items[i].value_length));
        entry=next;value=next_value;
    }
    uint32_t hash=0u;
    if(ifs_ext2_xattr_block_hash(block,ALLOC_BS,&hash)!=IFS_EXT2_OK)
        return IFS_FS_CORRUPT;
    alloc_p32(block+12u,hash);return IFS_FS_OK;
}
static int metadata_get_xattr_locked(CommonVolume *v,const char *path,
                                     const char *key,void *data,
                                     uint32_t capacity,uint32_t *bytes)
{
    if(!bytes || !path || !key || (!data && capacity))return IFS_FS_INVALID;
    *bytes=0u;int rc=alloc_geometry(v);if(rc!=IFS_FS_OK)return rc;
    uint8_t index,length;const uint8_t *name;
    rc=xattr_key(key,&index,&name,&length);if(rc!=IFS_FS_OK)return rc;
    void *work=scratch(v);if(!work)return IFS_FS_NO_MEMORY;
    IfsExt2Inode inode;rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc!=IFS_FS_OK)goto done;
    uint8_t raw[256u],block[ALLOC_BS];
    rc=xattr_read_inode_raw(v,inode.number,raw);if(rc!=IFS_FS_OK)goto done;
    uint32_t number=alloc_u32(raw+104u);if(!number){rc=IFS_FS_NOT_FOUND;goto done;}
    if(!(v->media.fs.feature_compat&IFS_EXT2_FEATURE_COMPAT_EXT_ATTR)){
        rc=IFS_FS_CORRUPT;goto done;
    }
    rc=jread(&v->host,number,block);if(rc!=IFS_FS_OK)goto done;
    Ext2XattrItem items[EXT2_XATTR_ITEMS];uint32_t count=0u;
    rc=xattr_collect(block,items,&count);if(rc!=IFS_FS_OK)goto done;
    int found=xattr_find(items,count,index,name,length);
    if(found<0){rc=IFS_FS_NOT_FOUND;goto done;}
    *bytes=items[found].value_length;
    if(capacity<*bytes){rc=IFS_FS_NO_SPACE;goto done;}
    if(*bytes)memcpy(data,items[found].value,*bytes);
done:
    unscratch(v,work);return rc;
}
static int metadata_get_device_locked(CommonVolume *v,const char *path,void *data,
                                      uint32_t capacity,uint32_t *bytes)
{
    if(!bytes || !path || (!data && capacity))return IFS_FS_INVALID;
    *bytes=0u;int rc=alloc_geometry(v);if(rc!=IFS_FS_OK)return rc;
    void *work=scratch(v);if(!work)return IFS_FS_NO_MEMORY;
    IfsExt2Inode inode;rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc!=IFS_FS_OK)goto done;
    IfsExt2NodeType type=ifs_ext2_inode_type(&inode);
    if(type!=IFS_EXT2_NODE_CHARACTER && type!=IFS_EXT2_NODE_BLOCK){
        rc=IFS_FS_NOT_FOUND;goto done;
    }
    uint8_t raw[256u];rc=xattr_read_inode_raw(v,inode.number,raw);
    if(rc!=IFS_FS_OK)goto done;
    uint32_t xattr=alloc_u32(raw+104u);
    if(inode.size || inode.sectors_512!=(xattr?8u:0u) || alloc_u32(raw+108u) ||
       alloc_u32(raw+112u)){rc=IFS_FS_CORRUPT;goto done;}
    for(unsigned i=2u;i<15u;++i)if(alloc_u32(raw+40u+4u*i)){
        rc=IFS_FS_CORRUPT;goto done;
    }
    uint32_t encoded=alloc_u32(raw+40u);IfsFsDeviceNumberV2 device={0};
    if(encoded){device.major_number=(encoded>>8u)&0xffu;device.minor_number=encoded&0xffu;}
    else{
        encoded=alloc_u32(raw+44u);
        device.major_number=(encoded>>8u)&0xfffu;
        device.minor_number=(encoded&0xffu)|((encoded>>12u)&0xfffff00u);
    }
    *bytes=sizeof(device);
    if(capacity<sizeof(device)){rc=IFS_FS_NO_SPACE;goto done;}
    memcpy(data,&device,sizeof(device));
done:
    unscratch(v,work);return rc;
}
static int metadata_get_xattr(void *volume,const char *path,const char *key,
                              void *data,uint32_t capacity,uint32_t *bytes)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);
    int rc=IFS_FS_INVALID;
    if(valid(v))rc=key && !strcmp(key,IFS_FS_DEVICE_PROPERTY)?
        metadata_get_device_locked(v,path,data,capacity,bytes):
        metadata_get_xattr_locked(v,path,key,data,capacity,bytes);
    return v2_leave_operation(rc);
}
static int xattr_release_block(AllocTxn *t,AllocPatch *ip,uint8_t *raw,
                               uint32_t number)
{
    AllocPatch *old=NULL;int rc=alloc_checked(t,number,&old);
    if(rc!=IFS_FS_OK)return rc;
    if(!xattr_block_valid(old->before))return IFS_FS_CORRUPT;
    uint32_t references=alloc_u32(old->before+4u);
    if(references>1u){alloc_p32(old->after+4u,references-1u);old->dirty=1;}
    else {rc=alloc_free_block(t,number);if(rc!=IFS_FS_OK)return rc;}
    uint32_t sectors=alloc_u32(raw+28u);
    if(sectors<8u)return IFS_FS_CORRUPT;
    alloc_p32(raw+104u,0u);alloc_p32(raw+28u,sectors-8u);ip->dirty=1;
    return IFS_FS_OK;
}
static int acl_valid(const void *data,uint32_t bytes)
{
    if(!data || bytes<IFS_EXT2_ACL_HEADER_SIZE || alloc_u32(data)!=1u)
        return 0;
    int count=ifs_ext2_acl_count(bytes);if(count<3)return 0;
    const uint8_t *cursor=(const uint8_t *)data+4u,*end=(const uint8_t *)data+bytes;
    uint32_t state=0u,last_user=0u,last_group=0u;
    int named=0,group_named=0,mask=0;
    for(int i=0;i<count;++i){
        if((size_t)(end-cursor)<4u)return 0;
        uint32_t tag=alloc_u16(cursor),perm=alloc_u16(cursor+2u),step=4u;
        if(perm>7u)return 0;
        switch(tag){
        case 1u: if(state || i) return 0;state=1u;break;
        case 2u:{
            if(state!=1u || (size_t)(end-cursor)<8u)return 0;
            uint32_t id=alloc_u32(cursor+4u);
            if(named && id<=last_user)return 0;
            last_user=id;named=1;step=8u;break;
        }
        case 4u: if(state!=1u)return 0;state=2u;break;
        case 8u:{
            if(state!=2u || (size_t)(end-cursor)<8u)return 0;
            uint32_t id=alloc_u32(cursor+4u);
            if(group_named && id<=last_group)return 0;
            last_group=id;group_named=1;named=1;step=8u;break;
        }
        case 16u: if(state!=2u || mask)return 0;mask=1;state=3u;break;
        case 32u:
            if((state!=2u && state!=3u) || i+1!=count || (named && !mask))return 0;
            state=4u;break;
        default:return 0;
        }
        cursor+=step;
    }
    return cursor==end && state==4u;
}
static uint16_t acl_mode(const void *data,uint16_t mode)
{
    const uint8_t *cursor=(const uint8_t *)data+4u;
    uint32_t owner=0u,group=0u,other=0u,mask=UINT32_MAX;
    /* acl_valid already established the complete sequence; OTHER is last. */
    for(;;){
        uint32_t tag=alloc_u16(cursor),perm=alloc_u16(cursor+2u);
        if(tag==1u)owner=perm;
        else if(tag==4u)group=perm;
        else if(tag==16u)mask=perm;
        else if(tag==32u){other=perm;break;}
        cursor+=(tag==2u || tag==8u)?8u:4u;
    }
    if(mask!=UINT32_MAX)group=mask;
    return (uint16_t)((mode&~0777u)|(owner<<6u)|(group<<3u)|other);
}
static void acl_create_mask(uint8_t *acl,uint16_t requested)
{
    uint8_t *cursor=acl+4u;
    for(;;){
        uint32_t tag=alloc_u16(cursor),perm=alloc_u16(cursor+2u);
        if(tag==1u)perm&=(requested>>6u)&7u;
        else if(tag==4u || tag==16u)perm&=(requested>>3u)&7u;
        else if(tag==32u)perm&=requested&7u;
        alloc_p16(cursor+2u,perm);
        if(tag==32u)break;
        cursor+=(tag==2u || tag==8u)?8u:4u;
    }
}
static int xattr_inherit(AllocTxn *t,const uint8_t *parent_raw,
                         AllocPatch *child_inode,uint8_t *child_raw,
                         int directory)
{
    uint32_t parent_block=alloc_u32(parent_raw+104u);
    if(!parent_block)return IFS_FS_OK;
    if(!(t->v->media.fs.feature_compat&IFS_EXT2_FEATURE_COMPAT_EXT_ATTR))
        return IFS_FS_CORRUPT;
    AllocPatch *attributes=NULL;int rc=alloc_checked(t,parent_block,&attributes);
    if(rc!=IFS_FS_OK)return rc;
    Ext2XattrItem parent[EXT2_XATTR_ITEMS];uint32_t count=0u;
    rc=xattr_collect(attributes->before,parent,&count);if(rc!=IFS_FS_OK)return rc;
    int found=xattr_find(parent,count,3u,NULL,0u);if(found<0)return IFS_FS_OK;
    if(parent[found].value_length>ALLOC_BS ||
       !acl_valid(parent[found].value,parent[found].value_length))
        return IFS_FS_CORRUPT;
    uint8_t access[ALLOC_BS];
    memcpy(access,parent[found].value,parent[found].value_length);
    acl_create_mask(access,alloc_u16(child_raw));
    Ext2XattrItem inherited[2u]={{.name_index=2u,.value=access,
        .value_length=parent[found].value_length}};
    uint32_t inherited_count=1u;
    if(directory)inherited[inherited_count++]=(Ext2XattrItem){.name_index=3u,
        .value=parent[found].value,.value_length=parent[found].value_length};
    uint32_t number=0u;AllocPatch *block=NULL;
    rc=alloc_new(t,0,&number);if(rc!=IFS_FS_OK)return rc;
    rc=alloc_patch(t,number,&block);if(rc!=IFS_FS_OK)return rc;
    rc=xattr_serialize(inherited,inherited_count,block->after);
    if(rc!=IFS_FS_OK)return rc;
    block->dirty=1;alloc_p32(child_raw+104u,number);
    uint32_t sectors=alloc_u32(child_raw+28u);
    if(sectors>UINT32_MAX-8u)return IFS_FS_NO_SPACE;
    alloc_p32(child_raw+28u,sectors+8u);
    alloc_p16(child_raw,acl_mode(access,alloc_u16(child_raw)));
    child_inode->dirty=1;return IFS_FS_OK;
}
static void acl_chmod(uint8_t *acl,uint16_t mode)
{
    uint8_t *cursor=acl+4u;uint8_t *group=NULL,*mask=NULL;
    for(;;){
        uint32_t tag=alloc_u16(cursor);
        if(tag==1u)alloc_p16(cursor+2u,(mode>>6u)&7u);
        else if(tag==4u)group=cursor;
        else if(tag==16u)mask=cursor;
        else if(tag==32u){alloc_p16(cursor+2u,mode&7u);break;}
        cursor+=(tag==2u || tag==8u)?8u:4u;
    }
    alloc_p16((mask?mask:group)+2u,(mode>>3u)&7u);
}
static int xattr_chmod(AllocTxn *t,AllocPatch *inode,uint8_t *raw,uint16_t mode)
{
    uint32_t old_number=alloc_u32(raw+104u);if(!old_number)return IFS_FS_OK;
    AllocPatch *old=NULL;int rc=alloc_checked(t,old_number,&old);
    if(rc!=IFS_FS_OK)return rc;
    Ext2XattrItem items[EXT2_XATTR_ITEMS];uint32_t count=0u;
    rc=xattr_collect(old->before,items,&count);if(rc!=IFS_FS_OK)return rc;
    int found=xattr_find(items,count,2u,NULL,0u);if(found<0)return IFS_FS_OK;
    if(items[found].value_length>ALLOC_BS ||
       !acl_valid(items[found].value,items[found].value_length))
        return IFS_FS_CORRUPT;
    uint8_t access[ALLOC_BS];
    memcpy(access,items[found].value,items[found].value_length);
    acl_chmod(access,mode);items[found].value=access;
    uint32_t new_number=0u;AllocPatch *fresh=NULL;
    rc=alloc_new(t,0,&new_number);if(rc!=IFS_FS_OK)return rc;
    rc=alloc_patch(t,new_number,&fresh);if(rc!=IFS_FS_OK)return rc;
    rc=xattr_serialize(items,count,fresh->after);if(rc!=IFS_FS_OK)return rc;
    fresh->dirty=1;rc=xattr_release_block(t,inode,raw,old_number);
    if(rc!=IFS_FS_OK)return rc;
    alloc_p32(raw+104u,new_number);uint32_t sectors=alloc_u32(raw+28u);
    if(sectors>UINT32_MAX-8u)return IFS_FS_NO_SPACE;
    alloc_p32(raw+28u,sectors+8u);inode->dirty=1;return IFS_FS_OK;
}
static int metadata_change_xattr(void *volume,const char *path,const char *key,
                                 const void *data,uint32_t bytes,uint32_t flags,
                                 int remove)
{
    if((!data && bytes) || (flags&~(EXT2_XATTR_CREATE|EXT2_XATTR_REPLACE)) ||
       flags==(EXT2_XATTR_CREATE|EXT2_XATTR_REPLACE))return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);int rc=alloc_profile(v);
    if(rc!=IFS_FS_OK || !path || !key){
        if(rc==IFS_FS_OK)rc=IFS_FS_INVALID;
        return v2_leave_operation(rc);
    }
    if(v->reloc_plan)return v2_leave_operation(IFS_FS_BUSY);
    uint8_t index,length;const uint8_t *name;
    rc=xattr_key(key,&index,&name,&length);if(rc!=IFS_FS_OK)return v2_leave_operation(rc);
    if(!remove && (index==2u || index==3u) && !acl_valid(data,bytes))
        return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    IfsExt2Inode inode;rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc!=IFS_FS_OK)goto done;
    if(index==3u && ifs_ext2_inode_type(&inode)!=IFS_EXT2_NODE_DIRECTORY){
        rc=IFS_FS_ACCESS;goto done;
    }
    AllocTxn t={.v=v,.hint=v->allocation_hint};AllocPatch *ip=NULL,*old=NULL,*fresh=NULL;
    uint8_t *raw=NULL;Ext2XattrItem items[EXT2_XATTR_ITEMS];uint32_t count=0u;
    rc=alloc_inode(&t,inode.number,&ip,&raw);if(rc!=IFS_FS_OK)goto release;
    uint32_t old_number=alloc_u32(raw+104u);
    if(old_number){
        if(!(v->media.fs.feature_compat&IFS_EXT2_FEATURE_COMPAT_EXT_ATTR)){
            rc=IFS_FS_CORRUPT;goto release;
        }
        rc=alloc_checked(&t,old_number,&old);if(rc!=IFS_FS_OK)goto release;
        rc=xattr_collect(old->before,items,&count);if(rc!=IFS_FS_OK)goto release;
    }
    int found=xattr_find(items,count,index,name,length);
    if(remove && found<0){rc=IFS_FS_OK;goto release;}
    if((flags&EXT2_XATTR_CREATE) && found>=0){rc=IFS_FS_EXISTS;goto release;}
    if((flags&EXT2_XATTR_REPLACE) && found<0){rc=IFS_FS_NOT_FOUND;goto release;}
    if(remove){
        for(uint32_t i=(uint32_t)found+1u;i<count;++i)items[i-1u]=items[i];
        --count;
    }else if(found<0){
        if(count>=EXT2_XATTR_ITEMS){rc=IFS_FS_NO_SPACE;goto release;}
        found=(int)count++;
    }
    if(!remove)items[found]=(Ext2XattrItem){.name_index=index,.name_length=length,
        .name=name,.value=data,.value_length=bytes};
    uint32_t new_number=0u;
    if(count){
        rc=alloc_new(&t,0,&new_number);if(rc!=IFS_FS_OK)goto release;
        rc=alloc_patch(&t,new_number,&fresh);if(rc!=IFS_FS_OK)goto release;
        rc=xattr_serialize(items,count,fresh->after);if(rc!=IFS_FS_OK)goto release;
        fresh->dirty=1;
    }
    if(old_number){
        rc=xattr_release_block(&t,ip,raw,old_number);if(rc!=IFS_FS_OK)goto release;
    }
    if(count){
        alloc_p32(raw+104u,new_number);
        uint32_t sectors=alloc_u32(raw+28u);
        if(sectors>UINT32_MAX-8u){rc=IFS_FS_NO_SPACE;goto release;}
        alloc_p32(raw+28u,sectors+8u);
    }
    if(!remove && index==2u)alloc_p16(raw,acl_mode(data,alloc_u16(raw)));
    if(v->host.realtime_ns){
        uint64_t now=v->host.realtime_ns(v->host.context)/UINT64_C(1000000000);
        if(now<=UINT32_MAX)alloc_p32(raw+12u,(uint32_t)now);
    }
    ip->dirty=1;
    if(count){
        AllocPatch *sb=NULL;rc=alloc_patch(&t,0u,&sb);if(rc!=IFS_FS_OK)goto release;
        alloc_p32(sb->after+1024u+92u,alloc_u32(sb->after+1024u+92u)|
                  IFS_EXT2_FEATURE_COMPAT_EXT_ATTR);sb->dirty=1;
    }
    rc=alloc_commit(&t);
    if(rc==IFS_FS_OK){
        v->media.fs.feature_compat|=IFS_EXT2_FEATURE_COMPAT_EXT_ATTR;
        v->media.fs.super.feature_compat|=IFS_EXT2_FEATURE_COMPAT_EXT_ATTR;
    }
release:
    alloc_release(&t);
done:
    unscratch(v,work);return v2_leave_operation(rc);
}
static int metadata_set_device(void *volume,const char *path,const void *data,
                               uint32_t bytes,uint32_t flags)
{
    if(!data || bytes!=sizeof(IfsFsDeviceNumberV2) ||
       (flags&~(EXT2_XATTR_CREATE|EXT2_XATTR_REPLACE)) ||
       flags==(EXT2_XATTR_CREATE|EXT2_XATTR_REPLACE))return IFS_FS_INVALID;
    if(flags&EXT2_XATTR_CREATE)return IFS_FS_EXISTS;
    IfsFsDeviceNumberV2 device;memcpy(&device,data,sizeof(device));
    if(device.major_number>0xfffu || device.minor_number>0xfffffu)
        return IFS_FS_INVALID;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);int rc=alloc_profile(v);
    if(rc!=IFS_FS_OK || !path){
        if(rc==IFS_FS_OK)rc=IFS_FS_INVALID;
        return v2_leave_operation(rc);
    }
    if(v->reloc_plan)return v2_leave_operation(IFS_FS_BUSY);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    IfsExt2Inode inode;rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc!=IFS_FS_OK)goto done;
    IfsExt2NodeType type=ifs_ext2_inode_type(&inode);
    if(type!=IFS_EXT2_NODE_CHARACTER && type!=IFS_EXT2_NODE_BLOCK){
        rc=IFS_FS_UNSUPPORTED;goto done;
    }
    AllocTxn t={.v=v,.hint=v->allocation_hint};AllocPatch *ip=NULL;uint8_t *raw=NULL;
    rc=alloc_inode(&t,inode.number,&ip,&raw);if(rc!=IFS_FS_OK)goto release;
    uint32_t xattr=alloc_u32(raw+104u);
    if(inode.size || inode.sectors_512!=(xattr?8u:0u) || alloc_u32(raw+108u) ||
       alloc_u32(raw+112u)){rc=IFS_FS_CORRUPT;goto release;}
    for(unsigned i=2u;i<15u;++i)if(alloc_u32(raw+40u+4u*i)){
        rc=IFS_FS_CORRUPT;goto release;
    }
    uint32_t encoded=(device.minor_number&0xffu)|(device.major_number<<8u)|
                     ((device.minor_number&~0xffu)<<12u);
    memset(raw+40u,0,60u);alloc_p32(raw+44u,encoded);
    if(v->host.realtime_ns){
        uint64_t now=v->host.realtime_ns(v->host.context)/UINT64_C(1000000000);
        if(now<=UINT32_MAX)alloc_p32(raw+12u,(uint32_t)now);
    }
    ip->dirty=1;rc=alloc_commit(&t);
release:
    alloc_release(&t);
done:
    unscratch(v,work);return v2_leave_operation(rc);
}
static int metadata_set_xattr(void *volume,const char *path,const char *key,
                              const void *data,uint32_t bytes,uint32_t flags)
{
    if(key && !strcmp(key,IFS_FS_DEVICE_PROPERTY))
        return metadata_set_device(volume,path,data,bytes,flags);
    return metadata_change_xattr(volume,path,key,data,bytes,flags,0);
}
static int metadata_time(int64_t ns,uint32_t *seconds)
{
    if(ns<0 || (uint64_t)ns/UINT64_C(1000000000)>UINT32_MAX)
        return IFS_FS_INVALID;
    *seconds=(uint32_t)((uint64_t)ns/UINT64_C(1000000000));return IFS_FS_OK;
}
static int metadata_set(void *volume,const char *path,const IfsFsMetadataV2 *in)
{
    if(!in || in->structure_bytes<sizeof(*in))return IFS_FS_INVALID;
    const uint32_t supported=IFS_FS_METADATA_MODIFIED|IFS_FS_METADATA_ACCESSED|
        IFS_FS_METADATA_CHANGED|IFS_FS_METADATA_MODE|IFS_FS_METADATA_OWNER|
        IFS_FS_METADATA_GROUP|IFS_FS_METADATA_ATTRIBUTES;
    if(!in->mask || (in->mask&~supported))return IFS_FS_UNSUPPORTED;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);int rc=alloc_profile(v);
    if(rc!=IFS_FS_OK || !path){
        if(rc==IFS_FS_OK)rc=IFS_FS_INVALID;
        return v2_leave_operation(rc);
    }
    if(v->reloc_plan)return v2_leave_operation(IFS_FS_BUSY);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    IfsExt2Inode inode;rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc!=IFS_FS_OK)goto done;
    AllocTxn t={.v=v,.hint=v->allocation_hint};AllocPatch *ip;uint8_t *raw;
    rc=alloc_inode(&t,inode.number,&ip,&raw);if(rc!=IFS_FS_OK)goto release;
    uint32_t seconds=0u;
    if(in->mask&IFS_FS_METADATA_MODIFIED){
        rc=metadata_time(in->modified_ns,&seconds);if(rc!=IFS_FS_OK)goto release;
        alloc_p32(raw+16u,seconds);
    }
    if(in->mask&IFS_FS_METADATA_ACCESSED){
        rc=metadata_time(in->accessed_ns,&seconds);if(rc!=IFS_FS_OK)goto release;
        alloc_p32(raw+8u,seconds);
    }
    if(in->mask&IFS_FS_METADATA_CHANGED){
        rc=metadata_time(in->changed_ns,&seconds);if(rc!=IFS_FS_OK)goto release;
        alloc_p32(raw+12u,seconds);
    }
    if(in->mask&IFS_FS_METADATA_MODE){
        rc=xattr_chmod(&t,ip,raw,(uint16_t)in->mode);if(rc!=IFS_FS_OK)goto release;
        alloc_p16(raw,(alloc_u16(raw)&0170000u)|(in->mode&07777u));
    }
    if(in->mask&IFS_FS_METADATA_OWNER){
        alloc_p16(raw+2u,in->owner);alloc_p16(raw+120u,in->owner>>16);
    }
    if(in->mask&IFS_FS_METADATA_GROUP){
        alloc_p16(raw+24u,in->group);alloc_p16(raw+122u,in->group>>16);
    }
    if(in->mask&IFS_FS_METADATA_ATTRIBUTES)alloc_p32(raw+32u,in->attributes);
    ip->dirty=1;rc=alloc_commit(&t);
release:
    alloc_release(&t);
done:
    unscratch(v,work);return v2_leave_operation(rc);
}
static int metadata_symlink(void *volume,const char *path,const char *target)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);int rc=alloc_profile(v);
    if(rc!=IFS_FS_OK || !path || !target){
        if(rc==IFS_FS_OK)rc=IFS_FS_INVALID;
        return v2_leave_operation(rc);
    }
    if(v->reloc_plan)return v2_leave_operation(IFS_FS_BUSY);
    size_t target_bytes=strnlen(target,ALLOC_BS);
    if(!target_bytes || target_bytes>=ALLOC_BS)
        return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    IfsExt2Inode parent,found;const char *name=NULL;uint32_t length=0u;
    rc=alloc_parent(v,path,&parent,&name,&length,work);if(rc!=IFS_FS_OK)goto done;
    if(parent.flags || !parent.size || parent.size%ALLOC_BS ||
       parent.size>UINT32_MAX){rc=IFS_FS_UNSUPPORTED;goto done;}
    IfsExt2Status st=engine()->lookup(&v->media,parent.number,name,length,
                                      &found,work,ALLOC_BS);
    if(st==IFS_EXT2_OK){rc=IFS_FS_EXISTS;goto done;}
    if(st!=IFS_EXT2_ERROR_NOT_FOUND){rc=status(st);goto done;}
    AllocTxn t={.v=v,.hint=v->allocation_hint};
    AllocPatch *pp,*ip;uint8_t *praw,*raw;uint32_t inode=0u;
    rc=alloc_inode(&t,parent.number,&pp,&praw);if(rc!=IFS_FS_OK)goto release;
    rc=alloc_new(&t,1,&inode);if(rc!=IFS_FS_OK)goto release;
    rc=alloc_inode(&t,inode,&ip,&raw);if(rc!=IFS_FS_OK)goto release;
    memset(raw,0,256u);alloc_p16(raw,0120777u);alloc_p16(raw+26u,1u);
    alloc_p32(raw+4u,(uint32_t)target_bytes);
    uint32_t now=0u;
    if(v->host.realtime_ns){
        uint64_t seconds=v->host.realtime_ns(v->host.context)/UINT64_C(1000000000);
        if(seconds<=UINT32_MAX)now=(uint32_t)seconds;
    }
    alloc_p32(raw+8u,now);alloc_p32(raw+12u,now);alloc_p32(raw+16u,now);
    if(target_bytes<=60u)memcpy(raw+40u,target,target_bytes);
    else{
        AllocPatch *data=NULL;rc=alloc_data(&t,ip,raw,0u,&data);
        if(rc!=IFS_FS_OK)goto release;
        memcpy(data->after,target,target_bytes);data->dirty=1;
    }
    ip->dirty=1;
    rc=rename_insert_entry(&t,pp,praw,(uint32_t)parent.size,inode,7u,
                           name,length);
    if(rc==IFS_FS_OK){alloc_touch(v,praw,1);pp->dirty=1;rc=alloc_commit(&t);}
release:
    alloc_release(&t);
done:
    unscratch(v,work);return v2_leave_operation(rc);
}
static int metadata_readlink(void *volume,const char *path,char *target,
                             uint32_t capacity,uint32_t *bytes)
{
    if(bytes)*bytes=0u;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);
    if(!valid(v) || !path || !target || !bytes)
        return v2_leave_operation(IFS_FS_INVALID);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    IfsExt2Inode inode;int rc=resolve(v,path,&inode,NULL,NULL,work);
    if(rc!=IFS_FS_OK)goto done;
    if(ifs_ext2_inode_type(&inode)!=IFS_EXT2_NODE_SYMLINK ||
       inode.size>UINT32_MAX){rc=IFS_FS_INVALID;goto done;}
    if(capacity<inode.size){rc=IFS_FS_NO_SPACE;goto done;}
    if(inode.sectors_512==0u && inode.size<=sizeof(inode.block_map))
        memcpy(target,inode.block_map,(size_t)inode.size);
    else{
        ifs_ext2_u32 read=0u;
        IfsExt2Status st=ifs_ext2_read_file(&v->media.fs,&inode,0u,target,
                              (uint32_t)inode.size,work,ALLOC_BS,&read);
        if(st!=IFS_EXT2_OK || read!=inode.size){
            rc=st==IFS_EXT2_OK?IFS_FS_IO_ERROR:status(st);goto done;
        }
    }
    *bytes=(uint32_t)inode.size;rc=IFS_FS_OK;
done:
    unscratch(v,work);return v2_leave_operation(rc);
}
static int metadata_hardlink(void *volume,const char *existing,
                             const char *new_path)
{
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);int rc=alloc_profile(v);
    if(rc!=IFS_FS_OK || !existing || !new_path){
        if(rc==IFS_FS_OK)rc=IFS_FS_INVALID;
        return v2_leave_operation(rc);
    }
    if(v->reloc_plan)return v2_leave_operation(IFS_FS_BUSY);
    void *work=scratch(v);if(!work)return v2_leave_operation(IFS_FS_NO_MEMORY);
    IfsExt2Inode source,parent,found;const char *name=NULL;uint32_t length=0u;
    rc=resolve(v,existing,&source,NULL,NULL,work);if(rc!=IFS_FS_OK)goto done;
    const IfsExt2NodeType kind=ifs_ext2_inode_type(&source);
    const int special=kind==IFS_EXT2_NODE_CHARACTER || kind==IFS_EXT2_NODE_BLOCK ||
        kind==IFS_EXT2_NODE_FIFO || kind==IFS_EXT2_NODE_SOCKET;
    if((kind!=IFS_EXT2_NODE_REGULAR && kind!=IFS_EXT2_NODE_SYMLINK && !special) ||
       !source.links_count || source.links_count==UINT16_MAX){
        rc=IFS_FS_UNSUPPORTED;goto done;
    }
    if(special && source.size){
        rc=IFS_FS_UNSUPPORTED;goto done;
    }
    rc=alloc_parent(v,new_path,&parent,&name,&length,work);if(rc!=IFS_FS_OK)goto done;
    if(parent.flags || !parent.size || parent.size%ALLOC_BS ||
       parent.size>UINT32_MAX){rc=IFS_FS_UNSUPPORTED;goto done;}
    IfsExt2Status st=engine()->lookup(&v->media,parent.number,name,length,
                                      &found,work,ALLOC_BS);
    if(st==IFS_EXT2_OK){rc=IFS_FS_EXISTS;goto done;}
    if(st!=IFS_EXT2_ERROR_NOT_FOUND){rc=status(st);goto done;}
    AllocTxn t={.v=v,.hint=v->allocation_hint};
    AllocPatch *pp,*sp;uint8_t *praw,*sraw;
    rc=alloc_inode(&t,parent.number,&pp,&praw);if(rc!=IFS_FS_OK)goto release;
    rc=alloc_inode(&t,source.number,&sp,&sraw);if(rc!=IFS_FS_OK)goto release;
    uint8_t dir_type=kind==IFS_EXT2_NODE_CHARACTER?3u:
        kind==IFS_EXT2_NODE_BLOCK?4u:kind==IFS_EXT2_NODE_FIFO?5u:
        kind==IFS_EXT2_NODE_SOCKET?6u:kind==IFS_EXT2_NODE_SYMLINK?7u:1u;
    rc=rename_insert_entry(&t,pp,praw,(uint32_t)parent.size,source.number,
                           dir_type,name,length);
    if(rc==IFS_FS_OK){
        alloc_p16(sraw+26u,source.links_count+1u);alloc_touch(v,sraw,0);sp->dirty=1;
        alloc_touch(v,praw,1);pp->dirty=1;
        rc=alloc_commit(&t);
    }
release:
    alloc_release(&t);
done:
    unscratch(v,work);return v2_leave_operation(rc);
}
static int metadata_get_acl(void *volume,const char *path,void *data,
                            uint32_t capacity,uint32_t *bytes)
{
    if(!bytes || (!data && capacity))return IFS_FS_INVALID;
    *bytes=0u;
    if(!v2_enter_operation())return IFS_FS_BUSY;
    CommonVolume *v=session_lookup(volume);
    uint8_t acl[ALLOC_BS];uint32_t length=0u;
    int rc=valid(v)?metadata_get_xattr_locked(v,path,
               "system.posix_acl_access",acl,sizeof(acl),&length):IFS_FS_INVALID;
    if(rc==IFS_FS_OK && !acl_valid(acl,length))rc=IFS_FS_CORRUPT;
    if(rc==IFS_FS_OK){
        *bytes=length;
        if(capacity<length)rc=IFS_FS_NO_SPACE;
        else if(length)memcpy(data,acl,length);
    }
    return v2_leave_operation(rc);
}
static int metadata_set_acl(void *volume,const char *path,const void *data,
                            uint32_t bytes)
{
    if((!data && bytes) || (data && !bytes))return IFS_FS_INVALID;
    return metadata_change_xattr(volume,path,"system.posix_acl_access",
                                 data,bytes,0u,!data);
}
#endif
static const IfsFsMetadataOpsV2 metadata_group={
    .header={IFS_FS_GROUP_ABI_V2,sizeof(metadata_group),
             IFS_FS_GROUP_METADATA,0u,IFS_FS_META_GET_TIMES|IFS_FS_META_GET_MODE
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
             |IFS_FS_META_SET_TIMES|IFS_FS_META_SET_MODE|
              IFS_FS_META_SYMLINK|IFS_FS_META_READLINK
             |IFS_FS_META_HARDLINK
             |IFS_FS_META_GET_XATTR|IFS_FS_META_SET_XATTR
             |IFS_FS_META_GET_ACL|IFS_FS_META_SET_ACL
#endif
             },
    .get=metadata_get
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
    ,.set=metadata_set,.symlink=metadata_symlink,.readlink=metadata_readlink,
     .hardlink=metadata_hardlink,.get_xattr=metadata_get_xattr,
     .set_xattr=metadata_set_xattr,.get_acl=metadata_get_acl,
     .set_acl=metadata_set_acl
#endif
};
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
static int ext2_format_profile(IfsFsFormatProfileV2 *profile)
{
    if(!profile || profile->structure_bytes<sizeof(*profile))
        return IFS_FS_INVALID;
    *profile=(IfsFsFormatProfileV2){
        .structure_bytes=sizeof(*profile),
        .flags=IFS_FS_FORMAT_ACCEPTS_LABEL|IFS_FS_FORMAT_REQUIRE_CHECK,
        .format_variant=2u,.probe_variant=2u,
        .exact_block_bytes=FMT_BLOCK,.layout=IFS_FS_LAYOUT_MULTI_EXTENT,
        .minimum_bytes=UINT64_C(4096)*FMT_BLOCK,
        .recommended_bytes=UINT64_C(1024)*1024u*1024u,
        .maximum_bytes=UINT64_C(128)*FMT_BPG*FMT_BLOCK
    };
    return IFS_FS_OK;
}
static const IfsFsFormatProfileOpsV2 format_profile_group={
    .header={IFS_FS_GROUP_ABI_V2,sizeof(IfsFsFormatProfileOpsV2),
             IFS_FS_GROUP_FORMAT_PROFILE,0u,IFS_FS_FORMAT_PROFILE_DEFAULT},
    .get_default=ext2_format_profile
};
#endif

static const IfsFsGroupHeaderV2 *query_group(uint32_t group,
                                              uint32_t minimum,
                                              uint32_t maximum)
{
    if (minimum > IFS_FS_GROUP_ABI_V2 || maximum < IFS_FS_GROUP_ABI_V2)
        return NULL;
    if (group == IFS_FS_GROUP_CORE) return &core_group.header;
    if (group == IFS_FS_GROUP_VOLUME) return &volume_group.header;
    if (group == IFS_FS_GROUP_DEFRAG) return &defrag_group.header;
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
    if (group == IFS_FS_GROUP_HANDLES) return &handles_group.header;
    if (group == IFS_FS_GROUP_ALLOCATION) return &allocation_group.header;
    if (group == IFS_FS_GROUP_FORMAT_PROFILE) return &format_profile_group.header;
#endif
    if (group == IFS_FS_GROUP_METADATA) return &metadata_group.header;
    return NULL;
}
static const IfsPartitionModuleV2 common_v2 = {
    {
    .abi_version = IFS_FS_COMMON_ABI_V2,
    .structure_bytes = sizeof(IfsPartitionModuleV2),
    .format_id = "ext2",
#if defined(IFS_EXT2_FIRMWARE_BUILD)
    .runtime_profiles = IFS_FS_PROFILE_FREESTANDING | IFS_FS_PROFILE_FIRMWARE,
#else
    .runtime_profiles = (IFS_FS_PROFILE_HOSTED | IFS_FS_PROFILE_FREESTANDING | IFS_FS_PROFILE_FIRMWARE),
#endif
    .group_mask = IFS_FS_GROUP_BIT(IFS_FS_GROUP_CORE) |
                  IFS_FS_GROUP_BIT(IFS_FS_GROUP_VOLUME) |
                  IFS_FS_GROUP_BIT(IFS_FS_GROUP_DEFRAG) |
#if !defined(IFS_EXT2_FIRMWARE_BUILD)
                  IFS_FS_GROUP_BIT(IFS_FS_GROUP_HANDLES) |
                  IFS_FS_GROUP_BIT(IFS_FS_GROUP_ALLOCATION) |
                  IFS_FS_GROUP_BIT(IFS_FS_GROUP_FORMAT_PROFILE) |
#endif
                  IFS_FS_GROUP_BIT(IFS_FS_GROUP_METADATA),
    .query_group = query_group
},
    IFS_PARTITION_PROVIDER_V2
};

__attribute__((visibility("default")))
const IfsFsModuleApiV2 *infiltrator_filesystem_api_v2(void)
{
    return &common_v2.base;
}
