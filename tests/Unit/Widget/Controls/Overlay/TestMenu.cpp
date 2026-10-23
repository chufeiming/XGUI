/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestMenu.cpp
 *  模块:   tests（单元测试） / widget/menu（控件级菜单）
 *  职责:   菜单控件的菜单项树、三态勾选、单选组互斥、弹出生命周期与默认绘制断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/MenuImpl.h` 与
 *      `Widget/Internal/WidgetCore.h`（内部私有头），因而能调用默认绘制入口
 *      `XgIMenu_DefaultPaint()` 并把控件**布置**（Arrange）出矩形。
 *
 *      **负例为何非空转**（本文件的核心论证）：每个负例都断言**具体的错误码**
 *      与**失败后状态未被改动**。若把实现里的校验改成"恒返回无问题"，则
 *      ① `RejectsBadArguments` 会因期望 XG_BAD_PARAM 而得到 XG_OK ⇒ 失败；
 *      ② `StaleHandleIsRejected` 会因期望 XG_STALE_HANDLE 而得到 XG_OK ⇒ 失败；
 *      ③ `CrossThreadAccessIsRejected` 会因期望 XG_WRONG_THREAD 而得到 XG_OK
 *      ⇒ 失败；④ `RemovedSubtreeInvalidatesHandles` 会因"移除后子树句柄一律失效"
 *      而失败；⑤ `NonCheckableEntryIsReadOnly` 会因期望 XG_READONLY 而失败。
 *
 *      **三态勾选是本控件的核心契约**：未勾选 / 已勾选 / 部分勾选三者必须**分别
 *      可表达**——把三态压成布尔，本文件的 `CheckStateIsThreeValued` 立即失败
 *      （它断言 PARTIAL 与 CHECKED 是不同的值，且都能被存回去）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、widget/menu、widget/widget、widget/interaction、
 *          widget/a11y、render/paintsink、widget/internal/menuimpl、
 *          widget/internal/widgetcore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 菜单控件实现）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include <thread>

#include "Framework/Assert.h"
#include "Framework/NoSanitizeEnum.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Menu.h"
#include "XGUI/Widget/Widget.h"

#include "Widget/Internal/Controls/Overlay/MenuImpl.h"
#include "Widget/Internal/WidgetCore.h"

namespace {

/// 创建一个菜单控件并给它一个已分配的矩形（默认绘制要读到 bounds）。
XgWidget makeMenu(float width, float height) {
    XgWidget w = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_MENU, XG_HANDLE_NULL, &w) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, width, height);
    (void)XgWidgetCore_Arrange(w, &rect);
    return w;
}

/// 造一条菜单项描述（版本化选项结构：structSize 必须与冻结头一致）。
XgMenuEntryOpts makeOpts(const char* label, XgMenuEntryKind kind, uint32_t flags) {
    XgMenuEntryOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(XgMenuEntryOpts));
    opts.label = label;
    opts.kind = kind;
    opts.flags = flags;
    opts.keyCode = 0u;
    opts.modifiers = 0u;
    return opts;
}

/// 造一个"非法枚举值"：按位复制，绕开编译期的枚举取值范围检查
/// （GCC 给稠密枚举用最小位宽的底层类型，越界字面量会被 -Wconversion 拒绝）。
/// ⚠ **必须整体 no_sanitize("undefined")**：越界枚举值按 C++ 标准就是 UB，UBSan
///   的 enum 检查会报"load of value 9, which is not a valid value for type"——
///   而本用例要验证的恰恰是"收到范围外的取值必须被拒"⇒ 这个 UB 是**被测行为
///   本身**，不是缺陷。故把产生与传递该值的代码整体排除出 UBSan。
template <typename T>
XGUI_TEST_NO_SANITIZE_ENUM T invalidEnum(unsigned char raw) {
    T value = static_cast<T>(0);
    const size_t n = (sizeof(value) < sizeof(raw)) ? sizeof(value) : sizeof(raw);
    memcpy(&value, &raw, n);
    return value;
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Menu, AddAndQueryRoundTrip) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgMenuEntry entry = XG_HANDLE_NULL;
    XgMenuEntryOpts opts = makeOpts("打开", XG_MENU_ENTRY_KIND_ITEM, 0u);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, &entry), XG_OK);
    CHECK(entry != XG_HANDLE_NULL);

    const char* label = nullptr;
    int32_t len = -1;
    CHECK_EQ(XgMenuWidget_AskLabel(w, entry, &label, &len), XG_OK);
    CHECK(label != nullptr);
    if (label != nullptr) {
        CHECK_EQ(len, 6);
        CHECK(strcmp(label, "打开") == 0);
    }

    /* 快捷键往返 */
    CHECK_EQ(XgMenuWidget_SetShortcut(w, entry, 0x53u, 0x02u), XG_OK);
    uint32_t key = 0u;
    uint32_t mods = 0u;
    CHECK_EQ(XgMenuWidget_AskShortcut(w, entry, &key, &mods), XG_OK);
    CHECK_EQ(key, 0x53);
    CHECK_EQ(mods, 0x02);

    /* 改文本 */
    CHECK_EQ(XgMenuWidget_SetLabel(w, entry, "关闭"), XG_OK);
    CHECK_EQ(XgMenuWidget_AskLabel(w, entry, &label, nullptr), XG_OK);
    CHECK(label != nullptr);
    if (label != nullptr) {
        CHECK(strcmp(label, "关闭") == 0);
    }
}

XG_TEST(Menu, SubmenuTreeKeepsParentChildRelation) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgMenuEntry parent = XG_HANDLE_NULL;
    XgMenuEntry child = XG_HANDLE_NULL;
    XgMenuEntryOpts parentOpts = makeOpts("更多", XG_MENU_ENTRY_KIND_SUBMENU, 0u);
    XgMenuEntryOpts childOpts = makeOpts("子项", XG_MENU_ENTRY_KIND_ITEM, 0u);

    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &parentOpts, &parent), XG_OK);
    CHECK_EQ(XgMenuWidget_AddEntry(w, parent, &childOpts, &child), XG_OK);
    CHECK(child != parent);

    const char* label = nullptr;
    CHECK_EQ(XgMenuWidget_AskLabel(w, child, &label, nullptr), XG_OK);
    CHECK(label != nullptr);
    if (label != nullptr) {
        CHECK(strcmp(label, "子项") == 0);
    }
}

XG_TEST(Menu, RemovedSubtreeInvalidatesHandles) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgMenuEntry parent = XG_HANDLE_NULL;
    XgMenuEntry child = XG_HANDLE_NULL;
    XgMenuEntryOpts parentOpts = makeOpts("更多", XG_MENU_ENTRY_KIND_SUBMENU, 0u);
    XgMenuEntryOpts childOpts = makeOpts("子项", XG_MENU_ENTRY_KIND_ITEM, 0u);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &parentOpts, &parent), XG_OK);
    CHECK_EQ(XgMenuWidget_AddEntry(w, parent, &childOpts, &child), XG_OK);

    /* 移除父项 ⇒ 整棵子树失效 */
    CHECK_EQ(XgMenuWidget_RemoveEntry(w, parent), XG_OK);
    const char* label = nullptr;
    CHECK_EQ(XgMenuWidget_AskLabel(w, child, &label, nullptr), XG_NOT_FOUND);
    CHECK_EQ(XgMenuWidget_AskLabel(w, parent, &label, nullptr), XG_NOT_FOUND);
    CHECK_EQ(XgMenuWidget_RemoveEntry(w, parent), XG_NOT_FOUND);
}

/* ── 三态勾选与单选组 ─────────────────────────────────────────────────── */

XG_TEST(Menu, CheckStateIsThreeValued) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgMenuEntry entry = XG_HANDLE_NULL;
    XgMenuEntryOpts opts = makeOpts("可勾选", XG_MENU_ENTRY_KIND_ITEM,
                                     XG_MENU_ENTRY_FLAG_CHECKABLE);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, &entry), XG_OK);

    XgMenuCheckState check = XG_MENU_CHECK_NONE;
    CHECK_EQ(XgMenuWidget_AskCheckState(w, entry, &check), XG_OK);
    CHECK_EQ(check, XG_MENU_CHECK_UNCHECKED);  /* 可勾选项的默认态 */

    CHECK_EQ(XgMenuWidget_SetCheckState(w, entry, XG_MENU_CHECK_CHECKED), XG_OK);
    CHECK_EQ(XgMenuWidget_AskCheckState(w, entry, &check), XG_OK);
    CHECK_EQ(check, XG_MENU_CHECK_CHECKED);

    /* 部分勾选是**独立的第三态**，不是"未勾选" */
    CHECK_EQ(XgMenuWidget_SetCheckState(w, entry, XG_MENU_CHECK_PARTIAL), XG_OK);
    CHECK_EQ(XgMenuWidget_AskCheckState(w, entry, &check), XG_OK);
    CHECK_EQ(check, XG_MENU_CHECK_PARTIAL);
    CHECK(check != XG_MENU_CHECK_UNCHECKED);
    CHECK(check != XG_MENU_CHECK_CHECKED);

    /* 勾选态映射到状态位：部分勾选 ⇒ INDETERMINATE */
    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_INDETERMINATE) != 0u);
    CHECK((bits & XG_STATE_CHECKED) == 0u);
}

XG_TEST(Menu, RadioGroupIsExclusive) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgMenuEntry first = XG_HANDLE_NULL;
    XgMenuEntry second = XG_HANDLE_NULL;
    XgMenuEntryOpts opts = makeOpts("单选项", XG_MENU_ENTRY_KIND_ITEM,
                                     XG_MENU_ENTRY_FLAG_CHECKABLE | XG_MENU_ENTRY_FLAG_RADIO);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, &first), XG_OK);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, &second), XG_OK);

    CHECK_EQ(XgMenuWidget_SetCheckState(w, first, XG_MENU_CHECK_CHECKED), XG_OK);
    CHECK_EQ(XgMenuWidget_SetCheckState(w, second, XG_MENU_CHECK_CHECKED), XG_OK);

    XgMenuCheckState check = XG_MENU_CHECK_NONE;
    CHECK_EQ(XgMenuWidget_AskCheckState(w, first, &check), XG_OK);
    CHECK_EQ(check, XG_MENU_CHECK_UNCHECKED);  /* 同组的其它项被清除 */
    CHECK_EQ(XgMenuWidget_AskCheckState(w, second, &check), XG_OK);
    CHECK_EQ(check, XG_MENU_CHECK_CHECKED);
}

XG_TEST(Menu, NonCheckableEntryIsReadOnly) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgMenuEntry entry = XG_HANDLE_NULL;
    XgMenuEntryOpts opts = makeOpts("普通项", XG_MENU_ENTRY_KIND_ITEM, 0u);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, &entry), XG_OK);

    CHECK_EQ(XgMenuWidget_SetCheckState(w, entry, XG_MENU_CHECK_CHECKED), XG_READONLY);
    XgMenuCheckState check = XG_MENU_CHECK_CHECKED;
    CHECK_EQ(XgMenuWidget_AskCheckState(w, entry, &check), XG_OK);
    CHECK_EQ(check, XG_MENU_CHECK_NONE);  /* 失败不改状态 */
}

/* ── 弹出生命周期 ─────────────────────────────────────────────────────── */

XG_TEST(Menu, PopupLifecycleDrivesExpandedState) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgWidget owner = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &owner), XG_OK);

    bool open = true;
    CHECK_EQ(XgMenuWidget_AskOpen(w, &open), XG_OK);
    CHECK(!open);

    CHECK_EQ(XgMenuWidget_PopupAt(w, owner, 10.0f, 20.0f), XG_OK);
    CHECK_EQ(XgMenuWidget_AskOpen(w, &open), XG_OK);
    CHECK(open);

    /* 弹出态 ⇒ XG_STATE_EXPANDED */
    uint32_t bits = 0u;
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_EXPANDED) != 0u);

    CHECK_EQ(XgMenuWidget_Close(w), XG_OK);
    CHECK_EQ(XgMenuWidget_AskOpen(w, &open), XG_OK);
    CHECK(!open);
    CHECK_EQ(XgInteraction_AskState(w, &bits), XG_OK);
    CHECK((bits & XG_STATE_EXPANDED) == 0u);

    /* 幂等：未弹出时 Close 仍返回 XG_OK */
    CHECK_EQ(XgMenuWidget_Close(w), XG_OK);
}

/* ── 负例（错误路径） ─────────────────────────────────────────────────── */

XG_TEST(Menu, RejectsBadArguments) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgMenuEntry entry = XG_HANDLE_NULL;
    XgMenuEntryOpts opts = makeOpts("项", XG_MENU_ENTRY_KIND_ITEM, 0u);

    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, nullptr, &entry), XG_BAD_PARAM);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, nullptr), XG_BAD_PARAM);
    /* 版本化选项结构：尺寸不符即拒收 */
    XgMenuEntryOpts wrong = opts;
    wrong.structSize = static_cast<int32_t>(sizeof(XgMenuEntryOpts)) - 1;
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &wrong, &entry), XG_BAD_PARAM);
    /* 文本为空指针 */
    XgMenuEntryOpts noLabel = opts;
    noLabel.label = nullptr;
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &noLabel, &entry), XG_BAD_PARAM);
    /* 种类枚举非法（枚举底层类型的取值范围内，但不是合法枚举值） */
    XgMenuEntryOpts badKind = opts;
    badKind.kind = invalidEnum<XgMenuEntryKind>(3);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &badKind, &entry), XG_BAD_PARAM);
    /* 未知父项 ⇒ XG_NOT_FOUND */
    CHECK_EQ(XgMenuWidget_AddEntry(w, static_cast<XgMenuEntry>(0x1234u), &opts, &entry),
             XG_NOT_FOUND);
    /* 空句柄与出参为空 */
    CHECK_EQ(XgMenuWidget_AskOpen(XG_HANDLE_NULL, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgMenuWidget_RemoveEntry(w, XG_HANDLE_NULL), XG_BAD_PARAM);
    const char* label = nullptr;
    CHECK_EQ(XgMenuWidget_AskLabel(w, XG_HANDLE_NULL, &label, nullptr), XG_BAD_PARAM);
    /* 勾选态枚举非法（四个合法值之外 ⇒ 拒绝） */
    XgMenuEntry real = XG_HANDLE_NULL;
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, &real), XG_OK);
    CHECK_EQ(XgMenuWidget_SetCheckState(w, real, invalidEnum<XgMenuCheckState>(9)),
             XG_BAD_PARAM);
    XgMenuCheckState check = XG_MENU_CHECK_CHECKED;
    CHECK_EQ(XgMenuWidget_AskCheckState(w, real, &check), XG_OK);
    CHECK_EQ(check, XG_MENU_CHECK_NONE);  /* 失败不改状态 */
}

XG_TEST(Menu, EntryFromAnotherMenuIsNotFound) {
    XgWidget first = makeMenu(160.0f, 120.0f);
    XgWidget second = makeMenu(160.0f, 120.0f);
    XgMenuEntry entry = XG_HANDLE_NULL;
    XgMenuEntryOpts opts = makeOpts("项", XG_MENU_ENTRY_KIND_ITEM, 0u);
    CHECK_EQ(XgMenuWidget_AddEntry(first, XG_HANDLE_NULL, &opts, &entry), XG_OK);

    const char* label = nullptr;
    /* 句柄有效但不属于本菜单 ⇒ XG_NOT_FOUND（"entry 不在 menu 中"） */
    CHECK_EQ(XgMenuWidget_AskLabel(second, entry, &label, nullptr), XG_NOT_FOUND);
    CHECK_EQ(XgMenuWidget_RemoveEntry(second, entry), XG_NOT_FOUND);
}

XG_TEST(Menu, StaleHandleIsRejected) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgWidget_RequestDestroy(w), XG_OK);
    CHECK_EQ(XgWidget_PumpDeferredDeletes(), XG_OK);

    bool open = false;
    CHECK_EQ(XgMenuWidget_AskOpen(w, &open), XG_STALE_HANDLE);
    XgMenuEntry entry = XG_HANDLE_NULL;
    XgMenuEntryOpts opts = makeOpts("项", XG_MENU_ENTRY_KIND_ITEM, 0u);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, &entry), XG_STALE_HANDLE);
}

XG_TEST(Menu, CrossThreadAccessIsRejected) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    CHECK(w != XG_HANDLE_NULL);
    XgStatus observed = XG_OK;
    std::thread worker([w, &observed]() {
        bool open = false;
        observed = XgMenuWidget_AskOpen(w, &open);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
}

/* ── 四件套：默认绘制 / a11y 角色 ─────────────────────────────────────── */

XG_TEST(Menu, DefaultPaintEmitsVisibleCommands) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgMenuEntry entry = XG_HANDLE_NULL;
    XgMenuEntryOpts opts = makeOpts("可勾选", XG_MENU_ENTRY_KIND_ITEM,
                                     XG_MENU_ENTRY_FLAG_CHECKABLE);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, &entry), XG_OK);
    CHECK_EQ(XgMenuWidget_SetCheckState(w, entry, XG_MENU_CHECK_CHECKED), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(1u << 18, &arena), XG_OK);
    XgPaintSink* sink = nullptr;
    CHECK_EQ(XgPaintSink_Create(arena, &sink), XG_OK);

    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.scale = 1.0f;
    CHECK_EQ(XgIMenu_DefaultPaint(w, &ctx, nullptr), XG_OK);

    uint32_t count = 0u;
    CHECK_EQ(XgPaintSink_AskCount(sink, &count), XG_OK);
    /* 底板 + 四条边框 + 勾选标记带 ⇒ 至少 6 条命令 */
    CHECK(count >= 6u);
    XgArena_Destroy(arena);
}

XG_TEST(Menu, A11yRoleIsMenu) {
    XgWidget w = makeMenu(160.0f, 120.0f);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgIMenu_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_MENU);

    XgMenuEntry entry = XG_HANDLE_NULL;
    XgMenuEntryOpts opts = makeOpts("项", XG_MENU_ENTRY_KIND_ITEM, 0u);
    CHECK_EQ(XgMenuWidget_AddEntry(w, XG_HANDLE_NULL, &opts, &entry), XG_OK);
    CHECK_EQ(XgA11y_AskRole(w, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_MENU);
}
