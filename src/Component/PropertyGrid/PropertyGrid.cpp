/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PropertyGrid.cpp
 *  模块:   component（可选高级控件库） / propertygrid（属性表机制实现）
 *  职责:   属性模型：分类、动态值、描述、只读裁决与名称过滤
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **定长池而非动态容器**：实例是 POD 结构体（定长数组 + 定长文本字段），
 *      一次 `XgMem_Alloc` 分配、`memset` 初始化 ⇒ 无析构、无泄漏、无碎片；
 *      容量上限是显式契约（超限返回 XG_OVERFLOW，不静默扩容）。
 *
 *      **只读是"写入门"而不是"读的时候判断"**：只读属性在 `SetValue` 入口被
 *      拒绝 ⇒ 任何写入路径都绕不过它（属性表只有这一个写入口）。
 *      值类型是"声明即约束"：属性在加入时就声明了值类型；写入时类型不符
 *      一律拒绝并保持原值 ⇒ 不会出现"上一轮是整数、这轮变浮点"的漂移。
 *
 *      **过滤是纯查询**：不改动属性表内容，只影响列举结果。
 *      不引用任何层的 Internal 私有头：只用 L0–L7 的公共头。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、core/thread、draw/brush、draw/color、
 *          draw/rect、render/paintcmd、render/paintsink、widget/widget、
 *          component/internal/componentutil
 *  导出:   XgPropertyGrid_*（见 PropertyGrid.h）
 *  不变量: 属性名与分类名各自全局唯一；属性的值类型恒等于其声明类型；
 *          只读属性的值恒不被写入口改写
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-24  rev3  E0 族失败契约清扫（w_e0_2a）：`XgPropertyGrid_Create` 失败
 *                       路径**不写出参**（局部建实例 → 成功才一次性交出）；规则出处：
 *                       01 篇 §6 与 AGENTS §3.2（E0 通则）
 *============================================================================*/
#include "Component/PropertyGrid/PropertyGrid.h"

#include <string.h>

#include "Component/Internal/ComponentUtil.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"

/// 绘制用画刷槽位数（背景 / 分类块 / 行块 / 只读行块）。
constexpr int32_t kBrushSlotCount = 4;

/// 画刷 Arena 配额（字节）。
constexpr size_t kBrushArenaCapacity = 65536u;

/// 属性行高（逻辑像素）。
constexpr float kRowHeight = 18.0f;

/// 分类块高（逻辑像素）。
constexpr float kCategoryHeight = 20.0f;

/// 分类（属性的归类容器）。
struct PropertyCategory {
    char id[XG_PROPERTY_GRID_CATEGORY_MAX];  ///< 分类名
    char label[XG_PROPERTY_GRID_CATEGORY_MAX]; ///< 分类显示名
};

/// 属性条目（名字 + 分类 + 描述 + 只读 + 值）。
struct PropertyEntry {
    char             name[XG_PROPERTY_GRID_NAME_MAX];               ///< 属性名
    char             category[XG_PROPERTY_GRID_CATEGORY_MAX];       ///< 所属分类名
    char             description[XG_PROPERTY_GRID_DESCRIPTION_MAX]; ///< 描述
    bool             readOnly;                                     ///< 是否只读
    XgPropertyValue value;                                        ///< 当前值
    XgPropertyValueType type;                                      ///< 声明类型
};

/// 属性表实例（不透明类型的真实定义；POD ⇒ 可 memset 初始化）。
struct XgPropertyGrid {
    XgThreadId owner;                                            ///< 亲和线程
    PropertyCategory categories[XG_PROPERTY_GRID_MAX_CATEGORIES]; ///< 分类池
    int32_t categoryCount;                                      ///< 分类数
    PropertyEntry properties[XG_PROPERTY_GRID_MAX_PROPERTIES];    ///< 属性池
    int32_t propertyCount;                                      ///< 属性数
    XgWidget host;                                              ///< 宿主控件
    XgArena* brushArena;                                        ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount];                            ///< 画刷
};

namespace {

/* ── 查找helper ───────────────────────────────────────────────────────── */

/// 查分类下标（未找到返回 -1）。
int32_t findCategory(const XgPropertyGrid* grid, const char* category) {
    if (grid == nullptr || category == nullptr) {
        return -1;
    }
    for (int32_t i = 0; i < grid->categoryCount; ++i) {
        if (xgcomp::TextEquals(grid->categories[i].id, category)) {
            return i;
        }
    }
    return -1;
}

/// 查属性下标（未找到返回 -1）。
int32_t findProperty(const XgPropertyGrid* grid, const char* name) {
    if (grid == nullptr || name == nullptr) {
        return -1;
    }
    for (int32_t i = 0; i < grid->propertyCount; ++i) {
        if (xgcomp::TextEquals(grid->properties[i].name, name)) {
            return i;
        }
    }
    return -1;
}

/// 字符转小写（ASCII；过滤的大小写不敏感语义）。
char lowerAscii(char c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

/// 子串包含（大小写不敏感）。
bool containsIgnoreCase(const char* haystack, const char* needle) {
    if (haystack == nullptr || needle == nullptr) {
        return false;
    }
    if (needle[0] == '\0') {
        return true;
    }
    const size_t nlen = strlen(needle);
    const size_t hlen = strlen(haystack);
    if (nlen > hlen) {
        return false;
    }
    for (size_t i = 0; i + nlen <= hlen; ++i) {
        size_t j = 0;
        while (j < nlen && lowerAscii(haystack[i + j]) == lowerAscii(needle[j])) {
            ++j;
        }
        if (j == nlen) {
            return true;
        }
    }
    return false;
}

/// 校验并取实例（线程亲和 + 空指针）。
XgStatus checkGrid(const XgPropertyGrid* grid) {
    if (grid == nullptr) {
        return XG_BAD_PARAM;
    }
    return xgcomp::CheckAffinity(grid->owner);
}

/// 类型是否合法。
bool isValidType(XgPropertyValueType type) {
    return type == XG_PROPERTY_VALUE_BOOL || type == XG_PROPERTY_VALUE_INT
           || type == XG_PROPERTY_VALUE_DOUBLE || type == XG_PROPERTY_VALUE_TEXT;
}

/* ── 绘制辅助 ─────────────────────────────────────────────────────────── */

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

/// 取（必要时创建）某槽位的实色画刷。
XgStatus brushFor(XgPropertyGrid* grid, int32_t slot, uint8_t r, uint8_t g, uint8_t b,
                  const XgBrush** out) {
    if (grid == nullptr || out == nullptr || slot < 0 || slot >= kBrushSlotCount) {
        return XG_BAD_PARAM;
    }
    if (grid->brushArena == nullptr) {
        XgStatus st = XgArena_Create(kBrushArenaCapacity, &grid->brushArena);
        if (st != XG_OK) {
            return st;
        }
    }
    if (grid->brush[slot] == nullptr) {
        const XgColor color = XgColor_FromRgba(r, g, b, 255);
        XgBrush* brush = nullptr;
        XgStatus st = XgBrush_CreateSolid(grid->brushArena, &color, &brush);
        if (st != XG_OK) {
            return st;
        }
        grid->brush[slot] = brush;
    }
    *out = grid->brush[slot];
    return XG_OK;
}

/// 属性表绘制回调（user = 属性表实例）。
XgStatus gridPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    XgPropertyGrid* grid = static_cast<XgPropertyGrid*>(user);
    if (grid == nullptr || ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    XgStatus st = xgcomp::CheckAffinity(grid->owner);
    if (st != XG_OK) {
        return st;
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f
        || bounds.size.height <= 0.0f) {
        return XG_OK;
    }
    const XgBrush* background = nullptr;
    st = brushFor(grid, 0, 0xFF, 0xFF, 0xFF, &background);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* categoryBrush = nullptr;
    st = brushFor(grid, 1, 0xE8, 0xE8, 0xE8, &categoryBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* rowBrush = nullptr;
    st = brushFor(grid, 2, 0xF6, 0xF6, 0xF6, &rowBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* readOnlyBrush = nullptr;
    st = brushFor(grid, 3, 0xEC, 0xEC, 0xF4, &readOnlyBrush);
    if (st != XG_OK) {
        return st;
    }

    XgRectF bg;
    bg.origin.x = 0.0f;
    bg.origin.y = 0.0f;
    bg.size.width = bounds.size.width;
    bg.size.height = bounds.size.height;
    st = emitFillRect(ctx, bg, background);
    if (st != XG_OK) {
        return st;
    }

    float y = 0.0f;
    for (int32_t c = 0; c < grid->categoryCount; ++c) {
        if (y >= bounds.size.height) {
            break;
        }
        XgRectF category;
        category.origin.x = 0.0f;
        category.origin.y = y;
        category.size.width = bounds.size.width;
        category.size.height = kCategoryHeight;
        st = emitFillRect(ctx, category, categoryBrush);
        if (st != XG_OK) {
            return st;
        }
        y += kCategoryHeight;
        for (int32_t i = 0; i < grid->propertyCount; ++i) {
            const PropertyEntry& entry = grid->properties[i];
            if (!xgcomp::TextEquals(entry.category, grid->categories[c].id)) {
                continue;
            }
            if (y >= bounds.size.height) {
                break;
            }
            XgRectF row;
            row.origin.x = 0.0f;
            row.origin.y = y;
            row.size.width = bounds.size.width;
            row.size.height = kRowHeight;
            st = emitFillRect(ctx, row, entry.readOnly ? readOnlyBrush : rowBrush);
            if (st != XG_OK) {
                return st;
            }
            y += kRowHeight;
        }
    }
    return XG_OK;
}

}  // namespace

extern "C" {

/* ── 生命周期 ─────────────────────────────────────────────────────────── */

XgStatus XgPropertyGrid_Create(XgPropertyGrid** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（E0 档；PropertyGrid.h 明写「失败时不写」）：实例只在
     *   **成功之后**一次性交出 ⇒ 调用方在失败时拿到的仍是自己的原值。 */
    void* memory = nullptr;
    XgStatus st = XgMem_Alloc(sizeof(XgPropertyGrid), &memory);
    if (st != XG_OK) {
        return st;
    }
    XgPropertyGrid* grid = static_cast<XgPropertyGrid*>(memory);
    memset(grid, 0, sizeof(*grid));
    grid->owner = XgThread_Current();
    grid->host = XG_HANDLE_NULL;
    *out = grid;  /* 成功才交出（失败路径一律不写） */
    return XG_OK;
}

void XgPropertyGrid_Destroy(XgPropertyGrid* grid) {
    if (grid == nullptr) {
        return;
    }
    XgArena_Destroy(grid->brushArena);
    XgMem_Free(grid);
}

/* ── 分类与属性 ───────────────────────────────────────────────────────── */

XgStatus XgPropertyGrid_AddCategory(XgPropertyGrid* grid, const char* category,
                                     const char* label) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(category)) {
        return XG_BAD_PARAM;
    }
    if (findCategory(grid, category) >= 0) {
        return XG_ALREADY_EXISTS;
    }
    if (grid->categoryCount >= XG_PROPERTY_GRID_MAX_CATEGORIES) {
        return XG_OVERFLOW;
    }
    const char* text = xgcomp::IsText(label) ? label : category;
    PropertyCategory& entry = grid->categories[grid->categoryCount];
    memset(&entry, 0, sizeof(entry));
    st = xgcomp::CopyText(category, entry.id, sizeof(entry.id));
    if (st != XG_OK) {
        return st;
    }
    st = xgcomp::CopyText(text, entry.label, sizeof(entry.label));
    if (st != XG_OK) {
        return st;
    }
    ++grid->categoryCount;
    return XG_OK;
}

XgStatus XgPropertyGrid_AddProperty(XgPropertyGrid* grid, const char* category,
                                     const char* name, const char* description,
                                     XgPropertyValueType type) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(category) || !xgcomp::IsText(name)) {
        return XG_BAD_PARAM;
    }
    if (!isValidType(type)) {
        return XG_BAD_PARAM;
    }
    if (findCategory(grid, category) < 0) {
        return XG_NOT_FOUND;
    }
    if (findProperty(grid, name) >= 0) {
        return XG_ALREADY_EXISTS;
    }
    if (grid->propertyCount >= XG_PROPERTY_GRID_MAX_PROPERTIES) {
        return XG_OVERFLOW;
    }
    PropertyEntry& entry = grid->properties[grid->propertyCount];
    memset(&entry, 0, sizeof(entry));
    st = xgcomp::CopyText(name, entry.name, sizeof(entry.name));
    if (st != XG_OK) {
        return st;
    }
    st = xgcomp::CopyText(category, entry.category, sizeof(entry.category));
    if (st != XG_OK) {
        return st;
    }
    if (xgcomp::IsText(description)) {
        st = xgcomp::CopyText(description, entry.description, sizeof(entry.description));
        if (st != XG_OK) {
            return st;
        }
    }
    entry.type = type;
    entry.value.type = type;
    ++grid->propertyCount;
    return XG_OK;
}

/* ── 值与描述 ─────────────────────────────────────────────────────────── */

XgStatus XgPropertyGrid_SetValue(XgPropertyGrid* grid, const char* name,
                                   const XgPropertyValue* value) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(name) || value == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t pi = findProperty(grid, name);
    if (pi < 0) {
        return XG_NOT_FOUND;
    }
    PropertyEntry& entry = grid->properties[pi];
    if (entry.readOnly) {
        return XG_READONLY;  /* 只读是写入门 ⇒ 绕不过去 */
    }
    if (value->type != entry.type) {
        return XG_BAD_PARAM;  /* 类型不符 ⇒ 保持原值 */
    }
    entry.value = *value;
    return XG_OK;
}

XgStatus XgPropertyGrid_AskValue(XgPropertyGrid* grid, const char* name,
                                  XgPropertyValue* out) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(name) || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t pi = findProperty(grid, name);
    if (pi < 0) {
        return XG_NOT_FOUND;
    }
    *out = grid->properties[pi].value;
    return XG_OK;
}

XgStatus XgPropertyGrid_AskProperty(XgPropertyGrid* grid, const char* name,
                                     XgPropertyInfo* out) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(name) || out == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t pi = findProperty(grid, name);
    if (pi < 0) {
        return XG_NOT_FOUND;
    }
    const PropertyEntry& entry = grid->properties[pi];
    memset(out, 0, sizeof(*out));
    memcpy(out->name, entry.name, sizeof(out->name));
    memcpy(out->category, entry.category, sizeof(out->category));
    memcpy(out->description, entry.description, sizeof(out->description));
    out->readOnly = entry.readOnly;
    out->value = entry.value;
    return XG_OK;
}

XgStatus XgPropertyGrid_SetReadOnly(XgPropertyGrid* grid, const char* name, bool readOnly) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(name)) {
        return XG_BAD_PARAM;
    }
    const int32_t pi = findProperty(grid, name);
    if (pi < 0) {
        return XG_NOT_FOUND;
    }
    grid->properties[pi].readOnly = readOnly;
    return XG_OK;
}

XgStatus XgPropertyGrid_SetDescription(XgPropertyGrid* grid, const char* name,
                                        const char* description) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(name)) {
        return XG_BAD_PARAM;
    }
    const int32_t pi = findProperty(grid, name);
    if (pi < 0) {
        return XG_NOT_FOUND;
    }
    const char* text = xgcomp::IsText(description) ? description : "";
    if (strlen(text) + 1 > sizeof(grid->properties[pi].description)) {
        return XG_RANGE;
    }
    memset(grid->properties[pi].description, 0, sizeof(grid->properties[pi].description));
    return xgcomp::CopyText(text, grid->properties[pi].description,
                            sizeof(grid->properties[pi].description));
}

/* ── 列举与过滤 ───────────────────────────────────────────────────────── */

XgStatus XgPropertyGrid_AskCounts(XgPropertyGrid* grid, XgPropertyGridCounts* out) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->categoryCount = grid->categoryCount;
    out->propertyCount = grid->propertyCount;
    return XG_OK;
}

XgStatus XgPropertyGrid_AskCategoryProperties(XgPropertyGrid* grid, const char* category,
                                               char* buf, int32_t cap, int32_t* count) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (!xgcomp::IsText(category) || count == nullptr) {
        return XG_BAD_PARAM;
    }
    if (findCategory(grid, category) < 0) {
        return XG_NOT_FOUND;
    }
    int32_t needed = 0;
    for (int32_t i = 0; i < grid->propertyCount; ++i) {
        if (xgcomp::TextEquals(grid->properties[i].category, category)) {
            ++needed;
        }
    }
    if (cap < needed) {
        *count = needed;
        return XG_OVERFLOW;
    }
    int32_t written = 0;
    for (int32_t i = 0; i < grid->propertyCount; ++i) {
        if (!xgcomp::TextEquals(grid->properties[i].category, category)) {
            continue;
        }
        if (buf != nullptr) {
            memcpy(buf + static_cast<size_t>(written) * XG_PROPERTY_GRID_NAME_MAX,
                   grid->properties[i].name, XG_PROPERTY_GRID_NAME_MAX);
        }
        ++written;
    }
    *count = written;
    return XG_OK;
}

XgStatus XgPropertyGrid_AskFiltered(XgPropertyGrid* grid, const char* filter, char* buf,
                                     int32_t cap, int32_t* count) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    int32_t needed = 0;
    for (int32_t i = 0; i < grid->propertyCount; ++i) {
        if (containsIgnoreCase(grid->properties[i].name, filter)) {
            ++needed;
        }
    }
    if (cap < needed) {
        *count = needed;
        return XG_OVERFLOW;
    }
    int32_t written = 0;
    for (int32_t i = 0; i < grid->propertyCount; ++i) {
        if (!containsIgnoreCase(grid->properties[i].name, filter)) {
            continue;
        }
        if (buf != nullptr) {
            memcpy(buf + static_cast<size_t>(written) * XG_PROPERTY_GRID_NAME_MAX,
                   grid->properties[i].name, XG_PROPERTY_GRID_NAME_MAX);
        }
        ++written;
    }
    *count = written;
    return XG_OK;
}

/* ── 宿主控件挂载 ─────────────────────────────────────────────────────── */

XgStatus XgPropertyGrid_Attach(XgPropertyGrid* grid, XgWidget host) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (host == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (grid->host != XG_HANDLE_NULL) {
        return XG_BUSY;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    st = XgWidget_AskKind(host, &kind);
    if (st != XG_OK) {
        return st;
    }
    st = XgWidget_SetPaintHandler(host, &gridPaint, grid);
    if (st != XG_OK) {
        return st;
    }
    grid->host = host;
    return XG_OK;
}

XgStatus XgPropertyGrid_Detach(XgPropertyGrid* grid) {
    XgStatus st = checkGrid(grid);
    if (st != XG_OK) {
        return st;
    }
    if (grid->host == XG_HANDLE_NULL) {
        return XG_OK;
    }
    XgWidget host = grid->host;
    grid->host = XG_HANDLE_NULL;
    return XgWidget_SetPaintHandler(host, nullptr, nullptr);
}

}  // extern "C"
