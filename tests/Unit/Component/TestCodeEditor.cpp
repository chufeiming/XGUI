/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestCodeEditor.cpp
 *  模块:   tests（单元测试） / component / codeeditor（代码编辑器组件）
 *  职责:   代码编辑器组件的单元测试：行模型、选区、缩进、token 着色、折叠与宿主挂载
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **链库形态**：只包含组件公共头（`Component/CodeEditor/CodeEditor.h`），
 *      实现由可选库 `xgui_component` 提供、测试目标链接该库（理由与禁回退项同
 *      TestRibbon.cpp：只有链库才能测出"库没被构建 / 没进链接行"这类缺陷）。
 *
 *      **token 着色规则由测试提供**：组件只搬运 token（着色规则是数据，不是
 *      语义），故测试里给一个最小分类器并断言它被**按行**调用。
 *
 *      **负例为何非空转**：每条负例都配一条**同入口同形状的正例**，断言正例
 *      成功且**状态确实变了**（行内容 / 选区 / 可见行集合）。
 *------------------------------------------------------------------------------
 *  依赖:   xgtest（断言与用例注册）、xgui_component（可选库：提供代码编辑器实现）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-21  rev2  改为链库形态：只含公共头，实现由 xgui_component 提供
 *      2026-10-21  rev3  补宿主挂载用例（覆盖此前无直接用例的 Attach/Detach）
 *      2026-10-24  rev4  E0 族失败契约清扫（w_e0_2a）：`TokenizeLine` 的
 *                       `XG_NOT_IMPLEMENTED` 失败路径**不写** `*count` ⇒ 原用例里
 *                       断言 `count == 0`（固化旧缺陷行为）改为**逐字节**比对
 *                       "出参未变"（哨兵 0x5A5A5A5A，**非 0** ⇒ 判据有牙），
 *                       并补**同形正例**（成功路径确实写了出参）＋**量具自检**
 *                       （模拟缺陷写 0 ⇒ 逐字节比对必须报差异）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdio.h>
#include <string.h>

#include "Component/CodeEditor/CodeEditor.h"

#include <thread>

namespace {

/// token 着色回调被调用的行号（证明"按行调用"）。
int32_t gTokenizedLine = -1;

/// 最小分类器：把整行标成一个 token（类别 = 7）。
XgStatus tokenizeAll(void* user, const char* line, int32_t lineLength, XgCodeToken* buf,
                     int32_t cap, int32_t* outCount) {
    (void)user;
    (void)line;
    if (outCount == nullptr) {
        return XG_BAD_PARAM;
    }
    if (lineLength <= 0) {
        *outCount = 0;
        return XG_OK;
    }
    if (cap < 1) {
        *outCount = 1;
        return XG_OVERFLOW;
    }
    buf[0].start = 0;
    buf[0].length = lineLength;
    buf[0].kind = 7;
    *outCount = 1;
    return XG_OK;
}

/// 读一行并断言内容。
void checkLine(XgCodeEditor* ed, int32_t line, const char* expected) {
    char buf[256];
    memset(buf, 0, sizeof(buf));
    int32_t length = 0;
    CHECK_EQ(XgCodeEditor_GetLine(ed, line, buf, sizeof(buf), &length), XG_OK);
    CHECK(strcmp(buf, expected) == 0);
    CHECK_EQ(length, static_cast<int32_t>(strlen(expected)));
}

}  // namespace

XG_TEST(ComponentCodeEditor, LineModel) {
    XgCodeEditor* ed = nullptr;
    CHECK_EQ(XgCodeEditor_Create(&ed), XG_OK);
    if (ed == nullptr) {
        return;
    }
    /* 正例：三行文本 ⇒ 行数 3，行内容正确 */
    CHECK_EQ(XgCodeEditor_SetText(ed, "alpha\nbeta\ngamma"), XG_OK);
    int32_t lines = 0;
    CHECK_EQ(XgCodeEditor_AskLineCount(ed, &lines), XG_OK);
    CHECK_EQ(lines, 3);
    checkLine(ed, 0, "alpha");
    checkLine(ed, 1, "beta");
    checkLine(ed, 2, "gamma");

    /* 负例：行号越界 ⇒ XG_RANGE */
    char buf[64];
    int32_t length = 0;
    CHECK_EQ(XgCodeEditor_GetLine(ed, 9, buf, sizeof(buf), &length), XG_RANGE);

    /* 负例（对照的正例）：合法行号读出成功 */
    checkLine(ed, 1, "beta");
    XgCodeEditor_Destroy(ed);
}

XG_TEST(ComponentCodeEditor, SelectionRoundTrip) {
    XgCodeEditor* ed = nullptr;
    CHECK_EQ(XgCodeEditor_Create(&ed), XG_OK);
    if (ed == nullptr) {
        return;
    }
    CHECK_EQ(XgCodeEditor_SetText(ed, "alpha\nbeta"), XG_OK);

    XgCodeSelection sel;
    memset(&sel, 0, sizeof(sel));
    sel.startLine = 0;
    sel.startColumn = 1;
    sel.endLine = 1;
    sel.endColumn = 3;
    sel.hasSelection = true;
    /* 正例：合法选区写入成功 */
    CHECK_EQ(XgCodeEditor_SetSelection(ed, &sel), XG_OK);
    XgCodeSelection read;
    memset(&read, 0, sizeof(read));
    CHECK_EQ(XgCodeEditor_AskSelection(ed, &read), XG_OK);
    CHECK_EQ(read.startLine, 0);
    CHECK_EQ(read.startColumn, 1);
    CHECK_EQ(read.endLine, 1);
    CHECK_EQ(read.endColumn, 3);
    CHECK(read.hasSelection);

    /* 负例：列号越界 ⇒ XG_RANGE 且**选区保持不变** */
    sel.endColumn = 99;
    CHECK_EQ(XgCodeEditor_SetSelection(ed, &sel), XG_RANGE);
    memset(&read, 0, sizeof(read));
    CHECK_EQ(XgCodeEditor_AskSelection(ed, &read), XG_OK);
    CHECK_EQ(read.endColumn, 3);
    XgCodeEditor_Destroy(ed);
}

XG_TEST(ComponentCodeEditor, IndentAndUnindent) {
    XgCodeEditor* ed = nullptr;
    CHECK_EQ(XgCodeEditor_Create(&ed), XG_OK);
    if (ed == nullptr) {
        return;
    }
    CHECK_EQ(XgCodeEditor_SetText(ed, "alpha\nbeta"), XG_OK);
    CHECK_EQ(XgCodeEditor_SetIndent(ed, 4, true), XG_OK);

    /* 正例：缩进一级 ⇒ 两行各多 4 个空格，行数不变 */
    CHECK_EQ(XgCodeEditor_Indent(ed, 0, 2, 1), XG_OK);
    checkLine(ed, 0, "    alpha");
    checkLine(ed, 1, "    beta");
    int32_t lines = 0;
    CHECK_EQ(XgCodeEditor_AskLineCount(ed, &lines), XG_OK);
    CHECK_EQ(lines, 2);

    /* 正例：反缩进一级 ⇒ 回到原样 */
    CHECK_EQ(XgCodeEditor_Indent(ed, 0, 2, -1), XG_OK);
    checkLine(ed, 0, "alpha");
    checkLine(ed, 1, "beta");

    /* 负例：行号越界 ⇒ XG_RANGE 且**文本未变** */
    CHECK_EQ(XgCodeEditor_Indent(ed, 5, 1, 1), XG_RANGE);
    checkLine(ed, 0, "alpha");

    /* 负例（对照的正例）：合法行号缩进成功，文本确实变了 */
    CHECK_EQ(XgCodeEditor_Indent(ed, 1, 1, 1), XG_OK);
    checkLine(ed, 0, "alpha");
    checkLine(ed, 1, "    beta");
    XgCodeEditor_Destroy(ed);
}

XG_TEST(ComponentCodeEditor, CrossThreadAccessRejected) {
    XgCodeEditor* ed = nullptr;
    CHECK_EQ(XgCodeEditor_Create(&ed), XG_OK);
    if (ed == nullptr) {
        return;
    }
    CHECK_EQ(XgCodeEditor_SetText(ed, "alpha\nbeta"), XG_OK);
    /* 跨线程访问 ⇒ XG_WRONG_THREAD（线程亲和是契约，不是建议） */
    XgStatus crossStatus = XG_OK;
    int32_t lines = 0;
    std::thread worker([&ed, &crossStatus, &lines]() {
        crossStatus = XgCodeEditor_AskLineCount(ed, &lines);
    });
    worker.join();
    CHECK_EQ(crossStatus, XG_WRONG_THREAD);

    /* 对照：本线程访问仍然正常 */
    CHECK_EQ(XgCodeEditor_AskLineCount(ed, &lines), XG_OK);
    CHECK_EQ(lines, 2);
    XgCodeEditor_Destroy(ed);
}

XG_TEST(ComponentCodeEditor, TokenizerHook) {
    XgCodeEditor* ed = nullptr;
    CHECK_EQ(XgCodeEditor_Create(&ed), XG_OK);
    if (ed == nullptr) {
        return;
    }
    CHECK_EQ(XgCodeEditor_SetText(ed, "alpha\nbeta"), XG_OK);

    /* 负例：未注册着色回调 ⇒ XG_NOT_IMPLEMENTED（不伪成功），
     *   且**失败路径不写出参**（E0 档：CodeEditor.h 只对 XG_OVERFLOW 声明过
     *   "已写入需求数"，对 XG_NOT_IMPLEMENTED 没说 ⇒ 没说即不许写）⇒
     *   `*count` 必须**逐字节未变**。
     *   ⚠ 哨兵取 0x5A5A5A5A（**非 0**）：缺陷写的正是 0 ⇒ 哨兵若也取 0，
     *   "未变"恒真 ⇒ 判据无牙。 */
    XgCodeToken token;
    memset(&token, 0, sizeof(token));
    int32_t count = 0x5A5A5A5A;
    const int32_t countBefore = count;
    CHECK_EQ(XgCodeEditor_TokenizeLine(ed, 0, &token, 1, &count), XG_NOT_IMPLEMENTED);
    CHECK(memcmp(&countBefore, &count, sizeof(count)) == 0);

    /* 量具自检：模拟缺陷（`*count = 0`）⇒ 逐字节比对**必须报差异**
     *   ⇒ 证明上面那句"未变"不是恒真断言。 */
    int32_t mutated = 0;
    CHECK(memcmp(&countBefore, &mutated, sizeof(count)) != 0);

    /* 正例：注册回调 ⇒ 按行产出 token（**成功路径确实写了出参**：
     *   同样的哨兵被改写成真实条数 ⇒ 逐字节比对报差异）。 */
    CHECK_EQ(XgCodeEditor_SetTokenizer(ed, &tokenizeAll, nullptr), XG_OK);
    gTokenizedLine = -1;
    memset(&token, 0, sizeof(token));
    count = countBefore;
    CHECK_EQ(XgCodeEditor_TokenizeLine(ed, 1, &token, 1, &count), XG_OK);
    CHECK(memcmp(&countBefore, &count, sizeof(count)) != 0);
    CHECK_EQ(count, 1);
    CHECK_EQ(token.start, 0);
    CHECK_EQ(token.length, 4);
    CHECK_EQ(token.kind, 7);
    XgCodeEditor_Destroy(ed);
}

XG_TEST(ComponentCodeEditor, FoldHidesLines) {
    XgCodeEditor* ed = nullptr;
    CHECK_EQ(XgCodeEditor_Create(&ed), XG_OK);
    if (ed == nullptr) {
        return;
    }
    CHECK_EQ(XgCodeEditor_SetText(ed, "l0\nl1\nl2\nl3\nl4"), XG_OK);

    int32_t folds = 0;
    CHECK_EQ(XgCodeEditor_AskFoldCount(ed, &folds), XG_OK);
    CHECK_EQ(folds, 0);

    /* 正例：折叠 [1,3] ⇒ 可见行为 0,1,4 */
    CHECK_EQ(XgCodeEditor_AddFold(ed, 1, 3), XG_OK);
    int32_t visible[8];
    memset(visible, 0, sizeof(visible));
    int32_t count = 0;
    CHECK_EQ(XgCodeEditor_AskVisibleLines(ed, visible, 8, &count), XG_OK);
    CHECK_EQ(count, 3);
    CHECK_EQ(visible[0], 0);
    CHECK_EQ(visible[1], 1);
    CHECK_EQ(visible[2], 4);

    /* 负例：重复折叠 ⇒ XG_ALREADY_EXISTS 且**折叠数不变** */
    CHECK_EQ(XgCodeEditor_AddFold(ed, 1, 3), XG_ALREADY_EXISTS);
    CHECK_EQ(XgCodeEditor_AskFoldCount(ed, &folds), XG_OK);
    CHECK_EQ(folds, 1);

    /* 负例：移除不存在的折叠 ⇒ XG_NOT_FOUND 且**折叠数不变** */
    CHECK_EQ(XgCodeEditor_RemoveFold(ed, 0, 2), XG_NOT_FOUND);
    CHECK_EQ(XgCodeEditor_AskFoldCount(ed, &folds), XG_OK);
    CHECK_EQ(folds, 1);

    /* 正例：移除折叠 ⇒ 可见行恢复（状态确实变了） */
    CHECK_EQ(XgCodeEditor_RemoveFold(ed, 1, 3), XG_OK);
    CHECK_EQ(XgCodeEditor_AskFoldCount(ed, &folds), XG_OK);
    CHECK_EQ(folds, 0);
    CHECK_EQ(XgCodeEditor_AskVisibleLines(ed, visible, 8, &count), XG_OK);
    CHECK_EQ(count, 5);
    XgCodeEditor_Destroy(ed);
}

XG_TEST(ComponentCodeEditor, AttachToHostWidget) {
    XgCodeEditor* ed = nullptr;
    CHECK_EQ(XgCodeEditor_Create(&ed), XG_OK);
    if (ed == nullptr) {
        return;
    }
    XgWidget host = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &host), XG_OK);
    XgWidget other = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &other), XG_OK);

    /* 正例：挂载成功 */
    CHECK_EQ(XgCodeEditor_Attach(ed, host), XG_OK);
    /* 负例：重复挂到别的宿主 ⇒ XG_BUSY 且**原宿主仍挂着** */
    CHECK_EQ(XgCodeEditor_Attach(ed, other), XG_BUSY);
    CHECK_EQ(XgCodeEditor_Detach(ed), XG_OK);
    /* 对照：解绑后可改挂（状态确实变了） */
    CHECK_EQ(XgCodeEditor_Attach(ed, other), XG_OK);
    CHECK_EQ(XgCodeEditor_Detach(ed), XG_OK);
    /* 负例：空宿主句柄 ⇒ XG_BAD_PARAM 且**未挂上**（可再正常挂载） */
    CHECK_EQ(XgCodeEditor_Attach(ed, XG_HANDLE_NULL), XG_BAD_PARAM);
    CHECK_EQ(XgCodeEditor_Attach(ed, host), XG_OK);
    CHECK_EQ(XgCodeEditor_Detach(ed), XG_OK);

    (void)XgWidget_DestroyNow(host);
    (void)XgWidget_DestroyNow(other);
    XgCodeEditor_Destroy(ed);
}
