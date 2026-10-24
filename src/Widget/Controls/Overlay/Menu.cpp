/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Menu.cpp
 *  模块:   widget（L7 控件与样式） / menu（控件级菜单：菜单项树、勾选态、快捷键与弹出）
 *  职责:   菜单控件的菜单项树维护、勾选态与快捷键、弹出生命周期与默认绘制
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **菜单项是"有序森林"**（冻结头说明）：菜单项有父子（子菜单）但**没有环**；
 *      同一父下的兄弟按插入序排列。实现上菜单项**不是控件**，而是全局表里的
 *      **条目记录**，由 `XgMenuEntry` 句柄标识——句柄带世代号，移除子树后
 *      该子树所有句柄一律失效（世代号失配 ⇒ `XG_NOT_FOUND`）。
 *      **菜单项句柄用独立分区**：菜单项不是控件，若与控件共用分区号空间，某处
 *      把菜单项句柄误当控件用时可能静默解析到另一个对象。独立分区 ⇒ 误用直接
 *      被分区检查拦下（与 09 篇 §2.3 对 L7 控件分区的论证同构）。
 *
 *      **勾选态是三态**：未勾选 / 已勾选 / 部分勾选。压成布尔会丢掉父菜单的半选
 *      语义——故 `XgMenuCheckState` 三值齐全；单选（RADIO）项在置为已勾选时清除
 *      **同组**（同一父下的兄弟）的其它项。
 *      **勾选态映射到状态位**：菜单控件的 `XG_STATE_CHECKED` 表示"存在已勾选项"，
 *      `XG_STATE_INDETERMINATE` 表示"部分勾选"——这是菜单作为**一个**可访问节点
 *      能对外表达的全部（菜单项不是控件，故没有各自的 a11y 节点）。
 *
 *      **弹出态映射到 `XG_STATE_EXPANDED`**：菜单弹出即"展开"，收起即复位——
 *      走既有状态机入口（`InteractionSetExpanded`），不另立状态语义。
 *      **画刷随控件存活**：`XgPaintCmdFillRect.brush` 是 borrowed 指针，须在
 *      命令流生命周期内有效，故画刷建在**控件自有 Arena**里；样式色变化时
 *      另建一把，旧画刷留在 Arena 中随控件整体释放（arena 语义的正确用法）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/brush、
 *          draw/color、draw/rect、render/paintcmd、render/paintsink、
 *          layout/layout、widget/a11y、widget/interaction、widget/menu、
 *          widget/style、widget/widget、widget/internal/interactionstate、
 *          widget/internal/menuimpl
 *  导出:   XgMenuWidget_AddEntry、XgMenuWidget_RemoveEntry、XgMenuWidget_SetLabel、
 *          XgMenuWidget_AskLabel、XgMenuWidget_SetCheckState、
 *          XgMenuWidget_AskCheckState、XgMenuWidget_SetShortcut、
 *          XgMenuWidget_AskShortcut、XgMenuWidget_PopupAt、XgMenuWidget_Close、
 *          XgMenuWidget_AskOpen、XgIMenu_DefaultPaint、XgIMenu_Measure、
 *          XgIMenu_AskRole、XgIMenu_ResetRegistry
 *  不变量: 菜单项父子关系无环（深度 <= XG_WIDGET_TREE_DEPTH_MAX）；同一父下的
 *          兄弟按插入序排列；勾选态恒为三态之一；移除后子树句柄一律失效；
 *          弹出态与 XG_STATE_EXPANDED 同步
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 菜单控件真实实现）
 *      2026-10-22  rev2  **背景改用本地盒**（(0,0,w,h)）：控件按**自己的局部
 *                      原点**作画是 L7 的绘制契约（bounds 的原点属于**父坐标系**
 *                      ）⇒ 此前把整块 bounds 当背景矩形，在引擎把控件平移到树
 *                      空间后会被**再叠一次**父偏移（双偏移，09 篇 §3.1.1）。
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev4  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *============================================================================*/
#include "Widget/Internal/Controls/Overlay/MenuImpl.h"

#include <string.h>

#include <cmath>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Brush.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Menu.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/InteractionState.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 菜单项句柄的分区号（与控件分区 1、内部分区 2 隔离 ⇒ 跨类误用即被拦下）。
constexpr uint32_t kMenuEntryPartition = 0x0000FDu;

/// 绘制用画刷槽位数（背景/边框/强调）。
constexpr int32_t kBrushSlotCount = 3;

/// 控件自有 Arena 的配额（字节）。
///
/// ⚠ **不得调小**：Arena 的**首块下限是 64 KiB**（`arenaGrow` 的 1.5 倍增长
/// 从 64 KiB 起步），配额小于它 ⇒ 首块分配直接 `XG_OOM` ⇒ 一把画刷都建不出来。
constexpr size_t kPaintArenaCapacity = 64u * 1024u;

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 菜单项世代号上限（超过即退役该槽位，与 L0/L7 对象表语义一致）。
constexpr uint16_t kMaxGen = 255u;

/// 字号兜底值（与 XgStyle_AskDefault 的通用 FONT_SIZE 默认一致；逻辑像素）。
constexpr float kFallbackFontSize = 13.0f;

/// 单字符平均 advance 占字号的比例（文本宽度估算系数；L3 排版未接线）。
constexpr float kCharAdvanceRatio = 0.55f;

/// 菜单行高系数（相对字号；行高 = 字号 × 该系数）。
constexpr float kRowHeightRatio = 1.6f;

/// 菜单项左内边距（逻辑像素）。
constexpr float kItemPadding = 8.0f;

/// 勾选标记带宽度（逻辑像素）。
constexpr float kCheckBandWidth = 4.0f;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 绘制用画刷集合（每个控件一份；随控件存活于其 Arena）。
struct BrushSet {
    XgArena* arena = nullptr;                                    ///< 画刷 Arena
    XgBrush* brush[kBrushSlotCount] = {nullptr, nullptr, nullptr}; ///< 画刷
    XgStyleColor color[kBrushSlotCount] = {};                     ///< 画刷对应的颜色
    bool hasColor[kBrushSlotCount] = {false, false, false};       ///< 颜色是否已记录
};

/// 菜单项记录（**不是控件**：没有控件句柄，只有一枚菜单项句柄）。
struct MenuEntryNode {
    XgHandle              handle = XG_HANDLE_NULL;  ///< 菜单项句柄（分区 = 菜单项分区）
    uint8_t               gen = 0u;                 ///< 本次分配使用的世代号（悬空判定）
    XgWidget              menu = XG_HANDLE_NULL;    ///< 所属菜单控件
    int32_t               parent = -1;              ///< 父项槽位号（-1 = 根级）
    std::vector<int32_t>  children;                 ///< 子项槽位号（插入序）
    std::string           label;                    ///< 菜单项文本
    XgMenuEntryKind       kind = XG_MENU_ENTRY_KIND_ITEM; ///< 菜单项种类
    uint32_t              flags = 0u;               ///< 菜单项标志位
    uint32_t              keyCode = 0u;             ///< 快捷键键码（0 = 无）
    uint32_t              modifiers = 0u;           ///< 快捷键修饰键位掩码
    XgMenuCheckState      check = XG_MENU_CHECK_NONE; ///< 勾选态（三态）
    bool                  alive = false;            ///< 槽位是否存活
};

/// 菜单控件状态（每个控件一份；由其亲和线程独占访问）。
struct MenuState {
    XgWidget                widget = XG_HANDLE_NULL;  ///< 控件句柄
    std::vector<int32_t>    roots;                    ///< 根级项槽位号（插入序）
    bool                    open = false;             ///< 是否处于弹出态
    XgWidget                owner = XG_HANDLE_NULL;   ///< 弹出宿主控件
    float                   x = 0.0f;                 ///< 弹出位置 X（宿主局部坐标）
    float                   y = 0.0f;                 ///< 弹出位置 Y（宿主局部坐标）
    BrushSet                brushes;                  ///< 绘制用画刷
};

/// 菜单注册表（进程级；菜单状态与菜单项表同锁 ⇒ 无锁序问题）。
struct MenuRegistry {
    ~MenuRegistry();  ///< 进程退出时的兜底清扫（裸指针状态必须显式释放）
    std::mutex                                mutex;      ///< 保护 states 与 slots
    std::unordered_map<XgHandle, MenuState*>   states;     ///< 控件句柄 → 菜单状态
    std::vector<MenuEntryNode>                slots;      ///< 菜单项槽位表
    std::vector<int32_t>                      freeSlots;  ///< 空闲槽位栈（LIFO）
    std::vector<uint16_t>                     gens;       ///< 槽位 → 下一世代号
};

MenuRegistry& registry() {
    static MenuRegistry reg;
    return reg;
}

/* ── 样式与画刷辅助 ───────────────────────────────────────────────────── */

/// 两个样式色是否相同（逐分量比较：样式值是定长可比较的）。
bool sameColor(const XgStyleColor& a, const XgStyleColor& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

/// 分量钳位到 [0,1]。
float clamp01(float v) {
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

/// 归一化分量 → 8 位通道（四舍五入）。
uint8_t toChannel(float v) {
    return static_cast<uint8_t>(clamp01(v) * 255.0f + 0.5f);
}

/// 取样式默认色（该种类无此属性时用兜底色）。
XgStyleColor defaultColor(XgWidgetKind kind, XgStylePropId prop, const XgStyleColor& fallback) {
    XgStyleValue value;
    if (XgStyle_AskDefault(kind, prop, &value) == XG_OK && value.type == XG_STYLE_VALUE_COLOR) {
        return value.color;
    }
    return fallback;
}

/// 取（必要时重建）某绘制槽位的实色画刷。
XgStatus brushFor(BrushSet* set, int32_t slot, const XgStyleColor& color, const XgBrush** out) {
    if (set == nullptr || out == nullptr || slot < 0 || slot >= kBrushSlotCount) {
        return XG_BAD_PARAM;
    }
    if (set->arena == nullptr) {
        XgStatus st = XgArena_Create(kPaintArenaCapacity, &set->arena);
        if (st != XG_OK) {
            return st;
        }
    }
    if (set->brush[slot] != nullptr && set->hasColor[slot] && sameColor(set->color[slot], color)) {
        *out = set->brush[slot];
        return XG_OK;
    }
    XgColor solid = XgColor_FromRgba(toChannel(color.r), toChannel(color.g), toChannel(color.b),
                                     toChannel(color.a));
    XgBrush* brush = nullptr;
    XgStatus st = XgBrush_CreateSolid(set->arena, &solid, &brush);
    if (st != XG_OK) {
        return st;
    }
    set->brush[slot] = brush;
    set->color[slot] = color;
    set->hasColor[slot] = true;
    *out = brush;
    return XG_OK;
}

/// 逻辑像素矩形 → 设备像素矩形（按缩放折算；边界取整）。
XgRectI toDeviceRect(const XgRectF& local, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    const float x0 = std::floor(local.origin.x * s);
    const float y0 = std::floor(local.origin.y * s);
    const float x1 = std::ceil((local.origin.x + local.size.width) * s);
    const float y1 = std::ceil((local.origin.y + local.size.height) * s);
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

/* ── 文本宽度估算 ─────────────────────────────────────────────────────── */

/// 统计 UTF-8 码点数（跳过续接字节；非法字节按 1 个字符计）。
int32_t codePointCount(const char* text) {
    if (text == nullptr) {
        return 0;
    }
    int32_t count = 0;
    for (const char* p = text; *p != '\0'; ++p) {
        if ((static_cast<unsigned char>(*p) & 0xC0u) != 0x80u) {
            count += 1;
        }
    }
    return count;
}

/// 取控件的默认字号（样式层通用默认；无则用兜底值）。
float defaultFontSize() {
    XgStyleValue value;
    if (XgStyle_AskDefault(XG_WIDGET_KIND_MENU, XG_STYLE_PROP_FONT_SIZE, &value) == XG_OK
        && value.type == XG_STYLE_VALUE_NUMBER && value.length > 0.0f) {
        return value.length;
    }
    return kFallbackFontSize;
}

/// 菜单行高（逻辑像素）。
float rowHeight() {
    return defaultFontSize() * kRowHeightRatio;
}

/* ── 句柄解析与状态维护 ───────────────────────────────────────────────── */

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
///
/// @param[in]  w    控件句柄。
/// @param[out] kind 控件种类（失败时不写）。
/// @return XG_OK 有效；XG_BAD_PARAM 句柄为空/不是控件/种类不符；
///         XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 不属于当前线程。
XgStatus checkMenu(XgWidget w, XgWidgetKind* kind) {
    if (w == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgWidget_AskKind(w, kind);
    if (st == XG_WRONG_PARTITION) {
        return XG_BAD_PARAM;  /* 不是控件句柄（分区不符）⇒ 视作无效句柄 */
    }
    if (st != XG_OK) {
        return st;
    }
    if (*kind != XG_WIDGET_KIND_MENU) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupMenu(XgWidget w, MenuState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkMenu(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理：控件销毁后其状态无人引用）。
void purgeStaleLocked(MenuRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            XgArena_Destroy(it->second->brushes.arena);
            it->second->~MenuState();
            XgMem_Free(it->second);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 在锁内取（必要时创建）菜单状态。
///
/// @param[in]  w       菜单控件句柄（调用方须已校验）。
/// @param[out] created 是否本次新建（可为 NULL）。
/// @return 菜单状态指针（永不为空）。
MenuState* menuStateLocked(MenuRegistry& reg, XgWidget w, bool* created) {
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        if (created != nullptr) {
            *created = false;
        }
        return it->second;
    }
    purgeStaleLocked(reg);
    void* raw = nullptr;
    XgStatus allocSt = XgMem_Alloc(sizeof(MenuState), &raw);
    if (allocSt != XG_OK) {
        return nullptr;
    }
    MenuState* state = new (raw) MenuState();  /* placement new：构造容器成员 */
    state->widget = w;
    reg.states.emplace(w, state);
    if (created != nullptr) {
        *created = true;
    }
    return state;
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_ROLE_MENU_DEFAULT);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）菜单状态并注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, MenuState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkMenu(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    bool created = false;
    {
        MenuRegistry& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mutex);
        *out = menuStateLocked(reg, w, &created);
        if (*out == nullptr) {
            return XG_OOM;
        }
    }
    if (created) {
        ensureSemantics(w);
    }
    return XG_OK;
}

/* ── 菜单项槽位表 ─────────────────────────────────────────────────────── */

/// 解析菜单项句柄（**调用方须已持锁**）。
///
/// @param[in]  handle 菜单项句柄。
/// @param[out] slot   槽位号（失败时不写）。
/// @return true 表示命中一个存活槽位。
bool resolveEntryLocked(MenuRegistry& reg, XgHandle handle, int32_t* slot) {
    if (handle == XG_HANDLE_NULL) {
        return false;
    }
    if (XgHandle_AskPartition(handle) != kMenuEntryPartition) {
        return false;  /* 不是菜单项句柄（分区不符）*/
    }
    const uint32_t index = XgHandle_AskSlot(handle);
    if (index >= reg.slots.size()) {
        return false;
    }
    if (reg.slots[index].gen != XgHandle_AskGen(handle)) {
        return false;  /* 世代号失配 ⇒ 悬空句柄 */
    }
    if (!reg.slots[index].alive) {
        return false;
    }
    if (slot != nullptr) {
        *slot = static_cast<int32_t>(index);
    }
    return true;
}

/// 分配一个菜单项槽位（**调用方须已持锁**）。
int32_t mintEntryLocked(MenuRegistry& reg, const MenuEntryNode& node) {
    int32_t slot = -1;
    while (!reg.freeSlots.empty()) {
        const int32_t candidate = reg.freeSlots.back();
        reg.freeSlots.pop_back();
        if (reg.gens[static_cast<size_t>(candidate)] <= kMaxGen) {
            slot = candidate;
            break;
        }
        /* 世代号饱和 ⇒ 该槽位永久退役（不复用），与 L0/L7 对象表语义一致 */
    }
    if (slot < 0) {
        slot = static_cast<int32_t>(reg.slots.size());
        reg.slots.push_back(MenuEntryNode());
        reg.gens.push_back(1u);
    }
    const uint16_t nextGen = reg.gens[static_cast<size_t>(slot)];
    const uint8_t gen = static_cast<uint8_t>(nextGen);
    reg.gens[static_cast<size_t>(slot)] = static_cast<uint16_t>(nextGen + 1u);
    MenuEntryNode& target = reg.slots[static_cast<size_t>(slot)];
    target = node;
    target.alive = true;
    target.gen = gen;
    target.handle = XgHandle_Make(static_cast<uint32_t>(slot), gen, kMenuEntryPartition);
    return slot;
}

/// 释放一个菜单项槽位（**调用方须已持锁**；世代号已在分配时递增 ⇒ 旧句柄失配）。
void freeEntryLocked(MenuRegistry& reg, int32_t slot) {
    if (slot < 0 || slot >= static_cast<int32_t>(reg.slots.size())) {
        return;
    }
    MenuEntryNode& node = reg.slots[static_cast<size_t>(slot)];
    node.alive = false;
    node.label.clear();
    node.children.clear();
    node.menu = XG_HANDLE_NULL;
    node.parent = -1;
    reg.freeSlots.push_back(slot);
}

/// 摘除一棵菜单项子树（**调用方须已持锁**；显式栈，禁递归）。
void removeEntryTreeLocked(MenuRegistry& reg, int32_t root) {
    std::vector<int32_t> stack;
    std::vector<int32_t> victims;
    stack.push_back(root);
    while (!stack.empty()) {
        const int32_t current = stack.back();
        stack.pop_back();
        if (current < 0 || current >= static_cast<int32_t>(reg.slots.size())) {
            continue;
        }
        victims.push_back(current);
        for (int32_t child : reg.slots[static_cast<size_t>(current)].children) {
            stack.push_back(child);
        }
    }
    for (int32_t victim : victims) {
        freeEntryLocked(reg, victim);
    }
}

/// 从父项的子链或菜单的根链上摘除一项（**调用方须已持锁**）。
void unlinkEntryLocked(MenuRegistry& reg, MenuState* state, int32_t slot) {
    const int32_t parent = reg.slots[static_cast<size_t>(slot)].parent;
    if (parent < 0) {
        for (size_t i = 0; i < state->roots.size(); ++i) {
            if (state->roots[i] == slot) {
                state->roots.erase(state->roots.begin() + static_cast<long>(i));
                break;
            }
        }
        return;
    }
    std::vector<int32_t>& siblings = reg.slots[static_cast<size_t>(parent)].children;
    for (size_t i = 0; i < siblings.size(); ++i) {
        if (siblings[i] == slot) {
            siblings.erase(siblings.begin() + static_cast<long>(i));
            break;
        }
    }
}

/// 求菜单项的祖先深度（根级 = 1）。
int32_t entryDepthLocked(MenuRegistry& reg, int32_t slot) {
    int32_t depth = 1;
    int32_t walk = slot;
    while (walk >= 0 && depth <= XG_WIDGET_TREE_DEPTH_MAX) {
        walk = reg.slots[static_cast<size_t>(walk)].parent;
        depth += 1;
    }
    return depth;
}

/// 同步"勾选聚合"的状态位（部分勾选 ⇒ INDETERMINATE）。
///
/// @param[in] reg   注册表（调用方须已持锁）。
/// @param[in] state 菜单状态（调用方须已持锁）。
void applyCheckAggregateLocked(MenuRegistry& reg, MenuState* state) {
    bool anyChecked = false;
    bool anyPartial = false;
    for (int32_t slot : state->roots) {
        const XgMenuCheckState check = reg.slots[static_cast<size_t>(slot)].check;
        if (check == XG_MENU_CHECK_CHECKED) {
            anyChecked = true;
        } else if (check == XG_MENU_CHECK_PARTIAL) {
            anyPartial = true;
        }
    }
    if (anyPartial) {
        (void)xgui::widget::InteractionSetIndeterminate(state->widget, true);
        (void)xgui::widget::InteractionSetChecked(state->widget, false);
    } else if (anyChecked) {
        (void)xgui::widget::InteractionSetChecked(state->widget, true);
        (void)xgui::widget::InteractionSetIndeterminate(state->widget, false);
    } else {
        (void)xgui::widget::InteractionSetChecked(state->widget, false);
        (void)xgui::widget::InteractionSetIndeterminate(state->widget, false);
    }
}

}  // namespace

extern "C" {

/* ── 冻结的十一个公开导出 ─────────────────────────────────────────────── */

XgStatus XgMenuWidget_AddEntry(XgMenuWidget menu, XgMenuEntry parent, const XgMenuEntryOpts* spec,
                                XgMenuEntry* out) {
    if (spec == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (spec->structSize != static_cast<int32_t>(sizeof(XgMenuEntryOpts))) {
        return XG_BAD_PARAM;  /* 版本化选项结构：尺寸不符即拒收 */
    }
    if (spec->label == nullptr) {
        return XG_BAD_PARAM;
    }
    if (spec->kind != XG_MENU_ENTRY_KIND_ITEM && spec->kind != XG_MENU_ENTRY_KIND_SEPARATOR
        && spec->kind != XG_MENU_ENTRY_KIND_SUBMENU) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = acquireWithSemantics(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    XgMenuEntry created = XG_HANDLE_NULL;
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        MenuState* locked = menuStateLocked(reg, menu, nullptr);
        int32_t parentSlot = -1;
        if (parent != XG_HANDLE_NULL) {
            if (!resolveEntryLocked(reg, parent, &parentSlot)) {
                return XG_NOT_FOUND;
            }
            if (reg.slots[static_cast<size_t>(parentSlot)].menu != menu) {
                return XG_NOT_FOUND;  /* 父项不在本菜单中 */
            }
            if (entryDepthLocked(reg, parentSlot) + 1 > XG_WIDGET_TREE_DEPTH_MAX) {
                return XG_WIDGET_DEPTH_EXCEEDED;
            }
        }
        MenuEntryNode node;
        node.menu = menu;
        node.parent = parentSlot;
        node.label = spec->label;
        node.kind = spec->kind;
        node.flags = spec->flags;
        node.keyCode = spec->keyCode;
        node.modifiers = spec->modifiers;
        node.check = ((spec->flags & XG_MENU_ENTRY_FLAG_CHECKABLE) != 0u) ? XG_MENU_CHECK_UNCHECKED
                                                                         : XG_MENU_CHECK_NONE;
        const int32_t slot = mintEntryLocked(reg, node);
        if (parentSlot >= 0) {
            reg.slots[static_cast<size_t>(parentSlot)].children.push_back(slot);
        } else {
            locked->roots.push_back(slot);
        }
        created = reg.slots[static_cast<size_t>(slot)].handle;
        applyCheckAggregateLocked(reg, locked);
    }
    *out = created;
    (void)XgWidget_QueueRelayout(menu);
    (void)XgWidget_QueueRepaint(menu);
    return XG_OK;
}

XgStatus XgMenuWidget_RemoveEntry(XgMenuWidget menu, XgMenuEntry entry) {
    if (entry == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = acquireWithSemantics(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        MenuState* locked = menuStateLocked(reg, menu, nullptr);
        int32_t slot = -1;
        if (!resolveEntryLocked(reg, entry, &slot)) {
            return XG_NOT_FOUND;
        }
        if (reg.slots[static_cast<size_t>(slot)].menu != menu) {
            return XG_NOT_FOUND;  /* 不在本菜单中 */
        }
        unlinkEntryLocked(reg, locked, slot);
        removeEntryTreeLocked(reg, slot);
        applyCheckAggregateLocked(reg, locked);
    }
    (void)XgWidget_QueueRelayout(menu);
    (void)XgWidget_QueueRepaint(menu);
    return XG_OK;
}

XgStatus XgMenuWidget_SetLabel(XgMenuWidget menu, XgMenuEntry entry, const char* label) {
    if (label == nullptr || entry == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = acquireWithSemantics(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        int32_t slot = -1;
        if (!resolveEntryLocked(reg, entry, &slot)) {
            return XG_NOT_FOUND;
        }
        if (reg.slots[static_cast<size_t>(slot)].menu != menu) {
            return XG_NOT_FOUND;
        }
        reg.slots[static_cast<size_t>(slot)].label = label;
    }
    (void)XgWidget_QueueRelayout(menu);
    (void)XgWidget_QueueRepaint(menu);
    return XG_OK;
}

XgStatus XgMenuWidget_AskLabel(XgMenuWidget menu, XgMenuEntry entry, const char** out, int32_t* len) {
    if (out == nullptr || entry == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = lookupMenu(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    int32_t slot = -1;
    if (!resolveEntryLocked(reg, entry, &slot)) {
        return XG_NOT_FOUND;
    }
    if (reg.slots[static_cast<size_t>(slot)].menu != menu) {
        return XG_NOT_FOUND;
    }
    const std::string& label = reg.slots[static_cast<size_t>(slot)].label;
    *out = label.c_str();  /* borrowed：随菜单项存活，调用方禁止释放 */
    if (len != nullptr) {
        *len = static_cast<int32_t>(label.size());
    }
    return XG_OK;
}

XgStatus XgMenuWidget_SetCheckState(XgMenuWidget menu, XgMenuEntry entry, XgMenuCheckState check) {
    if (entry == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (check != XG_MENU_CHECK_NONE && check != XG_MENU_CHECK_UNCHECKED
        && check != XG_MENU_CHECK_CHECKED && check != XG_MENU_CHECK_PARTIAL) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = acquireWithSemantics(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        MenuState* locked = menuStateLocked(reg, menu, nullptr);
        int32_t slot = -1;
        if (!resolveEntryLocked(reg, entry, &slot)) {
            return XG_NOT_FOUND;
        }
        MenuEntryNode& node = reg.slots[static_cast<size_t>(slot)];
        if (node.menu != menu) {
            return XG_NOT_FOUND;
        }
        if ((node.flags & XG_MENU_ENTRY_FLAG_CHECKABLE) == 0u) {
            return XG_READONLY;  /* 未置可勾选标志 ⇒ 拒绝改勾选态 */
        }
        node.check = check;
        if (check == XG_MENU_CHECK_CHECKED && (node.flags & XG_MENU_ENTRY_FLAG_RADIO) != 0u) {
            /* 单选：清除同组（同父下的兄弟）的其它项 */
            const int32_t parent = node.parent;
            if (parent >= 0) {
                const std::vector<int32_t>& siblings =
                    reg.slots[static_cast<size_t>(parent)].children;
                for (int32_t sibling : siblings) {
                    if (sibling != slot
                        && (reg.slots[static_cast<size_t>(sibling)].flags & XG_MENU_ENTRY_FLAG_RADIO)
                               != 0u) {
                        reg.slots[static_cast<size_t>(sibling)].check = XG_MENU_CHECK_UNCHECKED;
                    }
                }
            } else {
                for (int32_t sibling : locked->roots) {
                    if (sibling != slot
                        && (reg.slots[static_cast<size_t>(sibling)].flags & XG_MENU_ENTRY_FLAG_RADIO)
                               != 0u) {
                        reg.slots[static_cast<size_t>(sibling)].check = XG_MENU_CHECK_UNCHECKED;
                    }
                }
            }
        }
        applyCheckAggregateLocked(reg, locked);
    }
    (void)XgWidget_QueueRepaint(menu);
    return XG_OK;
}

XgStatus XgMenuWidget_AskCheckState(XgMenuWidget menu, XgMenuEntry entry, XgMenuCheckState* out) {
    if (out == nullptr || entry == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = lookupMenu(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    int32_t slot = -1;
    if (!resolveEntryLocked(reg, entry, &slot)) {
        return XG_NOT_FOUND;
    }
    if (reg.slots[static_cast<size_t>(slot)].menu != menu) {
        return XG_NOT_FOUND;
    }
    *out = reg.slots[static_cast<size_t>(slot)].check;
    return XG_OK;
}

XgStatus XgMenuWidget_SetShortcut(XgMenuWidget menu, XgMenuEntry entry, uint32_t keyCode,
                                   uint32_t modifiers) {
    if (entry == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = acquireWithSemantics(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        int32_t slot = -1;
        if (!resolveEntryLocked(reg, entry, &slot)) {
            return XG_NOT_FOUND;
        }
        if (reg.slots[static_cast<size_t>(slot)].menu != menu) {
            return XG_NOT_FOUND;
        }
        reg.slots[static_cast<size_t>(slot)].keyCode = keyCode;
        reg.slots[static_cast<size_t>(slot)].modifiers = modifiers;
    }
    (void)XgWidget_QueueRepaint(menu);
    return XG_OK;
}

XgStatus XgMenuWidget_AskShortcut(XgMenuWidget menu, XgMenuEntry entry, uint32_t* outKey,
                                   uint32_t* outMods) {
    if (outKey == nullptr || entry == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = lookupMenu(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    int32_t slot = -1;
    if (!resolveEntryLocked(reg, entry, &slot)) {
        return XG_NOT_FOUND;
    }
    if (reg.slots[static_cast<size_t>(slot)].menu != menu) {
        return XG_NOT_FOUND;
    }
    *outKey = reg.slots[static_cast<size_t>(slot)].keyCode;
    if (outMods != nullptr) {
        *outMods = reg.slots[static_cast<size_t>(slot)].modifiers;
    }
    return XG_OK;
}

XgStatus XgMenuWidget_PopupAt(XgMenuWidget menu, XgWidget owner, float x, float y) {
    if (owner == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind ownerKind = XG_WIDGET_KIND_NONE;
    XgStatus st = XgWidget_AskKind(owner, &ownerKind);
    if (st == XG_WRONG_PARTITION) {
        return XG_BAD_PARAM;  /* 不是控件句柄 */
    }
    if (st != XG_OK) {
        return st;
    }
    MenuState* state = nullptr;
    st = acquireWithSemantics(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    {
        MenuRegistry& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mutex);
        MenuState* locked = menuStateLocked(reg, menu, nullptr);
        locked->open = true;
        locked->owner = owner;
        locked->x = x;
        locked->y = y;
        (void)xgui::widget::InteractionSetExpanded(menu, true);
    }
    (void)XgWidget_QueueRelayout(menu);
    (void)XgWidget_QueueRepaint(menu);
    return XG_OK;
}

XgStatus XgMenuWidget_Close(XgMenuWidget menu) {
    MenuState* state = nullptr;
    XgStatus st = acquireWithSemantics(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    {
        MenuRegistry& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mutex);
        MenuState* locked = menuStateLocked(reg, menu, nullptr);
        if (!locked->open) {
            return XG_OK;  /* 幂等：未弹出时返回 XG_OK */
        }
        locked->open = false;
        locked->owner = XG_HANDLE_NULL;
        (void)xgui::widget::InteractionSetExpanded(menu, false);
    }
    (void)XgWidget_QueueRepaint(menu);
    return XG_OK;
}

XgStatus XgMenuWidget_AskOpen(XgMenuWidget menu, bool* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = lookupMenu(menu, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) && state->open;
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIMenu_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;  /* 无命令接收器：无可提交的内容（不是错误） */
    }
    XgRectF bounds = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f
        || bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    const XgStyleColor background = defaultColor(XG_WIDGET_KIND_MENU,
                                                 XG_STYLE_PROP_BACKGROUND_COLOR,
                                                 XgStyleColor{0.18f, 0.18f, 0.20f, 1.0f});
    const XgStyleColor border = defaultColor(XG_WIDGET_KIND_MENU, XG_STYLE_PROP_BORDER,
                                             XgStyleColor{0.35f, 0.37f, 0.42f, 1.0f});
    const XgStyleColor accent = defaultColor(XG_WIDGET_KIND_MENU, XG_STYLE_PROP_COLOR,
                                             XgStyleColor{0.20f, 0.45f, 0.80f, 1.0f});
    const XgBrush* bgBrush = nullptr;
    st = brushFor(&state->brushes, 0, background, &bgBrush);
    if (st != XG_OK) {
        return st;
    }
    /* ⚠ **本地盒**：控件在**自己的局部原点**作画（bounds 的原点是**父坐标系**
     * 下的位置，不属于本地几何）⇒ 背景必须用 (0,0,w,h)，否则引擎的"树的空间
     * 合成"把它平移到树空间时会**再叠一次**父偏移（双偏移）。 */
    const XgRectF local = XgRectF_Make(0.0f, 0.0f, bounds.size.width, bounds.size.height);
    st = emitFillRect(ctx, local, bgBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* borderBrush = nullptr;
    st = brushFor(&state->brushes, 1, border, &borderBrush);
    if (st != XG_OK) {
        return st;
    }
    const XgBrush* accentBrush = nullptr;
    st = brushFor(&state->brushes, 2, accent, &accentBrush);
    if (st != XG_OK) {
        return st;
    }

    /* 边框：上下左右四条 1 逻辑像素的带 */
    const XgRectF top = XgRectF_Make(0.0f, 0.0f, bounds.size.width, 1.0f);
    const XgRectF bottom = XgRectF_Make(0.0f, bounds.size.height - 1.0f, bounds.size.width, 1.0f);
    const XgRectF left = XgRectF_Make(0.0f, 0.0f, 1.0f, bounds.size.height);
    const XgRectF right = XgRectF_Make(bounds.size.width - 1.0f, 0.0f, 1.0f, bounds.size.height);
    const XgRectF edges[4] = {top, bottom, left, right};
    for (int32_t i = 0; i < 4; ++i) {
        st = emitFillRect(ctx, edges[i], borderBrush);
        if (st != XG_OK) {
            return st;
        }
    }

    /* 勾选标记带：已勾选的根级项左侧一条强调色窄带 */
    MenuRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    const float row = rowHeight();
    float offset = 1.0f;
    for (int32_t slot : state->roots) {
        if (offset >= bounds.size.height - 1.0f) {
            break;
        }
        const XgMenuCheckState check = reg.slots[static_cast<size_t>(slot)].check;
        if (check == XG_MENU_CHECK_CHECKED || check == XG_MENU_CHECK_PARTIAL) {
            const XgRectF band = XgRectF_Make(1.0f, offset, kCheckBandWidth, row);
            st = emitFillRect(ctx, band, accentBrush);
            if (st != XG_OK) {
                return st;
            }
        }
        offset += row;
    }
    return XG_OK;
}

XgStatus XgIMenu_Measure(XgWidget w, float availWidth, float availHeight, XgMeasureMode mode,
                          XgMeasureResult* out, void* user) {
    (void)availWidth;
    (void)availHeight;
    (void)user;
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    MenuState* state = nullptr;
    XgStatus st = acquireWithSemantics(w, &state);
    if (st != XG_OK) {
        return st;
    }
    MenuRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    float longest = 0.0f;
    for (int32_t slot : state->roots) {
        const std::string& label = reg.slots[static_cast<size_t>(slot)].label;
        const float width = static_cast<float>(codePointCount(label.c_str())) * defaultFontSize()
                            * kCharAdvanceRatio;
        if (width > longest) {
            longest = width;
        }
    }
    const float row = rowHeight();
    const int32_t count = static_cast<int32_t>(state->roots.size());
    if (mode == XG_MEASURE_MINIMUM) {
        out->width = kCheckBandWidth + 2.0f * kItemPadding;
        out->height = row;
    } else {
        out->width = longest + 2.0f * kItemPadding + kCheckBandWidth;
        out->height = row * static_cast<float>(count);
    }
    out->baseline = -1.0f;
    return XG_OK;
}

XgStatus XgIMenu_AskRole(XgWidget w, XgA11yRole* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkMenu(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    *out = XG_ROLE_MENU_DEFAULT;
    return XG_OK;
}

XgStatus XgIMenu_ResetRegistry(void) {
    MenuRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (auto& kv : reg.states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~MenuState();
        XgMem_Free(kv.second);
    }
    reg.states.clear();
    reg.slots.clear();
    reg.gens.clear();
    reg.freeSlots.clear();
    return XG_OK;
}

}  // extern "C"

/* ── 注册表的兜底清扫（进程退出时） ──────────────────────────────────────
 *
 * ⚠ **不能在这里调用本控件的 ResetRegistry**：那会经 registry() 重新取到
 *   **正在析构**的静态对象 ⇒ 未定义行为。静态析构与清扫必须是同一件事。
 */
MenuRegistry::~MenuRegistry() {
    /* 状态是**裸指针**（XgMem 分配）⇒ 必须逐个析构 + 释放；
     * 其画刷 Arena 是裸指针，不会随状态析构而释放 ⇒ 也要显式销毁。 */
    for (auto& kv : states) {
        XgArena_Destroy(kv.second->brushes.arena);
        kv.second->~MenuState();
        XgMem_Free(kv.second);
    }
    states.clear();
}
