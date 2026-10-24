/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Ribbon.cpp
 *  模块:   component（可选高级控件库） / ribbon（Office 功能区机制实现）
 *  职责:   功能区树结构、命令状态绑定、溢出折叠计算与宿主绘制回调
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **定长池而非动态容器**：功能区实例是一个 POD 结构体（定长数组 +
 *      定长文本字段），用 `XgMem_Alloc` 一次分配、`memset` 初始化 ⇒ 无析构、
 *      无泄漏、无碎片，也让"限额"成为显式契约（超限返回 XG_OVERFLOW，而不是
 *      悄悄扩容把内存吃光）。这与 12 篇 §3 的四类限额闸门同源。
 *      全局池 + 索引引用：分组与条目放在两个全局定长池里，标签页与分组
 *      各自持有"下标数组"。因此"往某个标签页加分组"不会搬动别的分组 ⇒ 已
 *      下发给宿主的下标在新增后依然有效。
 *
 *      **溢出折叠是纯计算**：折叠与否只取决于"可用宽度 vs 各分组宽度之和"，
 *      与绘制、与宿主布局无关 ⇒ 机制可独立测试（见 tests/Unit/Component）。
 *      绘制只出几何骨架：标签条 + 分组块。文字由宿主经 L3 文本管线叠加
 *      ——Component 不自带字体与排版策略（26 篇 §0.1 的推论 1）。
 *
 *      **不引用任何层的 Internal 私有头**：只用 L0–L7 的公共头。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、core/thread、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/widget、
 *          component/internal/componentutil
 *  导出:   XgRibbon_*（见 Ribbon.h）
 *  不变量: 分组与条目的 id 在各自作用域内唯一；每个条目至多绑定一个命令 id；
 *          折叠集合与最近一次 Layout 的结果一致；可见分组数 + 折叠分组数
 *          等于活动标签页的分组数
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-24  rev3  E0 族失败契约清扫（w_e0_2a）：`XgRibbon_Create` 失败路径
 *                       **不写出参**（局部建实例 → 成功才一次性交出）；规则出处：
 *                       01 篇 §6 与 AGENTS §3.2（E0 通则）
 *============================================================================*/
#include "Component/Ribbon/Ribbon.h"

#include <string.h>

#include "Component/Internal/ComponentUtil.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"

/* ── 内部数据结构（全部 POD；实例一次性分配） ─────────────────────────── */

/// 绘制用画刷槽位数（标签条 / 分组块 / 分组高亮）。
constexpr int32_t kBrushSlotCount = 3;

/// 条目（一个可绑定命令的最小单元）。
struct RibbonItem {
    char             id[XG_RIBBON_ID_MAX];        ///< 条目 id
    char             label[XG_RIBBON_LABEL_MAX];  ///< 条目文案
    char             commandId[XG_RIBBON_ID_MAX]; ///< 绑定的命令 id（空串 ⇒ 无绑定）
    XgRibbonItemKind kind;                        ///< 条目种类
    bool             enabled;                     ///< 是否可用
    bool             checked;                     ///< 是否勾选
    bool             visible;                     ///< 是否可见
};

/// 分组（若干条目的容器；Office 里的"组"）。
struct RibbonGroup {
    char    id[XG_RIBBON_ID_MAX];       ///< 分组 id
    char    label[XG_RIBBON_LABEL_MAX]; ///< 分组文案
    int32_t itemIndex[XG_RIBBON_MAX_ITEMS_PER_GROUP]; ///< 所属条目在条目池中的下标
    int32_t itemCount;                  ///< 条目数
    float   width;                      ///< 展示宽度（<= 0 ⇒ 按条目数估算）
};

/// 标签页（若干分组的容器）。
struct RibbonTab {
    char    id[XG_RIBBON_ID_MAX];       ///< 标签页 id
    char    label[XG_RIBBON_LABEL_MAX]; ///< 标签页文案
    int32_t groupIndex[XG_RIBBON_MAX_GROUPS_PER_TAB]; ///< 所属分组在分组池中的下标
    int32_t groupCount;                 ///< 分组数
};

/// 功能区实例（不透明类型的真实定义；POD ⇒ 可 memset 初始化）。
struct XgRibbon {
    XgThreadId owner;                                  ///< 亲和线程
    RibbonTab  tabs[XG_RIBBON_MAX_TABS];                ///< 标签页池
    int32_t    tabCount;                               ///< 标签页数
    int32_t    activeTab;                              ///< 活动标签页下标（-1 ⇒ 无）
    RibbonGroup groups[XG_RIBBON_MAX_GROUPS];          ///< 分组池
    int32_t    groupCount;                             ///< 分组数
    RibbonItem items[XG_RIBBON_MAX_ITEMS];             ///< 条目池
    int32_t    itemCount;                              ///< 条目数
    int32_t    overflow[XG_RIBBON_MAX_GROUPS];         ///< 折叠分组在分组池中的下标
    int32_t    overflowCount;                          ///< 折叠分组数
    XgRibbonCommandFn handler;                         ///< 命令回调
    void*      handlerUser;                            ///< 命令回调用户数据（借用）
    XgWidget   host;                                   ///< 宿主控件（未挂载 ⇒ XG_HANDLE_NULL）
    XgArena*   brushArena;                             ///< 画刷 Arena
    XgBrush*   brush[kBrushSlotCount];                 ///< 画刷
};

namespace {

/* ── 绘制参数 ─────────────────────────────────────────────────────────── */

/// 画刷 Arena 配额（字节）。⚠ 配额必须 >= Arena 首块大小（64 KiB）。
constexpr size_t kBrushArenaCapacity = 65536u;

/// 标签条高度（逻辑像素）。
constexpr float kTabStripHeight = 24.0f;

/// 分组之间的间隔（逻辑像素）。
constexpr float kGroupGap = 4.0f;

/* ── 查找helper ───────────────────────────────────────────────────────── */

/// 查标签页下标（未找到返回 -1）。
int32_t findTab(const XgRibbon* ribbon, const char* tabId) {
    if (ribbon == nullptr || tabId == nullptr) {
        return -1;
    }
    for (int32_t i = 0; i < ribbon->tabCount; ++i) {
        if (xgcomp::TextEquals(ribbon->tabs[i].id, tabId)) {
            return i;
        }
    }
    return -1;
}

/// 查分组下标（未找到返回 -1）。
int32_t findGroup(const XgRibbon* ribbon, const char* groupId) {
    if (ribbon == nullptr || groupId == nullptr) {
        return -1;
    }
    for (int32_t i = 0; i < ribbon->groupCount; ++i) {
        if (xgcomp::TextEquals(ribbon->groups[i].id, groupId)) {
            return i;
        }
    }
    return -1;
}

/// 查条目下标（未找到返回 -1）。
int32_t findItem(const XgRibbon* ribbon, const char* itemId) {
    if (ribbon == nullptr || itemId == nullptr) {
        return -1;
    }
    for (int32_t i = 0; i < ribbon->itemCount; ++i) {
        if (xgcomp::TextEquals(ribbon->items[i].id, itemId)) {
            return i;
        }
    }
    return -1;
}

/// 分组的展示宽度（未显式设宽度 ⇒ 按条目数估算）。
float groupWidth(const RibbonGroup* group) {
    if (group == nullptr) {
        return 0.0f;
    }
    if (group->width > 0.0f) {
        return group->width;
    }
    const float count = static_cast<float>(group->itemCount);
    return count * XG_RIBBON_DEFAULT_GROUP_ITEM_WIDTH;
}

/// 校验并取实例（线程亲和 + 空指针）。
XgStatus checkRibbon(const XgRibbon* ribbon) {
    if (ribbon == nullptr) {
        return XG_BAD_PARAM;
    }
    return xgcomp::CheckAffinity(ribbon->owner);
}

/* ── 绘制辅助 ─────────────────────────────────────────────────────────── */

/// 取（必要时创建）某槽位的实色画刷。
XgStatus brushFor(XgRibbon* ribbon, int32_t slot, uint8_t r, uint8_t g, uint8_t b,
                  const XgBrush** out) {
    if (ribbon == nullptr || out == nullptr || slot < 0 || slot >= kBrushSlotCount) {
        return XG_BAD_PARAM;
    }
    if (ribbon->brushArena == nullptr) {
        XgStatus st = XgArena_Create(kBrushArenaCapacity, &ribbon->brushArena);
        if (st != XG_OK) {
            return st;
        }
    }
    if (ribbon->brush[slot] == nullptr) {
        const XgColor color = XgColor_FromRgba(r, g, b, 255);
        XgBrush* brush = nullptr;
        XgStatus st = XgBrush_CreateSolid(ribbon->brushArena, &color, &brush);
        if (st != XG_OK) {
            return st;
        }
        ribbon->brush[slot] = brush;
    }
    *out = ribbon->brush[slot];
    return XG_OK;
}

/// 逻辑像素矩形 → 设备像素矩形（按缩放折算；边界取整）。
XgRectI toDeviceRect(const XgRectF& local, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    const float x0 = static_cast<float>(static_cast<int32_t>(local.origin.x * s));
    const float y0 = static_cast<float>(static_cast<int32_t>(local.origin.y * s));
    const float x1 = static_cast<float>(
        static_cast<int32_t>((local.origin.x + local.size.width) * s));
    const float y1 = static_cast<float>(
        static_cast<int32_t>((local.origin.y + local.size.height) * s));
    return XgRectI_Make(static_cast<int32_t>(x0), static_cast<int32_t>(y0),
                         static_cast<int32_t>(x1 - x0), static_cast<int32_t>(y1 - y0));
}

/// 发射一条填充矩形命令（设备空间）。
XgStatus emitFillRect(XgPaintCtx* ctx, const XgRectF& local, const XgBrush* brush) {
    if (ctx == nullptr || ctx->cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect = toDeviceRect(local, ctx->scale);
    cmd.payload.fillRect.brush = brush;
    return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
}

/// 功能区绘制回调（挂在宿主控件上；user = 功能区实例）。
XgStatus ribbonPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    XgRibbon* ribbon = static_cast<XgRibbon*>(user);
    if (ribbon == nullptr || ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = xgcomp::CheckAffinity(ribbon->owner);
    if (st != XG_OK) {
        return st;
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;  /* 无命令接收器：无可提交的内容（不是错误） */
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f
        || bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }
    const XgBrush* stripBrush = nullptr;
    st = brushFor(ribbon, 0, 0xE6, 0xE6, 0xE6, &stripBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* groupBrush = nullptr;
    st = brushFor(ribbon, 1, 0xFA, 0xFA, 0xFA, &groupBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* activeBrush = nullptr;
    st = brushFor(ribbon, 2, 0xCF, 0xE4, 0xF6, &activeBrush);
    if (st != XG_OK) {
        return st;
    }

    XgRectF strip;
    strip.origin.x = 0.0f;
    strip.origin.y = 0.0f;
    strip.size.width = bounds.size.width;
    strip.size.height = kTabStripHeight;
    st = emitFillRect(ctx, strip, stripBrush);
    if (st != XG_OK) {
        return st;
    }

    if (ribbon->activeTab < 0 || ribbon->activeTab >= ribbon->tabCount) {
        return XG_OK;  /* 无活动标签页：没有分组可画 */
    }
    const RibbonTab& tab = ribbon->tabs[ribbon->activeTab];
    const float bodyHeight = bounds.size.height - kTabStripHeight;
    if (bodyHeight <= 0.0f) {
        return XG_OK;
    }
    float x = 0.0f;
    for (int32_t i = 0; i < tab.groupCount; ++i) {
        const int32_t gi = tab.groupIndex[i];
        if (gi < 0 || gi >= ribbon->groupCount) {
            continue;
        }
        const RibbonGroup& group = ribbon->groups[gi];
        const float groupW = groupWidth(&group);
        XgRectF box;
        box.origin.x = x;
        box.origin.y = kTabStripHeight;
        box.size.width = groupW;
        box.size.height = bodyHeight;
        st = emitFillRect(ctx, box, groupBrush);
        if (st != XG_OK) {
            return st;
        }
        /* 活动分组用高亮色（机制层只区分"当前分组"，不解释其业务含义） */
        if (i == 0) {
            XgRectF highlight = box;
            highlight.size.height = 2.0f;
            st = emitFillRect(ctx, highlight, activeBrush);
            if (st != XG_OK) {
                return st;
            }
        }
        x += groupW + kGroupGap;
    }
    return XG_OK;
}

}  // namespace

extern "C" {

/* ── 生命周期 ─────────────────────────────────────────────────────────── */

XgStatus XgRibbon_Create(XgRibbon** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（E0 档；Ribbon.h 明写「失败时不写」）：实例只在**成功
     *   之后**一次性交出 ⇒ 调用方在失败时拿到的仍是自己的原值，不会读到"被悄悄
     *   清成 nullptr"的半写状态（旧句柄也被吞掉 ⇒ 泄漏）。 */
    void* memory = nullptr;
    XgStatus st = XgMem_Alloc(sizeof(XgRibbon), &memory);
    if (st != XG_OK) {
        return st;
    }
    XgRibbon* ribbon = static_cast<XgRibbon*>(memory);
    memset(ribbon, 0, sizeof(*ribbon));
    ribbon->owner = XgThread_Current();
    ribbon->activeTab = -1;
    ribbon->host = XG_HANDLE_NULL;
    *out = ribbon;  /* 成功才交出（失败路径一律不写） */
    return XG_OK;
}

void XgRibbon_Destroy(XgRibbon* ribbon) {
    if (ribbon == nullptr) {
        return;
    }
    XgArena_Destroy(ribbon->brushArena);
    XgMem_Free(ribbon);
}

/* ── 树结构 ───────────────────────────────────────────────────────────── */

XgStatus XgRibbon_AddTab(XgRibbon* ribbon, const char* tabId, const char* label) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(tabId)) {
        return XG_BAD_PARAM;
    }
    if (findTab(ribbon, tabId) >= 0) {
        return XG_ALREADY_EXISTS;
    }
    if (ribbon->tabCount >= XG_RIBBON_MAX_TABS) {
        return XG_OVERFLOW;
    }
    const char* text = xgcomp::IsText(label) ? label : tabId;
    RibbonTab& tab = ribbon->tabs[ribbon->tabCount];
    memset(&tab, 0, sizeof(tab));
    st = xgcomp::CopyText(tabId, tab.id, sizeof(tab.id));
    if (st != XG_OK) {
        return st;
    }
    st = xgcomp::CopyText(text, tab.label, sizeof(tab.label));
    if (st != XG_OK) {
        return st;
    }
    ++ribbon->tabCount;
    if (ribbon->activeTab < 0) {
        ribbon->activeTab = ribbon->tabCount - 1;
    }
    return XG_OK;
}

XgStatus XgRibbon_AddGroup(XgRibbon* ribbon, const char* tabId, const char* groupId,
                            const char* label) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(tabId) || !xgcomp::IsText(groupId)) {
        return XG_BAD_PARAM;
    }
    const int32_t ti = findTab(ribbon, tabId);
    if (ti < 0) {
        return XG_NOT_FOUND;
    }
    if (findGroup(ribbon, groupId) >= 0) {
        return XG_ALREADY_EXISTS;
    }
    RibbonTab& tab = ribbon->tabs[ti];
    if (tab.groupCount >= XG_RIBBON_MAX_GROUPS_PER_TAB) {
        return XG_OVERFLOW;
    }
    if (ribbon->groupCount >= XG_RIBBON_MAX_GROUPS) {
        return XG_OVERFLOW;
    }
    const char* text = xgcomp::IsText(label) ? label : groupId;
    const int32_t gi = ribbon->groupCount;
    RibbonGroup& group = ribbon->groups[gi];
    memset(&group, 0, sizeof(group));
    st = xgcomp::CopyText(groupId, group.id, sizeof(group.id));
    if (st != XG_OK) {
        return st;
    }
    st = xgcomp::CopyText(text, group.label, sizeof(group.label));
    if (st != XG_OK) {
        return st;
    }
    tab.groupIndex[tab.groupCount] = gi;
    ++tab.groupCount;
    ++ribbon->groupCount;
    return XG_OK;
}

XgStatus XgRibbon_AddItem(XgRibbon* ribbon, const char* groupId, const char* itemId,
                           const char* label, XgRibbonItemKind kind, const char* commandId) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(groupId) || !xgcomp::IsText(itemId)) {
        return XG_BAD_PARAM;
    }
    if (kind != XG_RIBBON_ITEM_BUTTON && kind != XG_RIBBON_ITEM_TOGGLE
        && kind != XG_RIBBON_ITEM_SEPARATOR) {
        return XG_BAD_PARAM;
    }
    const int32_t gi = findGroup(ribbon, groupId);
    if (gi < 0) {
        return XG_NOT_FOUND;
    }
    if (findItem(ribbon, itemId) >= 0) {
        return XG_ALREADY_EXISTS;
    }
    if (kind == XG_RIBBON_ITEM_SEPARATOR) {
        if (xgcomp::IsText(commandId)) {
            return XG_BAD_PARAM;  /* 分隔线不绑命令 */
        }
    } else if (!xgcomp::IsText(commandId)) {
        return XG_BAD_PARAM;  /* 按钮/开关必须绑命令 */
    }
    RibbonGroup& group = ribbon->groups[gi];
    if (group.itemCount >= XG_RIBBON_MAX_ITEMS_PER_GROUP) {
        return XG_OVERFLOW;
    }
    if (ribbon->itemCount >= XG_RIBBON_MAX_ITEMS) {
        return XG_OVERFLOW;
    }
    const char* text = xgcomp::IsText(label) ? label : itemId;
    const int32_t ii = ribbon->itemCount;
    RibbonItem& item = ribbon->items[ii];
    memset(&item, 0, sizeof(item));
    st = xgcomp::CopyText(itemId, item.id, sizeof(item.id));
    if (st != XG_OK) {
        return st;
    }
    st = xgcomp::CopyText(text, item.label, sizeof(item.label));
    if (st != XG_OK) {
        return st;
    }
    if (xgcomp::IsText(commandId)) {
        st = xgcomp::CopyText(commandId, item.commandId, sizeof(item.commandId));
        if (st != XG_OK) {
            return st;
        }
    }
    item.kind = kind;
    item.enabled = true;
    item.checked = false;
    item.visible = true;
    group.itemIndex[group.itemCount] = ii;
    ++group.itemCount;
    ++ribbon->itemCount;
    return XG_OK;
}

/* ── 活动标签页 ───────────────────────────────────────────────────────── */

XgStatus XgRibbon_SetActiveTab(XgRibbon* ribbon, const char* tabId) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(tabId)) {
        return XG_BAD_PARAM;
    }
    const int32_t ti = findTab(ribbon, tabId);
    if (ti < 0) {
        return XG_NOT_FOUND;
    }
    ribbon->activeTab = ti;
    ribbon->overflowCount = 0;  /* 活动标签页变了 ⇒ 旧的折叠结果作废 */
    return XG_OK;
}

XgStatus XgRibbon_AskActiveTab(XgRibbon* ribbon, char* buf, size_t cap) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (buf == nullptr || cap == 0) {
        return XG_BAD_PARAM;
    }
    if (ribbon->activeTab < 0 || ribbon->activeTab >= ribbon->tabCount) {
        return XG_NOT_FOUND;
    }
    if (cap < XG_RIBBON_ID_MAX) {
        return XG_RANGE;
    }
    memcpy(buf, ribbon->tabs[ribbon->activeTab].id, XG_RIBBON_ID_MAX);
    return XG_OK;
}

/* ── 命令状态绑定 ─────────────────────────────────────────────────────── */

XgStatus XgRibbon_SetCommandEnabled(XgRibbon* ribbon, const char* commandId, bool enabled) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(commandId)) {
        return XG_BAD_PARAM;
    }
    bool found = false;
    for (int32_t i = 0; i < ribbon->itemCount; ++i) {
        RibbonItem& item = ribbon->items[i];
        if (xgcomp::TextEquals(item.commandId, commandId) && item.commandId[0] != '\0') {
            item.enabled = enabled;
            found = true;
        }
    }
    return found ? XG_OK : XG_NOT_FOUND;
}

XgStatus XgRibbon_SetCommandChecked(XgRibbon* ribbon, const char* commandId, bool checked) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(commandId)) {
        return XG_BAD_PARAM;
    }
    bool found = false;
    bool toggleFound = false;
    for (int32_t i = 0; i < ribbon->itemCount; ++i) {
        RibbonItem& item = ribbon->items[i];
        if (!xgcomp::TextEquals(item.commandId, commandId) || item.commandId[0] == '\0') {
            continue;
        }
        found = true;
        if (item.kind == XG_RIBBON_ITEM_TOGGLE) {
            item.checked = checked;
            toggleFound = true;
        }
    }
    if (!found) {
        return XG_NOT_FOUND;
    }
    if (!toggleFound) {
        return XG_BAD_PARAM;  /* 该命令只绑定了按钮 ⇒ 无勾选语义 */
    }
    return XG_OK;
}

XgStatus XgRibbon_AskItemState(XgRibbon* ribbon, const char* itemId, XgRibbonItemState* out) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(itemId) || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t ii = findItem(ribbon, itemId);
    if (ii < 0) {
        return XG_NOT_FOUND;
    }
    const RibbonItem& item = ribbon->items[ii];
    memset(out, 0, sizeof(*out));
    out->kind = item.kind;
    out->enabled = item.enabled;
    out->checked = item.checked;
    out->visible = item.visible;
    memcpy(out->commandId, item.commandId, sizeof(out->commandId));
    return XG_OK;
}

XgStatus XgRibbon_SetItemVisible(XgRibbon* ribbon, const char* itemId, bool visible) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(itemId)) {
        return XG_BAD_PARAM;
    }
    const int32_t ii = findItem(ribbon, itemId);
    if (ii < 0) {
        return XG_NOT_FOUND;
    }
    ribbon->items[ii].visible = visible;
    return XG_OK;
}

/* ── 触发 ─────────────────────────────────────────────────────────────── */

XgStatus XgRibbon_SetCommandHandler(XgRibbon* ribbon, XgRibbonCommandFn fn, void* user) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    ribbon->handler = fn;
    ribbon->handlerUser = user;
    return XG_OK;
}

XgStatus XgRibbon_Trigger(XgRibbon* ribbon, const char* itemId) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(itemId)) {
        return XG_BAD_PARAM;
    }
    const int32_t ii = findItem(ribbon, itemId);
    if (ii < 0) {
        return XG_NOT_FOUND;
    }
    const RibbonItem& item = ribbon->items[ii];
    if (item.kind == XG_RIBBON_ITEM_SEPARATOR) {
        return XG_BAD_PARAM;
    }
    if (!item.enabled) {
        return XG_BUSY;
    }
    if (ribbon->handler == nullptr) {
        return XG_NOT_IMPLEMENTED;
    }
    return ribbon->handler(item.commandId, item.id, ribbon->handlerUser);
}

/* ── 规模与折叠 ───────────────────────────────────────────────────────── */

XgStatus XgRibbon_AskCounts(XgRibbon* ribbon, XgRibbonCounts* out) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->tabCount = ribbon->tabCount;
    out->groupCount = ribbon->groupCount;
    out->itemCount = ribbon->itemCount;
    return XG_OK;
}

XgStatus XgRibbon_SetGroupWidth(XgRibbon* ribbon, const char* groupId, float width) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(groupId)) {
        return XG_BAD_PARAM;
    }
    if (!(width > 0.0f)) {
        return XG_RANGE;
    }
    const int32_t gi = findGroup(ribbon, groupId);
    if (gi < 0) {
        return XG_NOT_FOUND;
    }
    ribbon->groups[gi].width = width;
    return XG_OK;
}

XgStatus XgRibbon_Layout(XgRibbon* ribbon, float availableWidth, XgRibbonLayout* out) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!(availableWidth > 0.0f)) {
        return XG_RANGE;
    }
    if (ribbon->activeTab < 0 || ribbon->activeTab >= ribbon->tabCount) {
        return XG_NOT_FOUND;
    }
    const RibbonTab& tab = ribbon->tabs[ribbon->activeTab];
    ribbon->overflowCount = 0;
    float used = 0.0f;
    float overflowWidth = 0.0f;
    int32_t visible = 0;
    bool folding = false;
    for (int32_t i = 0; i < tab.groupCount; ++i) {
        const int32_t gi = tab.groupIndex[i];
        const float w = groupWidth(&ribbon->groups[gi]);
        if (!folding && (used + w) <= availableWidth) {
            used += w;
            ++visible;
        } else {
            folding = true;
            overflowWidth += w;
            if (ribbon->overflowCount < XG_RIBBON_MAX_GROUPS) {
                ribbon->overflow[ribbon->overflowCount] = gi;
                ++ribbon->overflowCount;
            }
        }
    }
    out->visibleGroupCount = visible;
    out->overflowGroupCount = ribbon->overflowCount;
    out->contentWidth = used;
    out->overflowWidth = overflowWidth;
    return XG_OK;
}

XgStatus XgRibbon_AskOverflowGroups(XgRibbon* ribbon, char* buf, int32_t cap, int32_t* count) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    if (cap < ribbon->overflowCount) {
        *count = ribbon->overflowCount;
        return XG_OVERFLOW;
    }
    for (int32_t i = 0; i < ribbon->overflowCount; ++i) {
        if (buf != nullptr) {
            memcpy(buf + static_cast<size_t>(i) * XG_RIBBON_ID_MAX,
                   ribbon->groups[ribbon->overflow[i]].id, XG_RIBBON_ID_MAX);
        }
    }
    *count = ribbon->overflowCount;
    return XG_OK;
}

/* ── 宿主控件挂载 ─────────────────────────────────────────────────────── */

XgStatus XgRibbon_Attach(XgRibbon* ribbon, XgWidget host) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (host == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (ribbon->host != XG_HANDLE_NULL) {
        return XG_BUSY;  /* 已挂到别的宿主 */
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    st = XgWidget_AskKind(host, &kind);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_SetPaintHandler(host, &ribbonPaint, ribbon);
    if (st != XG_OK) {
        return st;
    }
    ribbon->host = host;
    return XG_OK;
}

XgStatus XgRibbon_Detach(XgRibbon* ribbon) {
    XgStatus st = checkRibbon(ribbon);
    if (st != XG_OK) {
        return st;
    }
    if (ribbon->host == XG_HANDLE_NULL) {
        return XG_OK;  /* 未挂载：幂等 */
    }
    XgWidget host = ribbon->host;
    ribbon->host = XG_HANDLE_NULL;
    return XgWidget_SetPaintHandler(host, nullptr, nullptr);
}

}  // extern "C"
