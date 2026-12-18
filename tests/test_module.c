/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <infiltratr/filesystem_module_v2.h>
#include <stdio.h>
extern const IfsFsModuleApiV2 *infiltrator_filesystem_api_v2(void);
int main(void)
{
    const IfsFsModuleApiV2 *m = infiltrator_filesystem_api_v2();
    if (!ifs_fs_api_v2_valid(m, "ext2") ||
        m->group_mask != (IFS_FS_GROUP_BIT(IFS_FS_GROUP_CORE) |
                          IFS_FS_GROUP_BIT(IFS_FS_GROUP_VOLUME) |
                          IFS_FS_GROUP_BIT(IFS_FS_GROUP_DEFRAG) |
                          IFS_FS_GROUP_BIT(IFS_FS_GROUP_ALLOCATION) |
                          IFS_FS_GROUP_BIT(IFS_FS_GROUP_HANDLES) |
                          IFS_FS_GROUP_BIT(IFS_FS_GROUP_FORMAT_PROFILE) |
                          IFS_FS_GROUP_BIT(IFS_FS_GROUP_METADATA))) {
        fputs("EXT2 is not a genuine native V2-only provider\n", stderr);
        return 1;
    }
    const IfsFsCoreOpsV2 *core =
        (const IfsFsCoreOpsV2 *)ifs_fs_group_v2(m, IFS_FS_GROUP_CORE);
    if (!core || !core->probe || !core->mount || !core->unmount ||
        !core->stat || !core->directory_entry || !core->read ||
        !core->write || !core->create || !core->truncate || !core->remove)
        return 1;
    const IfsFsDefragOpsV2 *defrag =
        (const IfsFsDefragOpsV2 *)ifs_fs_group_v2(m, IFS_FS_GROUP_DEFRAG);
    if (!defrag || defrag->header.capabilities != IFS_FS_DEFRAG_ALL ||
        !defrag->map || !defrag->plan || !defrag->execute ||
        !defrag->verify || !defrag->recover || !defrag->release_plan)
        return 1;
    const IfsFsMetadataOpsV2 *metadata =
        (const IfsFsMetadataOpsV2 *)ifs_fs_group_v2(m, IFS_FS_GROUP_METADATA);
    const uint64_t expected = IFS_FS_META_GET_TIMES | IFS_FS_META_GET_MODE |
        IFS_FS_META_SET_TIMES | IFS_FS_META_SET_MODE | IFS_FS_META_SYMLINK |
        IFS_FS_META_READLINK | IFS_FS_META_HARDLINK | IFS_FS_META_GET_XATTR |
        IFS_FS_META_SET_XATTR | IFS_FS_META_GET_ACL | IFS_FS_META_SET_ACL;
    if (!metadata || metadata->header.capabilities != expected ||
        !metadata->get || !metadata->set) return 1;
    return 0;
}
