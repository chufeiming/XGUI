/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   HiDpi.cpp
 *  模块:   platform（L1 平台抽象） / hidpi（缩放因子与坐标映射）
 *  职责:   设备变换的绑定与快照、逻辑↔物理坐标映射、缩放取整策略
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **这是全内核唯一的坐标折算点**：Qt 把 `mapPositionToNative/FromNative`
 *      散落在各调用点，每漏一处就是一个坐标错位 bug（研究篇 §3 短板 4）。
 *      XGUI 把折算收进本文件：上层只认逻辑像素，物理像素只出现在表面尺寸上。
 *      故本文件之外**不得**出现"乘缩放因子"的代码。
 *      **变换是窗口上的不可变快照**：缩放因子变化时**新建**变换对象而不是原地
 *      改——渲染线程若持有旧快照，不会读到撕裂的值（10 篇 §3.1 的前置条件）。
 *
 *      **取整后必须是 1/4 的整数倍**：字形位图缩放（灰度 AA 到目标尺寸）遇任意
 *      有理数比例，质量与性能双输。故 `XG_HIDI_ROUND_QUARTER`（默认）保证
 *      结果为 n/4；`XG_HIDI_ROUND_NONE` 仅在平台明确支持分数缩放协议时可用
 *      （04 篇 §6.4）。
 *
 *      **往返必须无损**：同一坐标经"逻辑→物理→逻辑"回到原点，误差为 0。
 *      故折算在 double 域完成、只在边界处收敛到 float，且取整步进与浮点
 *      可精确表示的步长对齐（1/2、1/4 步进在二进制里是精确值）。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/status、core/thread、core/mem
 *  导出:   XgHiDpi_Bind、XgHiDpi_AskScaleFactor/AskPixelRatio/MapToPhysical/
 *          MapToLogical/AskTransform/RoundScale
 *  不变量: 变换快照内 scale > 0；同一窗口至多一个绑定项；映射互为逆运算
 *  线程:   ctx-confined（变换快照属绑定它的线程；查询为只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：HiDPI 层）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  **新增公共导出** `XgHiDpi_Bind`：**薄转发**层内
 *                      `XgI_HiDpiBind`（不复制逻辑、不改既有语义）⇒ 设备变换
 *                      首次有了**公共绑定入口**（批次 9a 议题二）。
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

#include <cmath>
#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

namespace {

constexpr uint32_t kInitialCapacity = 8u;

/* ── 变换表条目 ─────────────────────────────────────────────────────────── */
struct TransformEntry {
    XgHandle        window;
    XgDeviceTransform transform;
    XgThreadId      owner;
    bool            used;
};

struct TransformTable {
    TransformEntry* entries;
    uint32_t        capacity;
    uint32_t        count;
};

TransformTable gTransforms = {nullptr, 0u, 0u};

/* 扩容（失败时旧表保持有效） */
XgStatus ensureCapacity(uint32_t need) {
    if (need <= gTransforms.capacity) {
        return XG_OK;
    }
    uint32_t cap = gTransforms.capacity == 0u ? kInitialCapacity : gTransforms.capacity;
    while (cap < need) {
        cap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Realloc(gTransforms.entries,
                                       sizeof(TransformEntry) * static_cast<size_t>(cap), &mem);
    if (st != XG_OK) {
        return st;
    }
    memset(static_cast<char*>(mem) +
               sizeof(TransformEntry) * static_cast<size_t>(gTransforms.capacity),
           0, sizeof(TransformEntry) * static_cast<size_t>(cap - gTransforms.capacity));
    gTransforms.entries = static_cast<TransformEntry*>(mem);
    gTransforms.capacity = cap;
    return XG_OK;
}

TransformEntry* findEntry(XgHandle window) {
    for (uint32_t i = 0; i < gTransforms.count; ++i) {
        if (gTransforms.entries[i].used && XgHandle_Equal(gTransforms.entries[i].window, window)) {
            return &gTransforms.entries[i];
        }
    }
    return nullptr;
}

/* 取整到 step 分之一（半值远离零：floor(x*step + 0.5)/step） */
double roundToStep(double value, double step) {
    return std::floor(value * step + 0.5) / step;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 变换绑定（私有）
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_HiDpiBind(XgHandle window, const XgDeviceTransform* transform) {
    if (XgHandle_IsNull(window) || transform == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!(transform->scale > 0.0f)) {
        return XG_BAD_PARAM;
    }
    TransformEntry* entry = findEntry(window);
    if (entry == nullptr) {
        const XgStatus st = ensureCapacity(gTransforms.count + 1u);
        if (st != XG_OK) {
            return st;
        }
        entry = &gTransforms.entries[gTransforms.count];
        ++gTransforms.count;
        entry->used = true;
        entry->window = window;
    }
    entry->transform = *transform;
    entry->owner = XgThread_Current();
    return XG_OK;
}

void XgI_HiDpiUnbind(XgHandle window) {
    TransformEntry* entry = findEntry(window);
    if (entry != nullptr) {
        entry->used = false;
    }
}

XgStatus XgI_HiDpiLookup(XgHandle window, XgDeviceTransform* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const TransformEntry* entry = findEntry(window);
    if (entry == nullptr) {
        return XG_STALE_HANDLE;
    }
    const XgStatus affinity = XgThread_AssertAffinity(entry->owner);
    if (affinity != XG_OK) {
        return affinity;
    }
    *out = entry->transform;
    return XG_OK;
}

void XgI_HiDpiShutdown(void) {
    if (gTransforms.entries != nullptr) {
        XgMem_Free(gTransforms.entries);
    }
    gTransforms.entries = nullptr;
    gTransforms.capacity = 0u;
    gTransforms.count = 0u;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 公共 API
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgHiDpi_Bind(XgHandle window, const XgDeviceTransform* transform) {
    /* **薄转发**：层内 `XgI_HiDpiBind`（本文件上方）已含完整语义
     *   （窗口空/变换空/scale <= 0 ⇒ XG_BAD_PARAM；否则登记或覆盖该窗口的
     *   变换绑定项）⇒ 此处**不复制逻辑**、不改语义。 */
    return XgI_HiDpiBind(window, transform);
}

XgStatus XgHiDpi_AskScaleFactor(XgHandle window, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDeviceTransform transform;
    const XgStatus st = XgI_HiDpiLookup(window, &transform);
    if (st != XG_OK) {
        return st;
    }
    *out = transform.scale;
    return XG_OK;
}

XgStatus XgHiDpi_AskPixelRatio(XgHandle window, float* out) {
    return XgHiDpi_AskScaleFactor(window, out);
}

XgStatus XgHiDpi_AskTransform(XgHandle window, XgDeviceTransform* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    return XgI_HiDpiLookup(window, out);
}

XgStatus XgHiDpi_MapToPhysical(XgHandle window, float inX, float inY,
                                float* outX, float* outY) {
    if (outX == nullptr || outY == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDeviceTransform transform;
    const XgStatus st = XgI_HiDpiLookup(window, &transform);
    if (st != XG_OK) {
        return st;
    }
    const double scale = static_cast<double>(transform.scale);
    const double x = static_cast<double>(transform.originX) +
                     static_cast<double>(inX) * scale;
    const double y = static_cast<double>(transform.originY) +
                     static_cast<double>(inY) * scale;
    *outX = static_cast<float>(x);
    *outY = static_cast<float>(y);
    return XG_OK;
}

XgStatus XgHiDpi_MapToLogical(XgHandle window, float inX, float inY,
                               float* outX, float* outY) {
    if (outX == nullptr || outY == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDeviceTransform transform;
    const XgStatus st = XgI_HiDpiLookup(window, &transform);
    if (st != XG_OK) {
        return st;
    }
    const double scale = static_cast<double>(transform.scale);
    const double x = (static_cast<double>(inX) - static_cast<double>(transform.originX)) / scale;
    const double y = (static_cast<double>(inY) - static_cast<double>(transform.originY)) / scale;
    *outX = static_cast<float>(x);
    *outY = static_cast<float>(y);
    return XG_OK;
}

XgStatus XgHiDpi_RoundScale(float raw, uint32_t mode, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!(raw > 0.0f)) {
        return XG_BAD_PARAM;  /* 非正数与 NaN 一并拒绝 */
    }
    const double value = static_cast<double>(raw);
    double result = 0.0;
    switch (mode) {
    case XG_HIDI_ROUND_NONE:
        result = value;
        break;
    case XG_HIDI_ROUND_INTEGER:
        result = std::ceil(value);
        break;
    case XG_HIDI_ROUND_HALF:
        result = roundToStep(value, 2.0);
        break;
    case XG_HIDI_ROUND_QUARTER:
        result = roundToStep(value, 4.0);
        break;
    default:
        return XG_BAD_PARAM;
    }
    *out = static_cast<float>(result);
    return XG_OK;
}
