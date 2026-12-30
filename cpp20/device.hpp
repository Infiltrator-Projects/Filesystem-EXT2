// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <infiltratr/filesystem_module_v2.h>
#include "bytes.hpp"
#include "../include/ext2_format.h"
#include "../include/ext2_native.h"

namespace ext2 {
using Byte = uint8_t;
using U32 = uint32_t;
using U64 = uint64_t;
using Host = IfsFsHostRuntimeV2;
constexpr int ok = IFS_FS_OK, done = IFS_FS_END, absent = IFS_FS_NOT_FOUND;
constexpr int invalid = IFS_FS_INVALID, io = IFS_FS_IO_ERROR, corrupt = IFS_FS_CORRUPT;
constexpr int full = IFS_FS_NO_SPACE, exists = IFS_FS_EXISTS, denied = IFS_FS_ACCESS;
constexpr int oom = IFS_FS_NO_MEMORY, unsupported = IFS_FS_UNSUPPORTED, busy = IFS_FS_BUSY;
#define EXT_TRY(expression) do { const int status_ = (expression); if (status_) return status_; } while (0)

constexpr U64 least(U64 a, U64 b) { return a < b ? a : b; }
constexpr U64 ceilDiv(U64 n, U64 d) { return n/d + (n%d != 0); }
constexpr U32 align4(U32 n) { return (n + 3) & ~3u; }
constexpr bool power2(U32 n) { return n && !(n & (n-1)); }
inline U32 u16(const Byte *p) { return p[0] | (U32(p[1]) << 8); }
inline U32 u32(const Byte *p) { return u16(p) | (u16(p+2) << 16); }
inline void put16(Byte *p, U32 n) { p[0] = Byte(n); p[1] = Byte(n >> 8); }
inline void put32(Byte *p, U32 n) { put16(p,n); put16(p+2,n >> 16); }
inline bool bit(const Byte *p, U32 i) { return p[i/8] & (1u << (i%8)); }
inline void assignBit(Byte *p, U32 i, bool on = true) {
    const Byte mask = Byte(1u << (i%8));
    if (on) p[i/8] |= mask;
    else p[i/8] &= Byte(~mask);
}

struct Device {
    Host host{};
    explicit Device(const Host &source) {
        memcpy(&host,&source,least(source.structure_bytes,sizeof(host)));
        host.structure_bytes = least(source.structure_bytes,sizeof(host));
    }
    bool readonly() const { return host.capabilities & IFS_FS_HOST_READ_ONLY; }
    bool cancelled() const { return host.cancelled && host.cancelled(host.context); }
    U32 now() const {
        U64 t = host.realtime_ns ? host.realtime_ns(host.context)/1000000000 : 0;
        return least(t,INT32_MAX);
    }
    void *allocate(size_t n) const { return host.allocate(host.context,n); }
    void release(void *p) const { if (p) host.release(host.context,p); }
    int read(U64 offset, void *p, U32 n) const {
        return ifs_fs_host_read_bytes_v2(&host,offset,p,n);
    }
    int write(U64 offset, const void *p, U32 n) const {
        return ifs_fs_host_write_bytes_v2(&host,offset,p,n);
    }
    int flush() const {
        if (readonly()) return ok;
        return host.flush(host.context) ? io : ok;
    }
};

template<class T = Byte> class Buffer {
    const Device &device;
    T *data;
public:
    Buffer(const Device &d, size_t count) : device(d),
        data(count && count <= SIZE_MAX/sizeof(T) ?
             static_cast<T *>(d.allocate(count*sizeof(T))) : nullptr) {
        if (data) memset(data,0,count*sizeof(T));
    }
    Buffer(const Buffer &) = delete;
    Buffer &operator=(const Buffer &) = delete;
    ~Buffer() { device.release(data); }
    T *get() const { return data; }
    T &operator[](size_t i) const { return data[i]; }
    explicit operator bool() const { return data; }
};

constexpr U32 extAttr=8, resizeInode=16, dirIndex=32;
constexpr U32 fileType=2, metaBg=16, sparseSuper=1, largeFile=2;
constexpr U32 immutable=16, appendOnly=32, indexed=0x1000;
constexpr U32 protectedFlags=immutable|appendOnly;
constexpr U32 unknownLayout=0x200|0x800|0x80000|0x10000000;
constexpr U32 maxLinks=32000;
// lib/ext2fs/ext2_fs.h, EXT2_MAX_BLOCKS_PER_GROUP. The largest
// byte-aligned group that fits a classic 16-bit free count.
constexpr U32 maxGroupBlocks=(1u<<16)-8;
struct Geometry {
    U32 bs{}, blocks{}, first{}, bpg{}, ipg{}, inodes{}, inodeBytes{}, firstInode{};
    U32 groups{}, tableBlocks{}, descriptors{}, reservedGdt{}, firstMeta{};
    U32 revision{}, compat{}, incompat{}, roCompat{}, creator{};
    U64 start(U32 g) const { return first+U64(g)*bpg; }
    U32 span(U32 g) const { return least(bpg,blocks-start(g)); }
    U32 groupOf(U32 n) const { return (n-first)/bpg; }
    U64 offset(U32 n) const { return U64(n)*bs; }
    bool hasSuper(U32 g) const {
        if (!(roCompat & sparseSuper) || g<2) return true;
        constexpr U32 bases[]{3,5,7};
        for (U32 prime : bases) {
            U32 v=g;
            while (!(v%prime)) v/=prime;
            if (v==1) return true;
        }
        return false;
    }
    U32 descriptorBlock(U32 g) const {
        U32 per=bs/32, ordinal=g/per;
        if (!(incompat & metaBg) || ordinal<firstMeta)
            return first+1+ordinal;
        return start(ordinal*per)+hasSuper(ordinal*per);
    }
    U32 prefix(U32 g) const {
        U32 per=bs/32;
        if (!(incompat & metaBg))
            return hasSuper(g) ? 1+descriptors+reservedGdt : 0;
        if (g/per<firstMeta) return hasSuper(g) ? 1+firstMeta : 0;
        return U32(hasSuper(g)) + (g%per<2 || g%per==per-1);
    }
    // Limit the highest offset by the pointer tree and the 512-byte i_blocks
    // budget. A completely populated tree must include its index pages.
    U64 maxSize(bool expanding=false) const {
        if (!expanding && !(roCompat & largeFile)) return 0x7fffffff;
        U64 p=bs/4, sectors=UINT32_MAX/(bs/512);
        // Linux 2.6.32 reserves all three levels of indirect metadata.
        U64 overhead=3+2*p+p*p;
        if (sectors>overhead) return least(12+p+p*p+p*p*p,sectors-overhead)*bs;
        // Beyond that kernel's page sizes use the actual populated tree.
        U64 lo=0,hi=sectors;
        while (lo<hi) {
            U64 n=(lo+hi+1)/2, rest=n>12 ? n-12 : 0;
            U64 meta=ceilDiv(rest,p);
            if (rest>p) meta+=ceilDiv(rest-p,p*p);
            if (rest>p+p*p) ++meta;
            if (n+meta<=sectors) lo=n;
            else hi=n-1;
        }
        return lo*bs;
    }
    int decode(const Byte *s, U64 capacity, bool writing) {
        if (u16(s+56)!=0xef53) return absent;
        revision=u32(s+76); creator=u32(s+72);
        if (revision>1 || u32(s+24)>6 || u32(s+24)!=u32(s+28)) return unsupported;
        bs=1024u << u32(s+24);
        blocks=u32(s+4); first=u32(s+20); bpg=u32(s+32);
        inodes=u32(s); ipg=u32(s+40);
        inodeBytes=revision ? u16(s+88) : 128;
        firstInode=revision ? u32(s+84) : 11;
        compat=u32(s+92); incompat=u32(s+96); roCompat=u32(s+100);
        if ((compat&4) || (roCompat&0x200) || (incompat & ~(fileType|metaBg)) ||
            (writing && ((roCompat&~7u) || (compat&~0x3bu) || creator!=0)))
            return unsupported;
        if (!revision && (compat || incompat || roCompat)) return unsupported;
        reservedGdt=(compat&resizeInode) ? u16(s+206) : 0;
        firstMeta=(incompat&metaBg) ? u32(s+260) : 0;
        if (first!=(bs==1024) || blocks<=first || offset(blocks)>capacity ||
            !bpg || bpg>bs*8 || !ipg || ipg>bs*8 || firstInode<11 || (inodes>=11 && firstInode>ipg) ||
            !power2(inodeBytes) || inodeBytes<128 || inodeBytes>bs ||
            ipg%(bs/inodeBytes) || inodes<2 || u32(s+8)>blocks ||
            u32(s+12)>blocks || u32(s+16)>inodes) return corrupt;
        groups=ceilDiv(blocks-first,bpg);
        descriptors=ceilDiv(groups,bs/32);
        tableBlocks=ipg/(bs/inodeBytes);
        if (U64(groups)*ipg!=inodes || firstMeta>descriptors ||
            tableBlocks+2+prefix(0)>bpg || (reservedGdt && (incompat&metaBg))) return corrupt;
        if (reservedGdt>bs/4 || ((compat&resizeInode) && (incompat&metaBg))) return corrupt;
        if (writing && (bpg>maxGroupBlocks || ipg>65535)) return unsupported;
        return ok;
    }
};

struct Handle {
    Handle *next;
    uintptr_t id;
    U32 number,generation,flags,epoch;
    U64 cursor;
    bool isDir,unlinked;
};

// The lease serialises all access to these transient, inode-keyed windows.
// [begin,end) is a locality preference. Only allocated blocks alter the map.
struct Reservation {
    Reservation *next{};
    U32 inode{},goal{IFS_EXT2_RESERVATION_DEFAULT};
    U32 begin{},end{},cursor{},hits{};
    void discard() { begin=end=cursor=hits=0; }
};
struct Plan;
struct Volume final : Device, Geometry {
    Byte super[1024]{};
    IfsExt2MountOptions policy{0,0,0,0022,0};
    U32 alternate{},mountState{},nextGeneration{};
    bool mountedWrite{};
    U32 reservedUid{},reservedGid{};
    Byte *debts{};
    // Keep the complete original state, including a previous error. The
    // mount count wraps at 16 bits. Write time and mount time are unsigned.
    void superTime(Byte *s,U32 field) const {
        if (host.realtime_ns)
            put32(s+field,least(host.realtime_ns(host.context)/1000000000,UINT32_MAX));
    }
    void startMount(Byte *s) const {
        if (!u16(s+54)) put16(s+54,20);
        put16(s+52,u16(s+52)+1);
        if (mountState&1) superTime(s,44);
        put16(s+58,mountState&2u);
        superTime(s,48);
    }
    int transition(bool opening) {
        Byte next[1024];
        memcpy(next,super,sizeof(next));
        if (opening) startMount(next);
        else {
            put16(next+58,mountState);
            superTime(next,48);
        }
        // Restore the entire old record on a short write or failed barrier.
        // The sector helper preserves any boot bytes sharing the same sector.
        int rc=write(1024,next,sizeof(next));
        if (!rc) rc=flush();
        if (rc) {
            if (write(1024,super,sizeof(super)) || flush()) {
                poisoned=true;
                put16(next+58,2);
                (void)write(1024,next,sizeof(next));
                (void)flush();
            }
            return rc;
        }
        memcpy(super,next,sizeof(next));
        mountedWrite=opening;
        return ok;
    }
    U32 freshGeneration(U32 previous) {
        while (!nextGeneration || nextGeneration==previous) ++nextGeneration;
        return nextGeneration++;
    }
    U32 descriptorBlock(U32 g) const {
        if (alternate) {
            U32 per=bs/32;
            bool traditional=!(incompat&metaBg) || alternate/per<firstMeta;
            if (traditional && (!(incompat&metaBg) || g/per<firstMeta))
                return start(alternate)+1+g/per;
            if (!traditional && alternate/per==g/per &&
                (alternate%per==1 || alternate%per==per-1)) return start(alternate)+1;
        }
        return Geometry::descriptorBlock(g);
    }
    int mountPolicy() {
        if (host.structure_bytes<IFS_FS_HOST_V2_OPTIONS_BYTES || !host.options_bytes) return ok;
        const void *data;
        U32 bytes;
        EXT_TRY(ifs_fs_host_options_v2(&host,"ext2",&data,&bytes));
        // A format request may still be attached to the host on remount.
        if (bytes==sizeof(IfsExt2FormatOptions) || bytes==sizeof(IfsExt2LayoutOptions)) return ok;
        if (bytes==sizeof(IfsExt2LinuxMountOptions)) {
            IfsExt2LinuxMountOptions args;
            memcpy(&args,data,sizeof(args));
            policy=args.base;
            reservedUid=args.reserved_uid;
            reservedGid=args.reserved_gid;
        } else {
            if (bytes!=sizeof(policy)) return invalid;
            memcpy(&policy,data,sizeof(policy));
            if (policy.flags&(IFS_EXT2_RESUID|IFS_EXT2_RESGID)) return invalid;
        }
        if (policy.flags & ~0x1ffffu || policy.umask & ~0777u ||
            ((policy.flags&IFS_EXT2_GRPID) && (policy.flags&IFS_EXT2_SYSVGROUPS)) ||
            ((policy.flags&IFS_EXT2_RESTORE_PRIMARY) && (!policy.superblock_1k || readonly())) ||
            ((policy.flags&IFS_EXT2_NOATIME) && (policy.flags&IFS_EXT2_STRICTATIME)))
            return invalid;
        return ok;
    }
    U32 readId(const Byte *low,const Byte *high) const {
        return u16(low) | (policy.flags&IFS_EXT2_NO_UID32 ? 0 : u16(high)<<16);
    }
    void writeId(Byte *low,Byte *high,U32 id) const {
        // fs_high2lowuid/gid use the Linux overflow identity for a value
        // that cannot be represented by a legacy 16-bit inode owner.
        if ((policy.flags & IFS_EXT2_NO_UID32) && id>65535) id=65534;
        put16(low,id);
        put16(high,id>>16);
    }
    bool privilegedBlocks() const {
        return !policy.uid || policy.uid==reservedUid ||
               (reservedGid && policy.gid==reservedGid);
    }
    // A hash only selects a candidate. Validate its current inode and
    // compare complete attribute records before sharing anything.
    struct AttributeHint { U32 inode,block,generation; };
    AttributeHint hints[32]{};
    Reservation *windows{};
    Reservation *window(U32 ino) const {
        for (auto *r=windows;r;r=r->next) if (r->inode==ino) return r;
        return nullptr;
    }
    void discardWindow(U32 ino,bool remove=false) {
        for (Reservation **p=&windows;*p;p=&(*p)->next) if ((*p)->inode==ino) {
            auto *r=*p;
            if (remove) { *p=r->next; release(r); }
            else r->discard();
            return;
        }
    }
    ~Volume() {
        release(debts);
        while (windows) {
            auto *r=windows;
            windows=r->next;
            release(r);
        }
    }
    Handle *handles{};
    Plan *plan{};
    U32 hint{}, epoch{}, unlinked{};
    bool open(U32 number,bool detachedOnly=false) const {
        for (Handle *f=handles;f;f=f->next)
            if (f->number==number && (!detachedOnly || f->unlinked)) return true;
        return false;
    }
    bool poisoned{}, recovered{}, checked{};
    explicit Volume(const Host &h) : Device(h) {}
    int load() {
        U64 pos=policy.superblock_1k ? U64(policy.superblock_1k)*1024 : 1024;
        if (pos>host.volume_bytes-1024) return invalid;
        EXT_TRY(read(pos,super,sizeof(super)));
        EXT_TRY(decode(super,host.volume_bytes,!readonly()));
        // s_default_mount_opts appeared with the dynamic superblock.
        U32 defaults=revision ? u32(super+256) : 0;
        if ((defaults&2) && !(policy.flags&IFS_EXT2_SYSVGROUPS)) policy.flags|=IFS_EXT2_GRPID;
        if (defaults&16) policy.flags|=IFS_EXT2_NO_UID32;
        if (policy.flags&IFS_EXT2_DISK_DEFAULTS) {
            if (!(defaults&4)) policy.flags|=IFS_EXT2_NO_USER_XATTR;
            if (!(defaults&8)) policy.flags|=IFS_EXT2_NO_ACL;
        }
        if (!(policy.flags&IFS_EXT2_RESUID)) reservedUid=u16(super+80);
        if (!(policy.flags&IFS_EXT2_RESGID)) reservedGid=u16(super+82);
        if (!policy.superblock_1k) return ok;
        if (pos%bs || pos/bs>=blocks || pos/bs<=first) return invalid;
        U32 group=groupOf(pos/bs);
        if (!group || !hasSuper(group) || start(group)!=pos/bs ||
            (revision && u16(super+90)!=(group&0xffff))) return corrupt;
        if (!readonly() && !(policy.flags & IFS_EXT2_RESTORE_PRIMARY)) return denied;
        if (!readonly()) {
            Byte primary[1024];
            EXT_TRY(read(1024,primary,1024));
            // An older replica of a differently sized or upgraded volume
            // cannot authorise rolling that volume back to another geometry.
            bool blank=true;
            for (Byte b:primary) if (b) { blank=false; break; }
            if (!blank &&
                (u32(primary)!=inodes || u32(primary+4)!=blocks || u32(primary+76)!=revision ||
                 u32(primary+32)!=bpg || u32(primary+40)!=ipg ||
                 u32(primary+24)!=u32(super+24) ||
                 (revision && (memcmp(primary+88,super+88,2) ||
                               memcmp(primary+92,super+92,28))))) return corrupt;
        }
        alternate=group;
        return ok;
    }
    bool tiny() const { return inodes<firstInode; }
    int writable() const {
        if (poisoned) return io;
        if (plan) return busy;
        if (tiny()) return unsupported;
        return readonly() ? denied : ok;
    }
    int describe(IfsFsVolumeInfoV2 *info) const {
        if (!info || info->structure_bytes<sizeof(*info)) return invalid;
        *info={sizeof(*info),2,255,bs,offset(blocks),offset(u32(super+12))};
        return ok;
    }
};
} // namespace ext2
