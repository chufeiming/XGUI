/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TextCache.cpp
 *  模块:   render（L4 渲染与合成） / textcache（字形图集缓存）
 *  职责:   GPU 字形图集的 Shelf 槽位分配、条目查询与显式失效
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **两级缓存分层，本文件只管 L2（图集槽位）**：字形覆盖率位图由 L3 的
 *      字形缓存提供，它在多个图集之间通用；图集槽位则是**上下文特定**的。
 *      把两者混在一起会让"字形缓存"随图集淘汰而丢失（TextCache.h 文件头）。
 *      **条目键必须含亚像素相位**：LCD 模式需按 3 个水平相位分别烘焙，相位
 *      不同则覆盖率不同、图集内容不同。键漏掉相位 ⇒ 字形被错误复用 ⇒ 彩色
 *      边或异常粗细。本实现不解释键的构成（键由调用方按
 *      (字体, 字号, 字形 ID, AA 模式, 亚像素相位) 合成），但**保证同键至多
 *      出现一次**。
 *
 *      **失效是显式的，且槽位归还分配器**：失效后的槽位被 Shelf 分配器重新
 *      分配（同键的后续请求会重新烘焙）。**设备丢失时整个图集失效**
 *      （11 篇 §5.1：GPU 纹理随整个后端资源集失效）⇒ 调用 Clear。
 *
 *      **分配用 Shelf（按行）**：实现简单、碎片率中等，对 UI 图标集足够；
 *      Skyline 碎片更少但实现复杂、Buddy 对非 2 幂尺寸浪费大（07 篇 §6.2）。
 *      本实现只提供 Shelf，Skyline/Buddy 返回 XG_UNSUPPORTED（MILD，调用方
 *      据此能力探测降级，而不是静默换成另一种策略）。
 *------------------------------------------------------------------------------
 *  依赖:   core/mem、core/status、render/textcache
 *  导出:   XgTextAtlas_Create/Reserve/AskEntry/Invalidate/Clear/AskCount
 *  不变量: 同一条目键在图集中至多出现一次；图集边长为 2 的幂且 <= 上限；
 *          条目数 <= XG_RENDER_MAX_ATLAS_ENTRIES；失效后的槽位可被重新分配
 *  线程:   ctx-confined（一个图集同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "XGUI/Render/TextCache.h"

#include <string.h>

#include "XGUI/Core/Diag.h"

namespace {

/// 哈希表空槽标记（键不可能取该值——调用方键由内容哈希合成）。
constexpr uint32_t kSlotEmpty = 0xFFFFFFFFu;

/// 哈希表墓碑标记（键已被删除，但探测链尚未断开）。
constexpr uint32_t kSlotTomb = 0xFFFFFFFEu;

/// 初始条目数组容量。
constexpr uint32_t kInitialEntryCap = 64u;

/// 初始哈希表容量（2 的幂）。
constexpr uint32_t kInitialHashCap = 128u;

/// 整数散列（Knuth 乘法散列）：把连续键打散，避免探测退化。
uint32_t hashKey(uint32_t key) {
    return key * 2654435761u;
}

/// 判定是否为 2 的幂（且大于 0）。
bool isPowerOfTwo(uint32_t v) {
    return v != 0u && (v & (v - 1u)) == 0u;
}

/// 图集（布局私有；由 Arena 承载）。
struct XgTextAtlasImpl {
    XgArena*         arena;
    uint32_t         size;         ///< 图集边长（像素）
    XgAtlasStrategy  strategy;     ///< 分配策略
    uint32_t         shelfX;       ///< 当前 shelf 的写入位置 X
    uint32_t         shelfY;       ///< 当前 shelf 的上边界 Y
    uint32_t         shelfH;       ///< 当前 shelf 的高度
    XgAtlasEntry*    entries;      ///< 条目数组
    uint32_t         entryCount;
    uint32_t         entryCap;
    uint32_t*        hashKeys;     ///< 键数组（开放寻址）
    uint32_t*        hashVals;     ///< 对应的条目下标
    uint32_t         hashCap;      ///< 哈希容量（2 的幂）
    uint32_t         hashUsed;     ///< 已占用槽数（含墓碑）
};

/// 查找键所在的哈希槽；未找到返回 kSlotEmpty。
uint32_t findKeySlot(const XgTextAtlasImpl* atlas, uint32_t key) {
    if (atlas->hashCap == 0u) {
        return kSlotEmpty;
    }
    const uint32_t mask = atlas->hashCap - 1u;
    uint32_t slot = hashKey(key) & mask;
    for (uint32_t probe = 0u; probe <= mask; ++probe) {
        const uint32_t k = atlas->hashKeys[slot];
        if (k == kSlotEmpty) {
            return kSlotEmpty;
        }
        if (k == key) {
            return slot;
        }
        slot = (slot + 1u) & mask;
    }
    return kSlotEmpty;
}

/// 查找条目下标；未找到返回 false。
bool findEntry(const XgTextAtlasImpl* atlas, uint32_t key, uint32_t* outIndex) {
    const uint32_t slot = findKeySlot(atlas, key);
    if (slot == kSlotEmpty) {
        return false;
    }
    if (outIndex != nullptr) {
        *outIndex = atlas->hashVals[slot];
    }
    return true;
}

/// 在哈希表中为 key 找槽位（可复用墓碑）；返回 false 表示哈希表已满。
bool findFreeSlot(const XgTextAtlasImpl* atlas, uint32_t key, uint32_t* outSlot, bool* outReuseTomb) {
    const uint32_t mask = atlas->hashCap - 1u;
    uint32_t slot = hashKey(key) & mask;
    bool sawTomb = false;
    uint32_t tombSlot = 0u;
    for (uint32_t probe = 0u; probe <= mask; ++probe) {
        const uint32_t k = atlas->hashKeys[slot];
        if (k == kSlotEmpty) {
            if (outReuseTomb != nullptr) {
                *outReuseTomb = sawTomb;
            }
            if (sawTomb) {
                *outSlot = tombSlot;
            } else {
                *outSlot = slot;
            }
            return true;
        }
        if (k == kSlotTomb && !sawTomb) {
            sawTomb = true;
            tombSlot = slot;
        }
        slot = (slot + 1u) & mask;
    }
    return false;
}

/// 重建哈希表（容量翻倍；墓碑一并清除）。
XgStatus rehash(XgTextAtlasImpl* atlas, uint32_t newCap) {
    void* keyMem = nullptr;
    void* valMem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(atlas->arena, sizeof(uint32_t) * static_cast<size_t>(newCap), &keyMem));
    XG_PROPAGATE(XgArena_Alloc(atlas->arena, sizeof(uint32_t) * static_cast<size_t>(newCap), &valMem));
    uint32_t* keys = static_cast<uint32_t*>(keyMem);
    uint32_t* vals = static_cast<uint32_t*>(valMem);
    for (uint32_t i = 0u; i < newCap; ++i) {
        keys[i] = kSlotEmpty;
        vals[i] = 0u;
    }
    atlas->hashKeys = keys;
    atlas->hashVals = vals;
    atlas->hashCap = newCap;
    atlas->hashUsed = 0u;

    /* 重新插入全部条目（保持确定性：按条目数组顺序插入）。 */
    for (uint32_t i = 0u; i < atlas->entryCount; ++i) {
        uint32_t slot = 0u;
        bool reuse = false;
        if (!findFreeSlot(atlas, atlas->entries[i].key, &slot, &reuse)) {
            return XG_OOM;
        }
        atlas->hashKeys[slot] = atlas->entries[i].key;
        atlas->hashVals[slot] = i;
        ++atlas->hashUsed;
    }
    return XG_OK;
}

/// 扩容条目数组（Arena 分配 + 拷贝）。
XgStatus growEntries(XgTextAtlasImpl* atlas) {
    uint32_t newCap = (atlas->entryCap == 0u) ? kInitialEntryCap : atlas->entryCap * 2u;
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(atlas->arena, sizeof(XgAtlasEntry) * static_cast<size_t>(newCap), &mem));
    XgAtlasEntry* dst = static_cast<XgAtlasEntry*>(mem);
    if (atlas->entryCount > 0u && atlas->entries != nullptr) {
        memcpy(dst, atlas->entries, sizeof(XgAtlasEntry) * static_cast<size_t>(atlas->entryCount));
    }
    atlas->entries = dst;
    atlas->entryCap = newCap;
    return XG_OK;
}

/// 记录一次降级（能力缺失必须可诊断，07 篇 §6.1）。
void noteUnsupportedStrategy(XgAtlasStrategy strategy) {
    (void)XgDiag_Emit(XG_DIAG_WARN, XG_UNSUPPORTED,
                      "text atlas: only shelf strategy is implemented",
                      __FILE__, __LINE__);
    (void)strategy;
}

} // namespace

/// 字形图集（布局私有；由 Arena 承载，**arena-scoped** 所有权）。
struct XgTextAtlas {
    XgTextAtlasImpl impl;
};

XgStatus XgTextAtlas_Create(XgArena* arena, uint32_t size, XgAtlasStrategy strategy,
                             XgTextAtlas** out) {
    if (arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!isPowerOfTwo(size) || size > XG_RENDER_MAX_ATLAS_SIZE) {
        return XG_RANGE;
    }
    if (strategy != XG_ATLAS_SHELF) {
        noteUnsupportedStrategy(strategy);
        return XG_UNSUPPORTED;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(arena, sizeof(XgTextAtlas), &mem));
    XgTextAtlas* atlas = static_cast<XgTextAtlas*>(mem);
    memset(atlas, 0, sizeof(*atlas));
    atlas->impl.arena = arena;
    atlas->impl.size = size;
    atlas->impl.strategy = strategy;
    *out = atlas;
    return XG_OK;
}

XgStatus XgTextAtlas_Reserve(XgTextAtlas* atlas, uint32_t w, uint32_t h,
                              uint32_t key, XgAtlasEntry* rect) {
    if (atlas == nullptr || rect == nullptr) {
        return XG_BAD_PARAM;
    }
    if (w == 0u || h == 0u || w > atlas->impl.size || h > atlas->impl.size) {
        return XG_BAD_PARAM;
    }
    if (key == kSlotEmpty || key == kSlotTomb) {
        return XG_BAD_PARAM;
    }
    XgTextAtlasImpl* impl = &atlas->impl;

    /* 同键复用：同一条目键在图集中至多出现一次。 */
    uint32_t existing = 0u;
    if (findEntry(impl, key, &existing)) {
        *rect = impl->entries[existing];
        return XG_OK;
    }
    if (impl->entryCount >= XG_RENDER_MAX_ATLAS_ENTRIES) {
        return XG_RENDER_TEXTURE_LIMIT;
    }

    /* Shelf 分配：当前行放不下 ⇒ 开新行；新行也放不下 ⇒ 图集已满。 */
    if (impl->shelfX + w > impl->size) {
        impl->shelfY += impl->shelfH;
        impl->shelfX = 0u;
        impl->shelfH = 0u;
        if (impl->shelfY + h > impl->size) {
            return XG_RENDER_TEXTURE_LIMIT;
        }
    }

    /* 哈希表：负载过半时翻倍重建（开放寻址的均摊查找要求低负载）。
     * ⚠ 重建必须发生在**新条目入表之前**，否则新键会被插入两次
     *   （重建时按 entries[0, entryCount) 回填 + 随后再插一次），
     *   那会破坏"同一条目键至多出现一次"的不变式。 */
    if (impl->hashCap == 0u) {
        XG_PROPAGATE(rehash(impl, kInitialHashCap));
    } else if (impl->hashUsed * 2u >= impl->hashCap) {
        XG_PROPAGATE(rehash(impl, impl->hashCap * 2u));
    }
    uint32_t slot = 0u;
    bool reuseTomb = false;
    if (!findFreeSlot(impl, key, &slot, &reuseTomb)) {
        return XG_OOM;
    }

    if (impl->entryCount >= impl->entryCap) {
        XG_PROPAGATE(growEntries(impl));
    }
    const uint32_t entryIndex = impl->entryCount;
    XgAtlasEntry* entry = &impl->entries[entryIndex];
    entry->x = impl->shelfX;
    entry->y = impl->shelfY;
    entry->w = w;
    entry->h = h;
    entry->padding = 0u;
    entry->key = key;
    ++impl->entryCount;

    impl->shelfX += w;
    if (impl->shelfH < h) {
        impl->shelfH = h;
    }

    if (impl->hashKeys[slot] == kSlotEmpty) {
        ++impl->hashUsed;
    }
    impl->hashKeys[slot] = key;
    impl->hashVals[slot] = entryIndex;

    *rect = *entry;
    return XG_OK;
}

XgStatus XgTextAtlas_AskEntry(const XgTextAtlas* atlas, uint32_t key, XgAtlasEntry* entry) {
    if (atlas == nullptr || entry == nullptr) {
        return XG_BAD_PARAM;
    }
    uint32_t index = 0u;
    if (!findEntry(&atlas->impl, key, &index)) {
        return XG_NOT_FOUND;
    }
    *entry = atlas->impl.entries[index];
    return XG_OK;
}

XgStatus XgTextAtlas_Invalidate(XgTextAtlas* atlas, uint32_t key) {
    if (atlas == nullptr) {
        return XG_BAD_PARAM;
    }
    XgTextAtlasImpl* impl = &atlas->impl;
    uint32_t index = 0u;
    if (!findEntry(impl, key, &index)) {
        return XG_NOT_FOUND;
    }
    /* 删除条目（与末尾交换后缩短），末尾条目的哈希值需同步修正。 */
    const uint32_t last = impl->entryCount - 1u;
    if (index != last) {
        impl->entries[index] = impl->entries[last];
        /* 被搬移条目的键**已在哈希表里**（只是下标变了）⇒ 只改值，不重新插入
         * （重新插入会产生同键双槽，破坏"同键至多出现一次"的不变式）。 */
        const uint32_t movedSlot = findKeySlot(impl, impl->entries[index].key);
        if (movedSlot != kSlotEmpty) {
            impl->hashVals[movedSlot] = index;
        }
    }
    impl->entryCount = last;

    /* 被删键的哈希槽置墓碑（探测链不能断——断链会让后续同族键查不到）。 */
    const uint32_t slot = findKeySlot(impl, key);
    if (slot != kSlotEmpty) {
        impl->hashKeys[slot] = kSlotTomb;
    }
    return XG_OK;
}

XgStatus XgTextAtlas_Clear(XgTextAtlas* atlas) {
    if (atlas == nullptr) {
        return XG_BAD_PARAM;
    }
    XgTextAtlasImpl* impl = &atlas->impl;
    impl->entryCount = 0u;
    impl->shelfX = 0u;
    impl->shelfY = 0u;
    impl->shelfH = 0u;
    if (impl->hashCap != 0u) {
        for (uint32_t i = 0u; i < impl->hashCap; ++i) {
            impl->hashKeys[i] = kSlotEmpty;
        }
        impl->hashUsed = 0u;
    }
    return XG_OK;
}

XgStatus XgTextAtlas_AskCount(const XgTextAtlas* atlas, uint32_t* count) {
    if (atlas == nullptr || count == nullptr) {
        return XG_BAD_PARAM;
    }
    *count = atlas->impl.entryCount;
    return XG_OK;
}
