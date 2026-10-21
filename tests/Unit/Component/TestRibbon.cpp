/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestRibbon.cpp
 *  模块:   tests（单元测试） / component / ribbon（功能区组件）
 *  职责:   功能区组件的单元测试：树结构、命令状态绑定、溢出折叠、条目可见性与错误路径
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **链库形态**：本测试**只包含组件公共头**（`Component/Ribbon/Ribbon.h`），
 *      实现由可选库 `xgui_component` 提供，测试目标链接该库 ⇒ 测试跑的就是宿主
 *      将来链接的**那一份库产物**。
 *      ⚠ **不得回退为"直接包含实现 .cpp"**：那样"库没被构建 / 没进链接行 / 某个
 *      TU 编不过"这类缺陷**测不出来**（用例照样全绿）——即"门禁在跑，但它跑的
 *      不是那个东西"。链接形态的有效性判据是"故意改库实现 ⇒ 测试必须变红"。
 *
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同入口同
 *      形状的正例**——同一入口、同一参数形状，只把"非法值"换成"合法值"，断言
 *      正例成功且**状态确实变了**（条目数 / 状态位 / 调用计数）。
 *------------------------------------------------------------------------------
 *  依赖:   xgtest（断言与用例注册）、xgui_component（可选库：提供功能区实现）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-21  rev2  改为链库形态：只含公共头，实现由 xgui_component 提供
 *      2026-10-21  rev3  补条目可见性用例（覆盖此前无直接用例的 XgRibbon_SetItemVisible）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdio.h>
#include <string.h>

#include "Component/Ribbon/Ribbon.h"

#include <thread>

namespace {

/// 命令回调的调用计数（负例用它证明"没有触发任何命令"）。
int gTriggerCount = 0;

/// 最后一次触发的命令 id。
char gLastCommand[XG_RIBBON_ID_MAX] = {0};

/// 记录一次命令触发。
XgStatus recordTrigger(const char* commandId, const char* itemId, void* user) {
    (void)itemId;
    (void)user;
    ++gTriggerCount;
    snprintf(gLastCommand, sizeof(gLastCommand), "%s", commandId != nullptr ? commandId : "");
    return XG_OK;
}

/// 造一个"标签页 + 分组 + 一个按钮条目"的功能区。
XgRibbon* makeRibbon() {
    XgRibbon* ribbon = nullptr;
    if (XgRibbon_Create(&ribbon) != XG_OK) {
        return nullptr;
    }
    if (XgRibbon_AddTab(ribbon, "tab.main", "主选项卡") != XG_OK
        || XgRibbon_AddGroup(ribbon, "tab.main", "grp.clip", "剪贴板") != XG_OK
        || XgRibbon_AddItem(ribbon, "grp.clip", "item.copy", "复制", XG_RIBBON_ITEM_BUTTON,
                            "cmd.copy") != XG_OK) {
        XgRibbon_Destroy(ribbon);
        return nullptr;
    }
    return ribbon;
}

}  // namespace

XG_TEST(ComponentRibbon, TreeAndCounts) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    XgRibbonCounts counts;
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgRibbon_AskCounts(ribbon, &counts), XG_OK);
    CHECK_EQ(counts.tabCount, 1);
    CHECK_EQ(counts.groupCount, 1);
    CHECK_EQ(counts.itemCount, 1);

    XgRibbonItemState state;
    memset(&state, 0, sizeof(state));
    CHECK_EQ(XgRibbon_AskItemState(ribbon, "item.copy", &state), XG_OK);
    CHECK_EQ(static_cast<int32_t>(state.kind), static_cast<int32_t>(XG_RIBBON_ITEM_BUTTON));
    CHECK(state.enabled);
    CHECK(!state.checked);
    CHECK(state.visible);
    CHECK(strcmp(state.commandId, "cmd.copy") == 0);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, DuplicateTabRejected) {
    XgRibbon* ribbon = nullptr;
    CHECK_EQ(XgRibbon_Create(&ribbon), XG_OK);
    if (ribbon == nullptr) {
        return;
    }
    /* 正例：首个标签页加入成功，计数为 1 */
    CHECK_EQ(XgRibbon_AddTab(ribbon, "tab.a", "A"), XG_OK);
    XgRibbonCounts counts;
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgRibbon_AskCounts(ribbon, &counts), XG_OK);
    CHECK_EQ(counts.tabCount, 1);

    /* 负例：同名标签页被拒，且**条目数不变** */
    CHECK_EQ(XgRibbon_AddTab(ribbon, "tab.a", "A2"), XG_ALREADY_EXISTS);
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgRibbon_AskCounts(ribbon, &counts), XG_OK);
    CHECK_EQ(counts.tabCount, 1);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, DuplicateItemRejected) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    /* 正例：同形状的合法条目加入成功，条目数 +1 */
    CHECK_EQ(XgRibbon_AddItem(ribbon, "grp.clip", "item.paste", "粘贴", XG_RIBBON_ITEM_BUTTON,
                              "cmd.paste"), XG_OK);
    XgRibbonCounts counts;
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgRibbon_AskCounts(ribbon, &counts), XG_OK);
    CHECK_EQ(counts.itemCount, 2);

    /* 负例：同 id 再次加入被拒，且**条目数不变** */
    CHECK_EQ(XgRibbon_AddItem(ribbon, "grp.clip", "item.paste", "粘贴2", XG_RIBBON_ITEM_BUTTON,
                              "cmd.paste"), XG_ALREADY_EXISTS);
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgRibbon_AskCounts(ribbon, &counts), XG_OK);
    CHECK_EQ(counts.itemCount, 2);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, UnknownGroupRejected) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    /* 正例：往存在的分组加条目成功 */
    CHECK_EQ(XgRibbon_AddItem(ribbon, "grp.clip", "item.ok", "OK", XG_RIBBON_ITEM_BUTTON,
                              "cmd.ok"), XG_OK);
    XgRibbonCounts counts;
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgRibbon_AskCounts(ribbon, &counts), XG_OK);
    CHECK_EQ(counts.itemCount, 2);

    /* 负例：往不存在的分组加条目被拒，且**条目数不变** */
    CHECK_EQ(XgRibbon_AddItem(ribbon, "grp.nope", "item.bad", "BAD", XG_RIBBON_ITEM_BUTTON,
                              "cmd.bad"), XG_NOT_FOUND);
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgRibbon_AskCounts(ribbon, &counts), XG_OK);
    CHECK_EQ(counts.itemCount, 2);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, CommandEnabledBinding) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    /* 正例：命令被禁用 ⇒ 条目随之禁用 */
    CHECK_EQ(XgRibbon_SetCommandEnabled(ribbon, "cmd.copy", false), XG_OK);
    XgRibbonItemState state;
    memset(&state, 0, sizeof(state));
    CHECK_EQ(XgRibbon_AskItemState(ribbon, "item.copy", &state), XG_OK);
    CHECK(!state.enabled);

    /* 负例：未知命令被拒，且**既有条目状态不变***/
    CHECK_EQ(XgRibbon_SetCommandEnabled(ribbon, "cmd.unknown", true), XG_NOT_FOUND);
    memset(&state, 0, sizeof(state));
    CHECK_EQ(XgRibbon_AskItemState(ribbon, "item.copy", &state), XG_OK);
    CHECK(!state.enabled);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, CommandCheckedOnlyForToggle) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    CHECK_EQ(XgRibbon_AddItem(ribbon, "grp.clip", "item.bold", "加粗", XG_RIBBON_ITEM_TOGGLE,
                              "cmd.bold"), XG_OK);
    /* 正例：开关命令可置勾选 */
    CHECK_EQ(XgRibbon_SetCommandChecked(ribbon, "cmd.bold", true), XG_OK);
    XgRibbonItemState state;
    memset(&state, 0, sizeof(state));
    CHECK_EQ(XgRibbon_AskItemState(ribbon, "item.bold", &state), XG_OK);
    CHECK(state.checked);

    /* 负例：按钮命令无勾选语义 ⇒ 报错且**勾选位不变***/
    CHECK_EQ(XgRibbon_SetCommandChecked(ribbon, "cmd.copy", true), XG_BAD_PARAM);
    memset(&state, 0, sizeof(state));
    CHECK_EQ(XgRibbon_AskItemState(ribbon, "item.copy", &state), XG_OK);
    CHECK(!state.checked);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, TriggerCallsHandler) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    gTriggerCount = 0;
    memset(gLastCommand, 0, sizeof(gLastCommand));
    CHECK_EQ(XgRibbon_SetCommandHandler(ribbon, &recordTrigger, nullptr), XG_OK);

    /* 正例：触发按钮 ⇒ 回调被调用一次，命令 id 正确 */
    CHECK_EQ(XgRibbon_Trigger(ribbon, "item.copy"), XG_OK);
    CHECK_EQ(gTriggerCount, 1);
    CHECK(strcmp(gLastCommand, "cmd.copy") == 0);

    /* 负例 1：未知条目 ⇒ 报错且**调用计数不变** */
    CHECK_EQ(XgRibbon_Trigger(ribbon, "item.nope"), XG_NOT_FOUND);
    CHECK_EQ(gTriggerCount, 1);

    /* 负例 2：禁用条目 ⇒ XG_BUSY 且**调用计数不变** */
    CHECK_EQ(XgRibbon_SetCommandEnabled(ribbon, "cmd.copy", false), XG_OK);
    CHECK_EQ(XgRibbon_Trigger(ribbon, "item.copy"), XG_BUSY);
    CHECK_EQ(gTriggerCount, 1);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, OverflowFolding) {
    XgRibbon* ribbon = nullptr;
    CHECK_EQ(XgRibbon_Create(&ribbon), XG_OK);
    if (ribbon == nullptr) {
        return;
    }
    CHECK_EQ(XgRibbon_AddTab(ribbon, "tab", "T"), XG_OK);
    CHECK_EQ(XgRibbon_AddGroup(ribbon, "tab", "g1", "G1"), XG_OK);
    CHECK_EQ(XgRibbon_AddGroup(ribbon, "tab", "g2", "G2"), XG_OK);
    CHECK_EQ(XgRibbon_AddGroup(ribbon, "tab", "g3", "G3"), XG_OK);
    CHECK_EQ(XgRibbon_SetGroupWidth(ribbon, "g1", 100.0f), XG_OK);
    CHECK_EQ(XgRibbon_SetGroupWidth(ribbon, "g2", 100.0f), XG_OK);
    CHECK_EQ(XgRibbon_SetGroupWidth(ribbon, "g3", 100.0f), XG_OK);

    /* 正例：宽度充足 ⇒ 三个分组全部可见，无折叠 */
    XgRibbonLayout layout;
    memset(&layout, 0, sizeof(layout));
    CHECK_EQ(XgRibbon_Layout(ribbon, 1000.0f, &layout), XG_OK);
    CHECK_EQ(layout.visibleGroupCount, 3);
    CHECK_EQ(layout.overflowGroupCount, 0);
    CHECK_NEAR(layout.contentWidth, 300.0f, 0.01);

    /* 负例（同一入口、同样形状，只把宽度改小）：放不下 ⇒ 尾部折叠 */
    memset(&layout, 0, sizeof(layout));
    CHECK_EQ(XgRibbon_Layout(ribbon, 250.0f, &layout), XG_OK);
    CHECK_EQ(layout.visibleGroupCount, 2);
    CHECK_EQ(layout.overflowGroupCount, 1);
    CHECK_NEAR(layout.overflowWidth, 100.0f, 0.01);

    char ids[2 * XG_RIBBON_ID_MAX];
    memset(ids, 0, sizeof(ids));
    int32_t count = 0;
    CHECK_EQ(XgRibbon_AskOverflowGroups(ribbon, ids, 2, &count), XG_OK);
    CHECK_EQ(count, 1);
    CHECK(strcmp(ids, "g3") == 0);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, LayoutRejectsBadWidth) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    XgRibbonLayout layout;
    memset(&layout, 0, sizeof(layout));
    CHECK_EQ(XgRibbon_Layout(ribbon, 100.0f, &layout), XG_OK);
    const int32_t visibleBefore = layout.visibleGroupCount;

    /* 负例：非法宽度 ⇒ XG_RANGE 且**上一次结果不变** */
    memset(&layout, 0, sizeof(layout));
    CHECK_EQ(XgRibbon_Layout(ribbon, 0.0f, &layout), XG_RANGE);
    CHECK_EQ(layout.visibleGroupCount, 0);
    memset(&layout, 0, sizeof(layout));
    CHECK_EQ(XgRibbon_Layout(ribbon, 100.0f, &layout), XG_OK);
    CHECK_EQ(layout.visibleGroupCount, visibleBefore);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, ActiveTabSwitch) {
    XgRibbon* ribbon = nullptr;
    CHECK_EQ(XgRibbon_Create(&ribbon), XG_OK);
    if (ribbon == nullptr) {
        return;
    }
    CHECK_EQ(XgRibbon_AddTab(ribbon, "tab.a", "A"), XG_OK);
    CHECK_EQ(XgRibbon_AddTab(ribbon, "tab.b", "B"), XG_OK);

    /* 正例：切到已存在的标签页 */
    CHECK_EQ(XgRibbon_SetActiveTab(ribbon, "tab.b"), XG_OK);
    char buf[XG_RIBBON_ID_MAX];
    memset(buf, 0, sizeof(buf));
    CHECK_EQ(XgRibbon_AskActiveTab(ribbon, buf, sizeof(buf)), XG_OK);
    CHECK(strcmp(buf, "tab.b") == 0);

    /* 负例：切到不存在的标签页 ⇒ 报错且**活动标签页不变** */
    CHECK_EQ(XgRibbon_SetActiveTab(ribbon, "tab.zzz"), XG_NOT_FOUND);
    memset(buf, 0, sizeof(buf));
    CHECK_EQ(XgRibbon_AskActiveTab(ribbon, buf, sizeof(buf)), XG_OK);
    CHECK(strcmp(buf, "tab.b") == 0);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, CrossThreadAccessRejected) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    /* 跨线程访问 ⇒ XG_WRONG_THREAD（线程亲和是契约，不是建议） */
    XgStatus crossStatus = XG_OK;
    XgRibbonCounts counts;
    memset(&counts, 0, sizeof(counts));
    std::thread worker([&ribbon, &crossStatus, &counts]() {
        crossStatus = XgRibbon_AskCounts(ribbon, &counts);
    });
    worker.join();
    CHECK_EQ(crossStatus, XG_WRONG_THREAD);

    /* 对照：本线程访问仍然正常（状态没被跨线程访问破坏） */
    memset(&counts, 0, sizeof(counts));
    CHECK_EQ(XgRibbon_AskCounts(ribbon, &counts), XG_OK);
    CHECK_EQ(counts.itemCount, 1);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, AttachToHostWidget) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    XgWidget host = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &host), XG_OK);
    XgWidget other = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &other), XG_OK);

    /* 正例：挂载成功 */
    CHECK_EQ(XgRibbon_Attach(ribbon, host), XG_OK);
    /* 负例：重复挂到别的宿主 ⇒ XG_BUSY 且**原宿主仍挂着** */
    CHECK_EQ(XgRibbon_Attach(ribbon, other), XG_BUSY);
    CHECK_EQ(XgRibbon_Detach(ribbon), XG_OK);
    /* 负例：解绑后再挂载成功（状态确实变了） */
    CHECK_EQ(XgRibbon_Attach(ribbon, other), XG_OK);
    CHECK_EQ(XgRibbon_Detach(ribbon), XG_OK);

    (void)XgWidget_DestroyNow(host);
    (void)XgWidget_DestroyNow(other);
    XgRibbon_Destroy(ribbon);
}

XG_TEST(ComponentRibbon, ItemVisibilityToggles) {
    XgRibbon* ribbon = makeRibbon();
    CHECK(ribbon != nullptr);
    if (ribbon == nullptr) {
        return;
    }
    XgRibbonItemState state;
    memset(&state, 0, sizeof(state));
    CHECK_EQ(XgRibbon_AskItemState(ribbon, "item.copy", &state), XG_OK);
    CHECK(state.visible);

    /* 正例：隐藏条目 ⇒ 可见位**确实变了** */
    CHECK_EQ(XgRibbon_SetItemVisible(ribbon, "item.copy", false), XG_OK);
    memset(&state, 0, sizeof(state));
    CHECK_EQ(XgRibbon_AskItemState(ribbon, "item.copy", &state), XG_OK);
    CHECK(!state.visible);

    /* 负例：未知条目 ⇒ XG_NOT_FOUND 且**可见位不变** */
    CHECK_EQ(XgRibbon_SetItemVisible(ribbon, "item.nope", false), XG_NOT_FOUND);
    memset(&state, 0, sizeof(state));
    CHECK_EQ(XgRibbon_AskItemState(ribbon, "item.copy", &state), XG_OK);
    CHECK(!state.visible);

    /* 对照：重新置为可见 ⇒ 可见位确实回来了 */
    CHECK_EQ(XgRibbon_SetItemVisible(ribbon, "item.copy", true), XG_OK);
    memset(&state, 0, sizeof(state));
    CHECK_EQ(XgRibbon_AskItemState(ribbon, "item.copy", &state), XG_OK);
    CHECK(state.visible);
    XgRibbon_Destroy(ribbon);
}
