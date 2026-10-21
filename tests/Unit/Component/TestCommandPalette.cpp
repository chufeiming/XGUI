/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestCommandPalette.cpp
 *  模块:   tests（单元测试） / component / commandpalette（命令面板组件）
 *  职责:   命令面板组件的单元测试：模糊匹配与排序、异步取数窗口、焦点令牌、宿主挂载
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **链库形态**：只包含组件公共头（`Component/CommandPalette/CommandPalette.h`），
 *      实现由可选库 `xgui_component` 提供、测试目标链接该库（理由与禁回退项同
 *      TestRibbon.cpp：只有链库才能测出"库没被构建 / 没进链接行"这类缺陷）。
 *
 *      **负例为何非空转**：每条负例都配一条**同入口同形状的正例**，断言正例
 *      成功且**状态确实变了**（结果条数 / 面板状态 / 调用计数）。
 *
 *      **"取数失败"与"没有结果"必须可区分**：提供者的失败码会被记下并回传，
 *      用例据此断言两者不是同一件事。
 *------------------------------------------------------------------------------
 *  依赖:   xgtest（断言与用例注册）、xgui_component（可选库：提供命令面板实现）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-21  rev2  改为链库形态：只含公共头，实现由 xgui_component 提供
 *      2026-10-21  rev3  补宿主挂载用例（覆盖此前无直接用例的 Attach/Detach）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdio.h>
#include <string.h>

#include "Component/CommandPalette/CommandPalette.h"

#include <thread>

namespace {

/// 命令执行回调的调用计数。
int gActivateCount = 0;

/// 最后一次激活的命令 id。
char gLastActivated[XG_COMMAND_PALETTE_ID_MAX] = {0};

/// 记录一次命令激活。
XgStatus recordActivate(const char* commandId, void* user) {
    (void)user;
    ++gActivateCount;
    snprintf(gLastActivated, sizeof(gLastActivated), "%s",
             commandId != nullptr ? commandId : "");
    return XG_OK;
}

/// 提供者推入的候选项数量（用于验证异步窗口）。
int gPushedCount = 0;

/// 提供者返回的状态码（用于验证取数失败可区分）。
XgStatus gProviderResult = XG_OK;

/// 异步结果提供者（在取数窗口内推入一条候选项）。
XgStatus pushProvider(const char* query, void* user) {
    if (query == nullptr || user == nullptr) {
        return XG_BAD_PARAM;
    }
    XgCommandPalette* palette = static_cast<XgCommandPalette*>(user);
    ++gPushedCount;
    const XgStatus st = XgCommandPalette_PushEntry(palette, "cmd.async", "Async Command", "");
    if (st != XG_OK) {
        return st;
    }
    return gProviderResult;
}

/// 造一个含三条命令的面板。
XgCommandPalette* makePalette() {
    XgCommandPalette* palette = nullptr;
    if (XgCommandPalette_Create(&palette) != XG_OK) {
        return nullptr;
    }
    if (XgCommandPalette_AddCommand(palette, "cmd.copy", "Copy", "clipboard duplicate") != XG_OK
        || XgCommandPalette_AddCommand(palette, "cmd.close", "Close", "window quit") != XG_OK
        || XgCommandPalette_AddCommand(palette, "cmd.open", "Open", "file browse") != XG_OK) {
        XgCommandPalette_Destroy(palette);
        return nullptr;
    }
    return palette;
}

}  // namespace

XG_TEST(ComponentPalette, QueryMatchesAndRanks) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    /* 正例：查询 "co" 命中 Copy 与 Close，且连续命中的 Copy 排在前 */
    CHECK_EQ(XgCommandPalette_SetQuery(palette, "co"), XG_OK);
    XgCommandPaletteState state = XG_COMMAND_PALETTE_STATE_IDLE;
    CHECK_EQ(XgCommandPalette_AskState(palette, &state), XG_OK);
    CHECK_EQ(static_cast<int32_t>(state), static_cast<int32_t>(XG_COMMAND_PALETTE_STATE_READY));

    int32_t count = 0;
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    CHECK_EQ(count, 2);

    XgCommandPaletteEntry entry;
    memset(&entry, 0, sizeof(entry));
    CHECK_EQ(XgCommandPalette_AskResult(palette, 0, &entry), XG_OK);
    CHECK(strcmp(entry.id, "cmd.copy") == 0);
    CHECK(entry.score > 0);

    /* 负例（同一入口、同形状，只把下标改越界）：越界 ⇒ XG_RANGE */
    memset(&entry, 0, sizeof(entry));
    CHECK_EQ(XgCommandPalette_AskResult(palette, 99, &entry), XG_RANGE);
    XgCommandPalette_Destroy(palette);
}

XG_TEST(ComponentPalette, NonMatchingQueryYieldsNoResult) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    /* 正例：空查询 ⇒ 全部命中 */
    CHECK_EQ(XgCommandPalette_SetQuery(palette, ""), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    CHECK_EQ(count, 3);

    /* 负例：匹配不上的查询 ⇒ 结果为空（不是"排在最后"） */
    CHECK_EQ(XgCommandPalette_SetQuery(palette, "zzz"), XG_OK);
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    CHECK_EQ(count, 0);
    XgCommandPalette_Destroy(palette);
}

XG_TEST(ComponentPalette, DuplicateCommandRejected) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    CHECK_EQ(XgCommandPalette_SetQuery(palette, ""), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    CHECK_EQ(count, 3);

    /* 负例：同名命令被拒，且**结果条数不变** */
    CHECK_EQ(XgCommandPalette_AddCommand(palette, "cmd.copy", "Copy2", "dup"), XG_ALREADY_EXISTS);
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    CHECK_EQ(count, 3);
    XgCommandPalette_Destroy(palette);
}

XG_TEST(ComponentPalette, ProviderWindowIsPendingUntilComplete) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    gPushedCount = 0;
    gProviderResult = XG_OK;
    CHECK_EQ(XgCommandPalette_SetProvider(palette, &pushProvider, palette), XG_OK);

    /* 正例：设查询 ⇒ 进入取数窗口（PENDING），结果暂不可用 */
    CHECK_EQ(XgCommandPalette_SetQuery(palette, "co"), XG_OK);
    XgCommandPaletteState state = XG_COMMAND_PALETTE_STATE_IDLE;
    CHECK_EQ(XgCommandPalette_AskState(palette, &state), XG_OK);
    CHECK_EQ(static_cast<int32_t>(state), static_cast<int32_t>(XG_COMMAND_PALETTE_STATE_PENDING));
    int32_t count = -1;
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    CHECK_EQ(count, 0);

    /* 完成取数 ⇒ 转为 READY */
    CHECK_EQ(XgCommandPalette_Complete(palette), XG_OK);
    CHECK_EQ(XgCommandPalette_AskState(palette, &state), XG_OK);
    CHECK_EQ(static_cast<int32_t>(state), static_cast<int32_t>(XG_COMMAND_PALETTE_STATE_READY));
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    /* 两条注册项（Copy/Close 命中 "co"）+ 一条异步推入项（"Async Command" 也命中） */
    CHECK_EQ(count, 3);
    CHECK_EQ(gPushedCount, 1);
    XgCommandPalette_Destroy(palette);
}

XG_TEST(ComponentPalette, ProviderFailureIsNotEmptyResult) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    gPushedCount = 0;
    gProviderResult = XG_BUSY;
    CHECK_EQ(XgCommandPalette_SetProvider(palette, &pushProvider, palette), XG_OK);

    /* 负例：取数失败 ⇒ 错误码回传，且状态码可查（区别于"空结果"） */
    CHECK_EQ(XgCommandPalette_SetQuery(palette, "co"), XG_BUSY);
    XgStatus providerStatus = XG_OK;
    CHECK_EQ(XgCommandPalette_AskProviderStatus(palette, &providerStatus), XG_OK);
    CHECK_EQ(providerStatus, XG_BUSY);
    XgCommandPaletteState state = XG_COMMAND_PALETTE_STATE_IDLE;
    CHECK_EQ(XgCommandPalette_AskState(palette, &state), XG_OK);
    CHECK_EQ(static_cast<int32_t>(state), static_cast<int32_t>(XG_COMMAND_PALETTE_STATE_READY));
    int32_t count = -1;
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    CHECK_EQ(count, 3);  /* 注册项仍在（本地匹配），但取数失败已被记录 */
    XgCommandPalette_Destroy(palette);
}

XG_TEST(ComponentPalette, PushOutsideWindowRejected) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    CHECK_EQ(XgCommandPalette_SetQuery(palette, ""), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    CHECK_EQ(count, 3);

    /* 负例：无取数窗口时推入被拒，且**结果条数不变** */
    CHECK_EQ(XgCommandPalette_PushEntry(palette, "cmd.late", "Late", ""), XG_BUSY);
    CHECK_EQ(XgCommandPalette_AskResultCount(palette, &count), XG_OK);
    CHECK_EQ(count, 3);
    XgCommandPalette_Destroy(palette);
}

XG_TEST(ComponentPalette, ActivateRunsCommand) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    gActivateCount = 0;
    memset(gLastActivated, 0, sizeof(gLastActivated));
    CHECK_EQ(XgCommandPalette_SetCommandHandler(palette, &recordActivate, nullptr), XG_OK);
    CHECK_EQ(XgCommandPalette_SetQuery(palette, "copy"), XG_OK);

    /* 正例：激活首条结果 ⇒ 回调被调用一次 */
    CHECK_EQ(XgCommandPalette_Activate(palette, 0), XG_OK);
    CHECK_EQ(gActivateCount, 1);
    CHECK(strcmp(gLastActivated, "cmd.copy") == 0);

    /* 负例：下标越界 ⇒ XG_RANGE 且**调用计数不变** */
    CHECK_EQ(XgCommandPalette_Activate(palette, 42), XG_RANGE);
    CHECK_EQ(gActivateCount, 1);
    XgCommandPalette_Destroy(palette);
}

XG_TEST(ComponentPalette, CrossThreadAccessRejected) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    /* 跨线程访问 ⇒ XG_WRONG_THREAD（线程亲和是契约，不是建议） */
    XgStatus crossStatus = XG_OK;
    XgCommandPaletteState state = XG_COMMAND_PALETTE_STATE_IDLE;
    std::thread worker([&palette, &crossStatus, &state]() {
        crossStatus = XgCommandPalette_AskState(palette, &state);
    });
    worker.join();
    CHECK_EQ(crossStatus, XG_WRONG_THREAD);

    /* 对照：本线程访问仍然正常 */
    CHECK_EQ(XgCommandPalette_AskState(palette, &state), XG_OK);
    XgCommandPalette_Destroy(palette);
}

XG_TEST(ComponentPalette, FocusTokenIsAccounted) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    XgWidget input = XG_HANDLE_NULL;
    XgWidget previous = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &input), XG_OK);
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &previous), XG_OK);

    /* 正例：打开 ⇒ 焦点令牌归输入控件，归还目标为原焦点控件 */
    CHECK_EQ(XgCommandPalette_Open(palette, input, previous), XG_OK);
    XgWidget owner = XG_HANDLE_NULL;
    XgWidget restore = XG_HANDLE_NULL;
    CHECK_EQ(XgCommandPalette_AskFocus(palette, &owner, &restore), XG_OK);
    CHECK(owner == input);
    CHECK(restore == previous);

    /* 负例：重复打开 ⇒ XG_BUSY 且**焦点令牌不变** */
    CHECK_EQ(XgCommandPalette_Open(palette, previous, input), XG_BUSY);
    CHECK_EQ(XgCommandPalette_AskFocus(palette, &owner, &restore), XG_OK);
    CHECK(owner == input);
    CHECK(restore == previous);

    /* 关闭 ⇒ 令牌释放，归还目标保留 */
    CHECK_EQ(XgCommandPalette_Close(palette), XG_OK);
    CHECK_EQ(XgCommandPalette_AskFocus(palette, &owner, &restore), XG_OK);
    CHECK(owner == XG_HANDLE_NULL);
    CHECK(restore == previous);

    (void)XgWidget_DestroyNow(input);
    (void)XgWidget_DestroyNow(previous);
    XgCommandPalette_Destroy(palette);
}

XG_TEST(ComponentPalette, AttachToHostWidget) {
    XgCommandPalette* palette = makePalette();
    CHECK(palette != nullptr);
    if (palette == nullptr) {
        return;
    }
    XgWidget host = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &host), XG_OK);
    XgWidget other = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &other), XG_OK);

    /* 正例：挂载成功 */
    CHECK_EQ(XgCommandPalette_Attach(palette, host), XG_OK);
    /* 负例：重复挂到别的宿主 ⇒ XG_BUSY 且**原宿主仍挂着** */
    CHECK_EQ(XgCommandPalette_Attach(palette, other), XG_BUSY);
    CHECK_EQ(XgCommandPalette_Detach(palette), XG_OK);
    /* 对照：解绑后可改挂（状态确实变了） */
    CHECK_EQ(XgCommandPalette_Attach(palette, other), XG_OK);
    CHECK_EQ(XgCommandPalette_Detach(palette), XG_OK);
    /* 负例：空宿主句柄 ⇒ XG_BAD_PARAM 且**未挂上**（可再正常挂载） */
    CHECK_EQ(XgCommandPalette_Attach(palette, XG_HANDLE_NULL), XG_BAD_PARAM);
    CHECK_EQ(XgCommandPalette_Attach(palette, host), XG_OK);
    CHECK_EQ(XgCommandPalette_Detach(palette), XG_OK);

    (void)XgWidget_DestroyNow(host);
    (void)XgWidget_DestroyNow(other);
    XgCommandPalette_Destroy(palette);
}
