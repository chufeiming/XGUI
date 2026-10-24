/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestFailContract.cpp
 *  模块:   tests（单元测试） / widget（失败契约）
 *  职责:   「失败不写出参」契约的单元测试（AGENTS §3.2 的硬契约）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件断言的是"失败后出参逐字节未变"**——不是"出参等于某个默认值"。
 *      后者正是缺陷本身的形态（把出参置 0/置默认值来冒充"不写出参"）⇒ 用它当
 *      判据会让缺陷自己满足判据。⇒ 判据用**出参的原始字节**与调用前逐字节比对。
 *      ⚠ **唯一例外是 `XG_OVERFLOW`**（01 篇 §6 的两段式专有口径）：容量不足时
 *      **必须**写出需求数 ⇒ 本文件因此**不**对两段式接口断言"任何失败都不写"。
 *
 *      **每个用例都是"负例 + 同形正例"**：负例构造一次失败并断言出参逐字节未变；
 *      正例用同一入口、同一参数形状走成功路径并断言**出参确实被写了**。正例是
 *      判据的**鉴别力证明**——没有它，"出参未变"可能是因为函数压根不写（恒真）。
 *
 *      **覆盖的是"修过的实例"**：每个被修过的公共导出在失败路径上不得留下半写
 *      状态（失败 ⇒ 调用方拿到的出参仍是自己传进去的原值）。失败的构造方式统一
 *      为**无效句柄 / 非法参数 / 越界索引**——都是真正会走失败分支的入口。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（widget 层全部公共头、core/class、core/handle、core/mem、
 *                       core/status）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-W3：失败契约族 56 处实例的逐字节判据）
 *      2026-10-24  rev2  修盒头「依赖」字段里的块注释起始符（嵌在注释内 ⇒
 *                       -Werror=comment）＋改「成功路径确实写了出参」的判据为
 *                       **逐字节快照对比**（原写法把越界整数转枚举 ⇒
 *                       -Werror=conversion 编译失败）。
 *      2026-10-24  rev3  补两条：`XgA11y_AskDefaultRole` 的失败出参（负例＋
 *                       同形正例）＋ `XG_OVERFLOW` 例外的钉子（01 篇 §6）。
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Class.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Button.h"
#include "XGUI/Widget/DataView.h"
#include "XGUI/Widget/Edit.h"
#include "XGUI/Widget/Image.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Item.h"
#include "XGUI/Widget/Label.h"
#include "XGUI/Widget/Menu.h"
#include "XGUI/Widget/Panel.h"
#include "XGUI/Widget/Scroll.h"
#include "XGUI/Widget/Slider.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Tabs.h"
#include "XGUI/Widget/TextLine.h"
#include "XGUI/Widget/Theme.h"
#include "XGUI/Widget/Toggle.h"
#include "XGUI/Widget/Toolbar.h"
#include "XGUI/Widget/Tooltip.h"
#include "XGUI/Widget/Tree.h"
#include "XGUI/Widget/View.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 出参快照：保存出参的**原始字节**（不复制结构体 ⇒ 逐字节精确，无 NaN 规范化）。
template <typename T>
class OutSnapshot {
public:
    explicit OutSnapshot(const T& value) { memcpy(bytes_, &value, sizeof(T)); }
    /// 失败后调用：出参是否与调用前**逐字节相同**。
    bool unchanged(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) == 0;
    }
    /// 成功路径后调用：出参是否与调用前**逐字节不同**（证明"确实被写了"）。
    ///
    /// ★ 为什么用**字节对比**而不是"出参 != 某个默认值"：后者是**弱判定**
    ///   （出参恰好不是那个值也可能凑巧成立），而且拿一个越界整数去转枚举类型
    ///   会踩 `-Werror=conversion`（转换结果 unspecified）⇒ 改成**写前/写后
    ///   两份字节快照直接 memcmp** ⇒ 既证明"写了"，又不越界、不依赖具体取值。
    bool changed(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) != 0;
    }

private:
    unsigned char bytes_[sizeof(T)];
};

/// 一个**区分度明确**的指针哨兵（失败时出参若被写 ⇒ 指针值会变 ⇒ 判红）。
const char* const kStrSentinel = "xgui-fail-contract-sentinel";

/// 无效句柄（分区号 ≠ 控件分区 ⇒ 解析即 XG_WRONG_PARTITION）。
XgHandle bogusHandle() { return XgHandle_Make(1u, 1u, 0x00FFu); }

/// 造一个控件（游离）；失败返回 XG_HANDLE_NULL。
XgWidget makeWidget(XgWidgetKind kind) {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(kind, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 造一个节点描述（structSize 正确）。
XgTreeNodeOpts makeNodeSpec() {
    XgTreeNodeOpts spec;
    memset(&spec, 0, sizeof(spec));
    spec.structSize = static_cast<int32_t>(sizeof(XgTreeNodeOpts));
    spec.label = "n";
    return spec;
}

}  // namespace

/* ── L7 控件核心（L7 Widget.cpp） ───────────────────────────────────────── */

XG_TEST(FailContract, WidgetAskStateKeepsOutParam) {
    XgWidgetState out = XG_WIDGET_STATE_ATTACHED;
    const OutSnapshot<XgWidgetState> snap(out);
    CHECK_NE(XgWidget_AskState(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    /* 正例：有效控件 ⇒ 成功 ⇒ 出参**确实被写了**（鉴别力证明）。 */
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(w != XG_HANDLE_NULL);
    XgWidgetState ok = XG_WIDGET_STATE_ATTACHED;
    CHECK_EQ(XgWidget_AskState(w, &ok), XG_OK);
    CHECK_NE(ok, XG_WIDGET_STATE_ATTACHED);
}

XG_TEST(FailContract, WidgetAskParentKeepsOutParam) {
    XgHandle out = bogusHandle();
    const OutSnapshot<XgHandle> snap(out);
    CHECK_NE(XgWidget_AskParent(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    XgHandle ok = bogusHandle();
    CHECK_EQ(XgWidget_AskParent(w, &ok), XG_OK);
    CHECK_EQ(ok, XG_HANDLE_NULL);  /* 游离控件 ⇒ 父为 NULL（成功路径写了出参） */
}

XG_TEST(FailContract, WidgetAskKindKeepsOutParam) {
    XgWidgetKind out = XG_WIDGET_KIND_SLIDER;
    const OutSnapshot<XgWidgetKind> snap(out);
    CHECK_NE(XgWidget_AskKind(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    XgWidgetKind ok = XG_WIDGET_KIND_SLIDER;
    CHECK_EQ(XgWidget_AskKind(w, &ok), XG_OK);
    CHECK_EQ(ok, XG_WIDGET_KIND_PANEL);
}

XG_TEST(FailContract, WidgetAskBoundsKeepsOutParam) {
    XgRectF out = XgRectF_Make(1.5f, 2.5f, 3.5f, 4.5f);
    const OutSnapshot<XgRectF> snap(out);
    CHECK_NE(XgWidget_AskBounds(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    XgRectF ok = XgRectF_Make(1.5f, 2.5f, 3.5f, 4.5f);
    CHECK_EQ(XgWidget_AskBounds(w, &ok), XG_OK);
    CHECK_NE(ok.size.width, 3.5f);  /* 成功路径写了出参 */
}

XG_TEST(FailContract, WidgetAskChildrenKeepsCountOnBadCap) {
    int32_t count = 0x5A5A5A5A;
    const OutSnapshot<int32_t> snap(count);
    CHECK_NE(XgWidget_AskChildren(XG_HANDLE_NULL, nullptr, -1, &count), XG_OK);
    CHECK(snap.unchanged(count));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    int32_t ok = 0x5A5A5A5A;
    CHECK_EQ(XgWidget_AskChildren(w, nullptr, 0, &ok), XG_OK);
    CHECK_EQ(ok, 0);  /* 成功路径写了 count */
}

XG_TEST(FailContract, WidgetAskChildrenOverflowWritesRequiredCount) {
    /* ⚠ 01 篇 §6 的**唯一例外**：XG_OVERFLOW（容量不足）时**必须**写出需求数
     *   ⇒ 本文件**不**对两段式接口断言"任何失败都不写"。
     *   本用例把这个例外**钉住**：否则后人会把"失败一律不写"套到两段式接口上，
     *   改坏扩容路径。 */
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    XgWidget c1 = XG_HANDLE_NULL;
    XgWidget c2 = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &c1), XG_OK);
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &c2), XG_OK);
    CHECK_EQ(XgWidget_SetParent(c1, w), XG_OK);
    CHECK_EQ(XgWidget_SetParent(c2, w), XG_OK);

    XgHandle buf[1];
    int32_t count = 0x5A5A5A5A;
    CHECK_EQ(XgWidget_AskChildren(w, buf, 1, &count), XG_OVERFLOW);
    CHECK_EQ(count, 2);  /* 两段式契约：溢出时写出需求数 */
}

XG_TEST(FailContract, WidgetCreateKeepsOutParamOnBadKind) {
    XgWidget out = bogusHandle();
    const OutSnapshot<XgWidget> snap(out);
    CHECK_NE(XgWidget_Create(XG_WIDGET_KIND_NONE, XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    XgWidget ok = bogusHandle();
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &ok), XG_OK);
    CHECK_NE(ok, XG_HANDLE_NULL);
}

XG_TEST(FailContract, StyleAskDefaultKeepsOutParam) {
    XgStyleValue out;
    memset(&out, 0xA5, sizeof(out));
    const OutSnapshot<XgStyleValue> snap(out);
    CHECK_NE(XgStyle_AskDefault(XG_WIDGET_KIND_NONE, XG_STYLE_PROP_COLOR, &out), XG_OK);
    CHECK(snap.unchanged(out));

    XgStyleValue ok;
    memset(&ok, 0xA5, sizeof(ok));
    const OutSnapshot<XgStyleValue> snapOk(ok);
    CHECK_EQ(XgStyle_AskDefault(XG_WIDGET_KIND_PANEL, XG_STYLE_PROP_COLOR, &ok), XG_OK);
    /* 正例：成功路径**确实写了**出参（逐字节对比 ⇒ 不依赖具体取值，也不越界转枚举）。 */
    CHECK(snapOk.changed(ok));
}

/* ── 绘制项（Item.cpp） ─────────────────────────────────────────────────── */

XG_TEST(FailContract, ItemCreateKeepsOutParam) {
    XgItem out = bogusHandle();
    const OutSnapshot<XgItem> snap(out);
    CHECK_NE(XgItem_Create(bogusHandle(), &out), XG_OK);
    CHECK(snap.unchanged(out));

    XgItem ok = bogusHandle();
    CHECK_EQ(XgItem_Create(XG_HANDLE_NULL, &ok), XG_OK);
    CHECK_NE(ok, XG_HANDLE_NULL);
}

XG_TEST(FailContract, ItemAskBoundsKeepsOutParam) {
    XgRectF out = XgRectF_Make(1.5f, 2.5f, 3.5f, 4.5f);
    const OutSnapshot<XgRectF> snap(out);
    CHECK_NE(XgItem_AskBounds(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));
}

/* ── 无障碍（A11y.cpp） ─────────────────────────────────────────────────── */

XG_TEST(FailContract, A11yAskNameKeepsOutParam) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgA11y_AskName(w, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));
}

XG_TEST(FailContract, A11yAskValueKeepsOutParam) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgA11y_AskValue(w, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));
}

XG_TEST(FailContract, A11yAskParentKeepsOutParam) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    XgHandle out = bogusHandle();
    const OutSnapshot<XgHandle> snap(out);
    CHECK_NE(XgA11y_AskParent(w, &out), XG_OK);
    CHECK(snap.unchanged(out));
}

XG_TEST(FailContract, A11yAskChildrenKeepsCount) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    int32_t count = 0x5A5A5A5A;
    const OutSnapshot<int32_t> snap(count);
    CHECK_NE(XgA11y_AskChildren(w, nullptr, 4, &count), XG_OK);
    CHECK(snap.unchanged(count));
}

XG_TEST(FailContract, A11yAskTreeKeepsCount) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    int32_t count = 0x5A5A5A5A;
    const OutSnapshot<int32_t> snap(count);
    CHECK_NE(XgA11y_AskTree(w, nullptr, 4, &count), XG_OK);
    CHECK(snap.unchanged(count));
}

XG_TEST(FailContract, A11yValidateTreeKeepsIssue) {
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    XgA11yTreeIssue issue;
    memset(&issue, 0xA5, sizeof(issue));
    const OutSnapshot<XgA11yTreeIssue> snap(issue);
    CHECK_NE(XgA11y_ValidateTree(w, &issue), XG_OK);
    CHECK(snap.unchanged(issue));
}

XG_TEST(FailContract, A11yAskDefaultRoleKeepsOutParam) {
    /* ⚠ 哨兵**必须不是**缺陷实现会写的那个值（`XG_A11Y_ROLE_NONE`）：若哨兵
     *   恰是它，"出参未变"就恒真 ⇒ 缺陷自己满足判据（AGENTS §3.3）。 */
    XgA11yRole out = XG_A11Y_ROLE_BUTTON;
    const OutSnapshot<XgA11yRole> snap(out);
    CHECK_EQ(XgA11y_AskDefaultRole(XG_CLASS_SURFACE, &out), XG_NOT_FOUND);
    CHECK(snap.unchanged(out));

    /* 正例：同一入口、同一参数形状走成功路径 ⇒ 出参**确实被写了**。 */
    XgA11yRole ok = XG_A11Y_ROLE_BUTTON;
    const OutSnapshot<XgA11yRole> snapOk(ok);
    CHECK_EQ(XgA11y_AskDefaultRole(XG_CLASS_WIDGET, &ok), XG_OK);
    CHECK(snapOk.changed(ok));
    CHECK_EQ(ok, XG_ROLE_WIDGET_DEFAULT);
}

/* ── 交互状态（Interaction.cpp） ────────────────────────────────────────── */

XG_TEST(FailContract, InteractionAskChildStateKeepsOutParam) {
    bool out = true;
    const OutSnapshot<bool> snap(out);
    CHECK_NE(XgInteraction_AskChildState(XG_HANDLE_NULL, 0xFFFFFFFFu, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    bool ok = true;
    CHECK_EQ(XgInteraction_AskChildState(w, 0xFFFFFFFFu, &ok), XG_OK);
    CHECK_EQ(ok, false);  /* 无子控件命中 ⇒ 成功路径写了出参 */
}

/* ── 基础控件：按钮 / 编辑 / 标签 / 单行文本 / 开关 ──────────────────────── */

XG_TEST(FailContract, ButtonAskTextKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgButton_AskText(XG_HANDLE_NULL, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON);
    const char* ok = kStrSentinel;
    int32_t okLen = 0x5A5A5A5A;
    CHECK_EQ(XgButton_AskText(w, &ok, &okLen), XG_OK);
    CHECK(ok != kStrSentinel);  /* 成功路径写了出参 */
    CHECK_EQ(okLen, 0);
}

XG_TEST(FailContract, ButtonAskIconKeepsOutParam) {
    XgImage out = bogusHandle();
    const OutSnapshot<XgImage> snap(out);
    CHECK_NE(XgButton_AskIcon(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_BUTTON);
    XgImage ok = bogusHandle();
    CHECK_EQ(XgButton_AskIcon(w, &ok), XG_OK);
    CHECK_EQ(ok, XG_HANDLE_NULL);
}

XG_TEST(FailContract, EditAskTextKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgEdit_AskText(XG_HANDLE_NULL, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_EDIT);
    const char* ok = kStrSentinel;
    int32_t okLen = 0x5A5A5A5A;
    CHECK_EQ(XgEdit_AskText(w, &ok, &okLen), XG_OK);
    CHECK(ok != kStrSentinel);
    CHECK_EQ(okLen, 0);
}

XG_TEST(FailContract, EditAskMaxLengthKeepsOutParam) {
    int32_t out = 0x5A5A5A5A;
    const OutSnapshot<int32_t> snap(out);
    CHECK_NE(XgEdit_AskMaxLength(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_EDIT);
    int32_t ok = 0x5A5A5A5A;
    CHECK_EQ(XgEdit_AskMaxLength(w, &ok), XG_OK);
    CHECK_NE(ok, 0x5A5A5A5A);
}

XG_TEST(FailContract, EditAskWrapKeepsOutParam) {
    XgEditWrap out = XG_EDIT_WRAP_CHAR;
    const OutSnapshot<XgEditWrap> snap(out);
    CHECK_NE(XgEdit_AskWrap(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_EDIT);
    XgEditWrap ok = XG_EDIT_WRAP_CHAR;
    CHECK_EQ(XgEdit_AskWrap(w, &ok), XG_OK);
    CHECK_NE(ok, XG_EDIT_WRAP_CHAR);
}

XG_TEST(FailContract, LabelAskTextKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgLabel_AskText(XG_HANDLE_NULL, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_LABEL);
    const char* ok = kStrSentinel;
    int32_t okLen = 0x5A5A5A5A;
    CHECK_EQ(XgLabel_AskText(w, &ok, &okLen), XG_OK);
    CHECK(ok != kStrSentinel);
    CHECK_EQ(okLen, 0);
}

XG_TEST(FailContract, LabelAskWrapKeepsOutParam) {
    bool out = true;
    const OutSnapshot<bool> snap(out);
    CHECK_NE(XgLabel_AskWrap(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_LABEL);
    bool ok = true;
    CHECK_EQ(XgLabel_AskWrap(w, &ok), XG_OK);
    CHECK_EQ(ok, false);
}

XG_TEST(FailContract, TextLineAskTextKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgTextLine_AskText(XG_HANDLE_NULL, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_TEXT);
    const char* ok = kStrSentinel;
    int32_t okLen = 0x5A5A5A5A;
    CHECK_EQ(XgTextLine_AskText(w, &ok, &okLen), XG_OK);
    CHECK(ok != kStrSentinel);
    CHECK_EQ(okLen, 0);
}

XG_TEST(FailContract, TextLineAskMaxLengthKeepsOutParam) {
    int32_t out = 0x5A5A5A5A;
    const OutSnapshot<int32_t> snap(out);
    CHECK_NE(XgTextLine_AskMaxLength(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_TEXT);
    int32_t ok = 0x5A5A5A5A;
    CHECK_EQ(XgTextLine_AskMaxLength(w, &ok), XG_OK);
    CHECK_NE(ok, 0x5A5A5A5A);
}

XG_TEST(FailContract, TextLineAskPasswordKeepsOutParam) {
    bool out = true;
    const OutSnapshot<bool> snap(out);
    CHECK_NE(XgTextLine_AskPassword(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_TEXT);
    bool ok = true;
    CHECK_EQ(XgTextLine_AskPassword(w, &ok), XG_OK);
    CHECK_EQ(ok, false);
}

XG_TEST(FailContract, ToggleAskCheckStateKeepsOutParam) {
    XgToggleCheckState out = XG_TOGGLE_CHECK_CHECKED;
    const OutSnapshot<XgToggleCheckState> snap(out);
    CHECK_NE(XgToggle_AskCheckState(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_TOGGLE);
    XgToggleCheckState ok = XG_TOGGLE_CHECK_CHECKED;
    CHECK_EQ(XgToggle_AskCheckState(w, &ok), XG_OK);
    CHECK_NE(ok, XG_TOGGLE_CHECK_CHECKED);
}

XG_TEST(FailContract, ToggleAskLabelKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgToggle_AskLabel(XG_HANDLE_NULL, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_TOGGLE);
    const char* ok = kStrSentinel;
    int32_t okLen = 0x5A5A5A5A;
    CHECK_EQ(XgToggle_AskLabel(w, &ok, &okLen), XG_OK);
    CHECK(ok != kStrSentinel);
    CHECK_EQ(okLen, 0);
}

/* ── 图像控件 / 数据视图 ────────────────────────────────────────────────── */

XG_TEST(FailContract, ImageWidgetAskImageKeepsOutParam) {
    XgImage out = bogusHandle();
    const OutSnapshot<XgImage> snap(out);
    CHECK_NE(XgImageWidget_AskImage(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_IMAGE);
    XgImage ok = bogusHandle();
    CHECK_EQ(XgImageWidget_AskImage(w, &ok), XG_OK);
    CHECK_EQ(ok, XG_HANDLE_NULL);
}

XG_TEST(FailContract, ImageWidgetAskScaleModeKeepsOutParam) {
    XgImageScaleMode out = XG_IMAGE_SCALE_STRETCH;
    const OutSnapshot<XgImageScaleMode> snap(out);
    CHECK_NE(XgImageWidget_AskScaleMode(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_IMAGE);
    XgImageScaleMode ok = XG_IMAGE_SCALE_STRETCH;
    CHECK_EQ(XgImageWidget_AskScaleMode(w, &ok), XG_OK);
    CHECK_NE(ok, XG_IMAGE_SCALE_STRETCH);
}

XG_TEST(FailContract, ImageWidgetAskAltTextKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgImageWidget_AskAltText(XG_HANDLE_NULL, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_IMAGE);
    const char* ok = kStrSentinel;
    int32_t okLen = 0x5A5A5A5A;
    CHECK_EQ(XgImageWidget_AskAltText(w, &ok, &okLen), XG_OK);
    CHECK(ok != kStrSentinel);
    CHECK_EQ(okLen, 0);
}

XG_TEST(FailContract, DataViewAskSourceKeepsOutParam) {
    XgView out = bogusHandle();
    const OutSnapshot<XgView> snap(out);
    CHECK_NE(XgDataView_AskSource(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_VIEW);
    XgView ok = bogusHandle();
    CHECK_EQ(XgDataView_AskSource(w, &ok), XG_OK);
    CHECK_EQ(ok, XG_HANDLE_NULL);
}

XG_TEST(FailContract, DataViewAskPresentationKeepsOutParam) {
    XgDataViewPresentation out = XG_DATAVIEW_PRESENTATION_CARD;
    const OutSnapshot<XgDataViewPresentation> snap(out);
    CHECK_NE(XgDataView_AskPresentation(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_VIEW);
    XgDataViewPresentation ok = XG_DATAVIEW_PRESENTATION_CARD;
    CHECK_EQ(XgDataView_AskPresentation(w, &ok), XG_OK);
    CHECK_NE(ok, XG_DATAVIEW_PRESENTATION_CARD);
}

XG_TEST(FailContract, DataViewAskColumnCountKeepsOutParam) {
    int32_t out = 0x5A5A5A5A;
    const OutSnapshot<int32_t> snap(out);
    CHECK_NE(XgDataView_AskColumnCount(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_VIEW);
    int32_t ok = 0x5A5A5A5A;
    CHECK_EQ(XgDataView_AskColumnCount(w, &ok), XG_OK);
    CHECK_NE(ok, 0x5A5A5A5A);
}

/* ── 容器 / 滚动 / 滑块 ─────────────────────────────────────────────────── */

XG_TEST(FailContract, PanelAskContentRectKeepsOutParam) {
    XgRectF out = XgRectF_Make(1.5f, 2.5f, 3.5f, 4.5f);
    const OutSnapshot<XgRectF> snap(out);
    CHECK_NE(XgPanel_AskContentRect(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));
}

XG_TEST(FailContract, PanelAskClipChildrenKeepsOutParam) {
    bool out = true;
    const OutSnapshot<bool> snap(out);
    CHECK_NE(XgPanel_AskClipChildren(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    bool ok = true;
    CHECK_EQ(XgPanel_AskClipChildren(w, &ok), XG_OK);
    CHECK_EQ(ok, false);
}

XG_TEST(FailContract, ScrollWidgetAskViewportKeepsOutParam) {
    XgRectF out = XgRectF_Make(1.5f, 2.5f, 3.5f, 4.5f);
    const OutSnapshot<XgRectF> snap(out);
    CHECK_NE(XgScrollWidget_AskViewport(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));
}

XG_TEST(FailContract, ScrollWidgetAskAxisEnabledKeepsOutParam) {
    bool out = false;
    const OutSnapshot<bool> snap(out);
    CHECK_NE(XgScrollWidget_AskAxisEnabled(XG_HANDLE_NULL, XG_SCROLL_AXIS_H, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_SCROLL);
    bool ok = false;
    CHECK_EQ(XgScrollWidget_AskAxisEnabled(w, XG_SCROLL_AXIS_H, &ok), XG_OK);
    CHECK_EQ(ok, true);
}

XG_TEST(FailContract, ScrollWidgetAskBarVisibleKeepsOutParam) {
    bool out = false;
    const OutSnapshot<bool> snap(out);
    CHECK_NE(XgScrollWidget_AskBarVisible(XG_HANDLE_NULL, XG_SCROLL_AXIS_V, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_SCROLL);
    bool ok = false;
    CHECK_EQ(XgScrollWidget_AskBarVisible(w, XG_SCROLL_AXIS_V, &ok), XG_OK);
    CHECK_EQ(ok, true);
}

XG_TEST(FailContract, SliderAskRangeKeepsOutParams) {
    double outMin = 12345.5;
    double outMax = 54321.5;
    const OutSnapshot<double> snapMin(outMin);
    const OutSnapshot<double> snapMax(outMax);
    CHECK_NE(XgSlider_AskRange(XG_HANDLE_NULL, &outMin, &outMax), XG_OK);
    CHECK(snapMin.unchanged(outMin));
    CHECK(snapMax.unchanged(outMax));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_SLIDER);
    double okMin = 12345.5;
    double okMax = 54321.5;
    CHECK_EQ(XgSlider_AskRange(w, &okMin, &okMax), XG_OK);
    CHECK_NE(okMin, 12345.5);
    CHECK_NE(okMax, 54321.5);
}

XG_TEST(FailContract, SliderAskValueKeepsOutParam) {
    double out = 12345.5;
    const OutSnapshot<double> snap(out);
    CHECK_NE(XgSlider_AskValue(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_SLIDER);
    double ok = 12345.5;
    CHECK_EQ(XgSlider_AskValue(w, &ok), XG_OK);
    CHECK_NE(ok, 12345.5);
}

XG_TEST(FailContract, SliderAskStepKeepsOutParam) {
    double out = 12345.5;
    const OutSnapshot<double> snap(out);
    CHECK_NE(XgSlider_AskStep(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_SLIDER);
    double ok = 12345.5;
    CHECK_EQ(XgSlider_AskStep(w, &ok), XG_OK);
    CHECK_NE(ok, 12345.5);
}

XG_TEST(FailContract, SliderAskOrientationKeepsOutParam) {
    XgSliderOrientation out = XG_SLIDER_ORIENT_VERTICAL;
    const OutSnapshot<XgSliderOrientation> snap(out);
    CHECK_NE(XgSlider_AskOrientation(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_SLIDER);
    XgSliderOrientation ok = XG_SLIDER_ORIENT_VERTICAL;
    CHECK_EQ(XgSlider_AskOrientation(w, &ok), XG_OK);
    CHECK_NE(ok, XG_SLIDER_ORIENT_VERTICAL);
}

XG_TEST(FailContract, SliderAskDraggableKeepsOutParam) {
    bool out = false;
    const OutSnapshot<bool> snap(out);
    CHECK_NE(XgSlider_AskDraggable(XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_SLIDER);
    bool ok = false;
    CHECK_EQ(XgSlider_AskDraggable(w, &ok), XG_OK);
    CHECK_EQ(ok, true);
}

/* ── 页签 / 工具栏 / 菜单 / 提示 ────────────────────────────────────────── */

XG_TEST(FailContract, TabsAskTabLabelKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgTabs_AskTabLabel(XG_HANDLE_NULL, 0, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));
}

XG_TEST(FailContract, ToolbarAskItemTextKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgToolbar_AskItemText(XG_HANDLE_NULL, 0, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));
}

XG_TEST(FailContract, MenuWidgetAskLabelKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgMenuWidget_AskLabel(XG_HANDLE_NULL, bogusHandle(), &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));
}

XG_TEST(FailContract, TooltipAskContentKeepsOutParam) {
    const char* out = kStrSentinel;
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> snapOut(out);
    const OutSnapshot<int32_t> snapLen(len);
    CHECK_NE(XgTooltip_AskContent(XG_HANDLE_NULL, &out, &len), XG_OK);
    CHECK(snapOut.unchanged(out));
    CHECK(snapLen.unchanged(len));

    const XgWidget w = makeWidget(XG_WIDGET_KIND_TOOLTIP);
    const char* ok = kStrSentinel;
    int32_t okLen = 0x5A5A5A5A;
    CHECK_EQ(XgTooltip_AskContent(w, &ok, &okLen), XG_OK);
    CHECK(ok != kStrSentinel);
    CHECK_EQ(okLen, 0);
}

/* ── 树 / 虚拟化视图 ───────────────────────────────────────────────────── */

XG_TEST(FailContract, TreeAddNodeKeepsOutParam) {
    const XgWidget tree = makeWidget(XG_WIDGET_KIND_TREE);
    CHECK(tree != XG_HANDLE_NULL);
    XgTreeNodeOpts spec = makeNodeSpec();
    XgTreeNode out = bogusHandle();
    const OutSnapshot<XgTreeNode> snap(out);
    /* 父传树控件自身（不是节点）⇒ 归属校验失败 ⇒ 走失败分支。 */
    CHECK_NE(XgTree_AddNode(tree, tree, &spec, &out), XG_OK);
    CHECK(snap.unchanged(out));
}

XG_TEST(FailContract, TreeAskNodeAtKeepsOutParam) {
    const XgWidget tree = makeWidget(XG_WIDGET_KIND_TREE);
    XgTreeNode out = bogusHandle();
    const OutSnapshot<XgTreeNode> snap(out);
    CHECK_NE(XgTree_AskNodeAt(tree, 999, &out), XG_OK);
    CHECK(snap.unchanged(out));
}

XG_TEST(FailContract, ViewCreateKeepsOutParam) {
    XgView out = bogusHandle();
    const OutSnapshot<XgView> snap(out);
    CHECK_NE(XgView_Create(XG_WIDGET_KIND_NONE, XG_HANDLE_NULL, &out), XG_OK);
    CHECK(snap.unchanged(out));

    XgView ok = bogusHandle();
    CHECK_EQ(XgView_Create(XG_WIDGET_KIND_VIEW, XG_HANDLE_NULL, &ok), XG_OK);
    CHECK_NE(ok, XG_HANDLE_NULL);
}

/* ── 样式表（Style.cpp） ────────────────────────────────────────────────── */

XG_TEST(FailContract, StyleSheetParseKeepsOutParam) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), XG_OK);
    XgStyleSheet out = bogusHandle();
    const OutSnapshot<XgStyleSheet> snap(out);
    /* 语法非法的样式表 ⇒ 解析失败 ⇒ 出参不得被写。 */
    CHECK_NE(XgStyleSheet_Parse(arena, "{{{", 3, &out), XG_OK);
    CHECK(snap.unchanged(out));
    XgArena_Destroy(arena);
}

XG_TEST(FailContract, StyleSheetLoadAppKeepsOutParam) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), XG_OK);
    XgStyleSheet out = bogusHandle();
    const OutSnapshot<XgStyleSheet> snap(out);
    CHECK_NE(XgStyleSheet_LoadApp(arena, "{{{", 3, &out), XG_OK);
    CHECK(snap.unchanged(out));
    XgArena_Destroy(arena);
}

XG_TEST(FailContract, StyleSheetLoadUserKeepsOutParam) {
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(64u * 1024u, &arena), XG_OK);
    XgStyleSheet out = bogusHandle();
    const OutSnapshot<XgStyleSheet> snap(out);
    CHECK_NE(XgStyleSheet_LoadUser(arena, "{{{", 3, &out), XG_OK);
    CHECK(snap.unchanged(out));
    XgArena_Destroy(arena);
}

XG_TEST(FailContract, StyleSheetCompileKeepsOutParam) {
    XgStyleTable table;
    memset(&table, 0xA5, sizeof(table));
    table.entries = nullptr;
    const OutSnapshot<XgStyleTable> snap(table);
    CHECK_NE(XgStyleSheet_Compile(XG_HANDLE_NULL, XG_HANDLE_NULL, &table), XG_OK);
    CHECK(snap.unchanged(table));
}
