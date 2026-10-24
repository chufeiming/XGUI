/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestE0OutParam.cpp
 *  模块:   tests（单元测试） / widget（E0 失败契约）
 *  职责:   L7 控件层「失败不写出参（E0 通则）」的契约钉子测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      本文件钉住的是 **E0 通则**（AGENTS §3.2 / 01 篇 §6）：**普通失败必须不写
 *      出参** —— 失败时出参**逐字节**保持调用方传入的原样。E0 的判据是「逐字节
 *      未变」，**不是**「出参等于某个默认值」：后者正是缺陷本身的形态（把出参置
 *      0 / 置哨兵来冒充"不写出参"）⇒ 用它当判据会让**缺陷自己满足判据**
 *      （AGENTS §3.3）⇒ 判据必须用出参的**原始字节**与调用前逐字节 memcmp 比对。
 *
 *      **覆盖的三个入口**：`XgA11y_AskRole` / `XgA11y_AskState` /
 *      `XgInteraction_AskState`。三者的失败触发点都是 `checkWidget(w)`（句柄无效）
 *      ⇒ 失败码取 XG_BAD_PARAM（空句柄）与 XG_WRONG_PARTITION（分区不符）两条路径，
 *      两条都必须不写出参（哨兵写写在 `XG_PROPAGATE` **之前**就是写在失败路径上）。
 *
 *      **每个用例都是"负例 ＋ 同形正例"**：负例断言失败后出参逐字节未变；正例用
 *      同一入口、同一参数形状走成功路径并断言**出参确实被写了**（写前/写后两份
 *      字节快照 memcmp）。正例是判据的**鉴别力证明** —— 没有它，"出参未变"可能
 *      只是因为函数压根不写（恒真）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（widget 层公共头 ＋ core/handle、core/mem、core/status）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-P0：E0 族 4 处 P0 遗漏中的控件侧 3 处钉子
 *                       ＋ 逐字节量具自检）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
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
    bool changed(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) != 0;
    }

private:
    unsigned char bytes_[sizeof(T)];
};

/// 哨兵值（**必须不是**缺陷实现会写的那个值，否则"出参未变"恒真）：
///   · `XgA11y_AskRole` 的缺陷实现会写 XG_A11Y_ROLE_NONE(0)；
///   · `XgA11y_AskState` 的缺陷实现会写 XG_A11Y_STATE_INVALID(0x80000000u)；
///   · `XgInteraction_AskState` 的缺陷实现会写 XG_STATE_NONE(0)。
/// ⇒ 三个哨兵分别取 ROLE_TOOLBAR(15) / 0x5A5A5A5A / 0x5A5A5A5A，与之皆不同。
const XgA11yRole kRoleSentinel = XG_A11Y_ROLE_TOOLBAR;
const uint32_t    kA11yStateSentinel = 0x5A5A5A5Au;
const uint32_t    kStateSentinel = 0x5A5A5A5Au;

/// 分区号不是控件分区 ⇒ 解析即 XG_WRONG_PARTITION（第二条失败路径）。
XgHandle wrongPartitionHandle() { return XgHandle_Make(1u, 1u, 0x00FFu); }

/// 造一个控件（游离）；失败返回 XG_HANDLE_NULL。
XgWidget makeWidget(XgWidgetKind kind) {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(kind, XG_HANDLE_NULL, &widget);
    return widget;
}

}  // namespace

/* ── XgA11y_AskRole ──────────────────────────────────────────────────────── */

XG_TEST(FailContractE0, A11yAskRoleKeepsOutParamOnBadHandle) {
    /* 失败路径 ①：空句柄 ⇒ checkWidget 失败 ⇒ XG_BAD_PARAM。 */
    XgA11yRole out = kRoleSentinel;
    const OutSnapshot<XgA11yRole> snap(out);
    CHECK_EQ(XgA11y_AskRole(XG_HANDLE_NULL, &out), XG_BAD_PARAM);
    CHECK(snap.unchanged(out));

    /* 失败路径 ②：分区不符 ⇒ checkWidget 失败 ⇒ XG_WRONG_PARTITION。 */
    XgA11yRole out2 = kRoleSentinel;
    const OutSnapshot<XgA11yRole> snap2(out2);
    CHECK_EQ(XgA11y_AskRole(wrongPartitionHandle(), &out2), XG_WRONG_PARTITION);
    CHECK(snap2.unchanged(out2));
}

XG_TEST(FailContractE0, A11yAskRoleWritesOutParamOnSuccess) {
    /* 正例 ①：控件已注册 ⇒ 成功路径确实写出角色（逐字节对比 ⇒ 不依赖具体取值）。 */
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(w, XG_A11Y_ROLE_BUTTON), XG_OK);

    XgA11yRole ok = kRoleSentinel;
    const OutSnapshot<XgA11yRole> snapOk(ok);
    CHECK_EQ(XgA11y_AskRole(w, &ok), XG_OK);
    CHECK(snapOk.changed(ok));
    CHECK_EQ(ok, XG_A11Y_ROLE_BUTTON);

    /* 正例 ②：控件未注册 ⇒ 成功路径写出哨兵角色 NONE（哨兵写属于**成功**路径）。 */
    const XgWidget bare = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(bare != XG_HANDLE_NULL);
    XgA11yRole ok2 = kRoleSentinel;
    const OutSnapshot<XgA11yRole> snapOk2(ok2);
    CHECK_EQ(XgA11y_AskRole(bare, &ok2), XG_OK);
    CHECK(snapOk2.changed(ok2));
    CHECK_EQ(ok2, XG_A11Y_ROLE_NONE);
}

/* ── XgA11y_AskState ─────────────────────────────────────────────────────── */

XG_TEST(FailContractE0, A11yAskStateKeepsOutParamOnBadHandle) {
    uint32_t out = kA11yStateSentinel;
    const OutSnapshot<uint32_t> snap(out);
    CHECK_EQ(XgA11y_AskState(XG_HANDLE_NULL, &out), XG_BAD_PARAM);
    CHECK(snap.unchanged(out));

    uint32_t out2 = kA11yStateSentinel;
    const OutSnapshot<uint32_t> snap2(out2);
    CHECK_EQ(XgA11y_AskState(wrongPartitionHandle(), &out2), XG_WRONG_PARTITION);
    CHECK(snap2.unchanged(out2));
}

XG_TEST(FailContractE0, A11yAskStateWritesOutParamOnSuccess) {
    /* 正例 ①：未注册 ⇒ 成功路径写出 INVALID 哨兵（哨兵写属于**成功**路径）。 */
    const XgWidget bare = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(bare != XG_HANDLE_NULL);
    uint32_t ok = kA11yStateSentinel;
    const OutSnapshot<uint32_t> snapOk(ok);
    CHECK_EQ(XgA11y_AskState(bare, &ok), XG_OK);
    CHECK(snapOk.changed(ok));
    CHECK_EQ(ok, XG_A11Y_STATE_INVALID);

    /* 正例 ②：已注册且置了 CHECKED ⇒ 成功路径写出真实可访问状态位。 */
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(w != XG_HANDLE_NULL);
    CHECK_EQ(XgA11y_Register(w, XG_A11Y_ROLE_TOGGLE), XG_OK);
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_CHECKED, true), XG_OK);
    uint32_t ok2 = kA11yStateSentinel;
    const OutSnapshot<uint32_t> snapOk2(ok2);
    CHECK_EQ(XgA11y_AskState(w, &ok2), XG_OK);
    CHECK(snapOk2.changed(ok2));
    CHECK((ok2 & XG_A11Y_STATE_CHECKED) != 0u);
}

/* ── XgInteraction_AskState ──────────────────────────────────────────────── */

XG_TEST(FailContractE0, InteractionAskStateKeepsOutParamOnBadHandle) {
    uint32_t out = kStateSentinel;
    const OutSnapshot<uint32_t> snap(out);
    CHECK_EQ(XgInteraction_AskState(XG_HANDLE_NULL, &out), XG_BAD_PARAM);
    CHECK(snap.unchanged(out));

    uint32_t out2 = kStateSentinel;
    const OutSnapshot<uint32_t> snap2(out2);
    CHECK_EQ(XgInteraction_AskState(wrongPartitionHandle(), &out2), XG_WRONG_PARTITION);
    CHECK(snap2.unchanged(out2));
}

XG_TEST(FailContractE0, InteractionAskStateWritesOutParamOnSuccess) {
    /* 正例 ①：新建控件无交互条目 ⇒ 成功路径写出 NONE（哨兵写属于**成功**路径）。 */
    const XgWidget w = makeWidget(XG_WIDGET_KIND_PANEL);
    CHECK(w != XG_HANDLE_NULL);
    uint32_t ok = kStateSentinel;
    const OutSnapshot<uint32_t> snapOk(ok);
    CHECK_EQ(XgInteraction_AskState(w, &ok), XG_OK);
    CHECK(snapOk.changed(ok));
    CHECK_EQ(ok, XG_STATE_NONE);

    /* 正例 ②：置了 CHECKED ⇒ 成功路径写出真实状态位（证明写的是"状态"不是常量）。 */
    CHECK_EQ(XgInteraction_SetState(w, XG_STATE_CHECKED, true), XG_OK);
    uint32_t ok2 = kStateSentinel;
    const OutSnapshot<uint32_t> snapOk2(ok2);
    CHECK_EQ(XgInteraction_AskState(w, &ok2), XG_OK);
    CHECK(snapOk2.changed(ok2));
    CHECK((ok2 & XG_STATE_CHECKED) != 0u);
}

/* ── 量具自检：逐字节比对本身必须能分辨"写了 / 没写" ────────────────────── */

XG_TEST(FailContractE0, ByteCompareDetectsChange) {
    /* ★ 没有这一条，"出参未变"可能只是**量具恒真**（比对器坏了也判绿）⇒
     *   这里对**已改**的缓冲区做一次比对，必须报告"变了" ⇒ 量具有鉴别力。 */
    uint32_t buf = 0x5A5A5A5Au;
    const OutSnapshot<uint32_t> snap(buf);
    CHECK(snap.unchanged(buf));       /* 没动 ⇒ 报"未变" */
    CHECK(!snap.changed(buf));        /* 没动 ⇒ 不得报"变了" */
    buf = 0x5A5A5A5Bu;                /* 改一个字节 */
    CHECK(!snap.unchanged(buf));      /* 动了 ⇒ 必须报"变了"（量具有鉴别力） */
    CHECK(snap.changed(buf));
}
