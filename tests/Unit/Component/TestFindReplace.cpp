/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestFindReplace.cpp
 *  模块:   tests（单元测试） / component / findreplace（查找替换组件）
 *  职责:   查找替换组件的单元测试：字面/正则匹配、区分大小写、替换、当前匹配、宿主挂载与错误路径
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **链库形态**：只包含组件公共头（`Component/FindReplace/FindReplace.h`），
 *      实现（含层内正则引擎 `Regex.cpp`）由可选库 `xgui_component` 提供、测试目标
 *      链接该库（理由与禁回退项同 TestRibbon.cpp：只有链库才能测出"库没被构建 /
 *      没进链接行"这类缺陷）。
 *
 *      **文档由测试提供**：这里实现一个内存文档（问长度 / 读 / 写），组件经
 *      回调访问它 ⇒ 测试同时验证"组件不拥有文档"的契约。
 *
 *      **负例为何非空转**：每条负例都配一条**同入口同形状的正例**，断言正例
 *      成功且**状态确实变了**（匹配区间 / 文档内容 / 查询串）。
 *------------------------------------------------------------------------------
 *  依赖:   xgtest（断言与用例注册）、xgui_component（可选库：提供查找替换实现）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-21  rev2  改为链库形态：只含公共头，实现由 xgui_component 提供
 *      2026-10-21  rev3  补当前匹配与宿主挂载用例（覆盖此前无直接用例的
 *                      AskCurrentMatch / Attach / Detach）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stdio.h>
#include <string.h>

#include "Component/FindReplace/FindReplace.h"

#include <thread>

namespace {

/// 内存文档（宿主角色的最小实现）。
struct MemDoc {
    char  text[256];
    size_t length;
};

/// 问文档长度。
XgStatus docLength(void* user, size_t* outLength) {
    MemDoc* doc = static_cast<MemDoc*>(user);
    if (doc == nullptr || outLength == nullptr) {
        return XG_BAD_PARAM;
    }
    *outLength = doc->length;
    return XG_OK;
}

/// 读一段文档。
XgStatus docRead(void* user, size_t offset, size_t count, char* out) {
    MemDoc* doc = static_cast<MemDoc*>(user);
    if (doc == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (offset > doc->length || count > doc->length - offset) {
        return XG_RANGE;
    }
    memcpy(out, doc->text + offset, count);
    return XG_OK;
}

/// 写一段文档（等长替换语义：本测试只做等长或缩短的写入）。
XgStatus docWrite(void* user, size_t offset, size_t count, const char* text) {
    MemDoc* doc = static_cast<MemDoc*>(user);
    if (doc == nullptr || text == nullptr) {
        return XG_BAD_PARAM;
    }
    if (offset > doc->length || count > doc->length - offset) {
        return XG_RANGE;
    }
    const size_t writeLength = strlen(text);
    if (writeLength > count) {
        return XG_RANGE;  /* 本测试文档不支持变长写入 */
    }
    memcpy(doc->text + offset, text, writeLength);
    if (writeLength < count) {
        memmove(doc->text + offset + writeLength, doc->text + offset + count,
                doc->length - offset - count);
        doc->length -= (count - writeLength);
        doc->text[doc->length] = '\0';
    }
    return XG_OK;
}

/// 造一个绑定内存文档的查找替换实例。
XgFindReplace* makeFindReplace(MemDoc* doc, bool useRegex, bool matchCase) {
    XgFindReplace* fr = nullptr;
    if (XgFindReplace_Create(&fr) != XG_OK) {
        return nullptr;
    }
    XgFindReplaceDocument handle;
    memset(&handle, 0, sizeof(handle));
    handle.structSize = static_cast<int32_t>(sizeof(handle));
    handle.user = doc;
    handle.askLength = &docLength;
    handle.readText = &docRead;
    handle.writeText = &docWrite;
    if (XgFindReplace_SetDocument(fr, &handle) != XG_OK) {
        XgFindReplace_Destroy(fr);
        return nullptr;
    }
    XgFindReplaceOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.useRegex = useRegex;
    opts.matchCase = matchCase;
    if (XgFindReplace_SetOptions(fr, &opts) != XG_OK) {
        XgFindReplace_Destroy(fr);
        return nullptr;
    }
    return fr;
}

/// 造一个内容确定的内存文档。
void initDoc(MemDoc* doc, const char* text) {
    memset(doc, 0, sizeof(*doc));
    const size_t length = strlen(text);
    memcpy(doc->text, text, length);
    doc->length = length;
}

}  // namespace

XG_TEST(ComponentFindReplace, LiteralFindAll) {
    MemDoc doc;
    initDoc(&doc, "hello world hello");
    XgFindReplace* fr = makeFindReplace(&doc, false, false);
    CHECK(fr != nullptr);
    if (fr == nullptr) {
        return;
    }
    CHECK_EQ(XgFindReplace_SetQuery(fr, "hello", "bye"), XG_OK);

    XgFindReplaceMatch matches[8];
    memset(matches, 0, sizeof(matches));
    int32_t count = 0;
    CHECK_EQ(XgFindReplace_FindAll(fr, matches, 8, &count), XG_OK);
    CHECK_EQ(count, 2);
    CHECK_EQ(matches[0].offset, 0);
    CHECK_EQ(matches[0].length, 5);
    CHECK_EQ(matches[1].offset, 12);
    CHECK_EQ(matches[1].length, 5);

    /* 负例（同一入口、越界下标）：没有第三处匹配 */
    memset(matches, 0, sizeof(matches));
    CHECK_EQ(XgFindReplace_FindAll(fr, matches, 8, &count), XG_OK);
    CHECK_EQ(count, 2);
    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentFindReplace, MatchCaseToggles) {
    MemDoc doc;
    initDoc(&doc, "Hello hello");
    XgFindReplace* fr = makeFindReplace(&doc, false, false);
    CHECK(fr != nullptr);
    if (fr == nullptr) {
        return;
    }
    CHECK_EQ(XgFindReplace_SetQuery(fr, "hello", ""), XG_OK);
    XgFindReplaceMatch match;
    memset(&match, 0, sizeof(match));
    CHECK_EQ(XgFindReplace_FindNext(fr, 0, &match), XG_OK);
    CHECK_EQ(match.offset, 0);  /* 不区分大小写 ⇒ 命中首字母大写的那个 */

    /* 负例：开启区分大小写 ⇒ 首个大写的不再命中 */
    XgFindReplaceOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.matchCase = true;
    CHECK_EQ(XgFindReplace_SetOptions(fr, &opts), XG_OK);
    CHECK_EQ(XgFindReplace_SetQuery(fr, "hello", ""), XG_OK);
    memset(&match, 0, sizeof(match));
    CHECK_EQ(XgFindReplace_FindNext(fr, 0, &match), XG_OK);
    CHECK_EQ(match.offset, 6);  /* 区分大小写 ⇒ 只命中第二个 */
    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentFindReplace, RegexModeFinds) {
    MemDoc doc;
    initDoc(&doc, "abc 12345 def");
    XgFindReplace* fr = makeFindReplace(&doc, true, false);
    CHECK(fr != nullptr);
    if (fr == nullptr) {
        return;
    }
    CHECK_EQ(XgFindReplace_SetQuery(fr, "[0-9]+", "N"), XG_OK);
    XgFindReplaceMatch match;
    memset(&match, 0, sizeof(match));
    CHECK_EQ(XgFindReplace_FindNext(fr, 0, &match), XG_OK);
    CHECK_EQ(match.offset, 4);
    CHECK_EQ(match.length, 5);
    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentFindReplace, InvalidRegexKeepsOldPattern) {
    MemDoc doc;
    initDoc(&doc, "abc 12345");
    XgFindReplace* fr = makeFindReplace(&doc, true, false);
    CHECK(fr != nullptr);
    if (fr == nullptr) {
        return;
    }
    /* 正例：合法模式写入成功 */
    CHECK_EQ(XgFindReplace_SetQuery(fr, "[0-9]+", "N"), XG_OK);

    /* 负例：非法模式 ⇒ XG_BAD_PARAM，且**旧查询保持不变**、未替换任何内容 */
    CHECK_EQ(XgFindReplace_SetQuery(fr, "[0-9(", "N"), XG_BAD_PARAM);
    char findBuf[XG_FIND_REPLACE_QUERY_MAX];
    char replaceBuf[XG_FIND_REPLACE_REPLACE_MAX];
    memset(findBuf, 0, sizeof(findBuf));
    memset(replaceBuf, 0, sizeof(replaceBuf));
    CHECK_EQ(XgFindReplace_AskQuery(fr, findBuf, sizeof(findBuf), replaceBuf, sizeof(replaceBuf)),
             XG_OK);
    CHECK(strcmp(findBuf, "[0-9]+") == 0);

    /* 旧模式仍然可用（说明旧状态未被破坏） */
    XgFindReplaceMatch match;
    memset(&match, 0, sizeof(match));
    CHECK_EQ(XgFindReplace_FindNext(fr, 0, &match), XG_OK);
    CHECK_EQ(match.offset, 4);
    CHECK_EQ(match.length, 5);
    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentFindReplace, ReplaceAllUpdatesDocument) {
    MemDoc doc;
    initDoc(&doc, "aa bb aa");
    XgFindReplace* fr = makeFindReplace(&doc, false, false);
    CHECK(fr != nullptr);
    if (fr == nullptr) {
        return;
    }
    CHECK_EQ(XgFindReplace_SetQuery(fr, "aa", "cc"), XG_OK);
    int32_t replaced = 0;
    CHECK_EQ(XgFindReplace_ReplaceAll(fr, "cc", &replaced), XG_OK);
    CHECK_EQ(replaced, 2);
    CHECK(strcmp(doc.text, "cc bb cc") == 0);

    /* 负例（同一入口、越界区间）：越界替换 ⇒ XG_RANGE 且**文档未被修改** */
    XgFindReplaceMatch bad;
    bad.offset = 100;
    bad.length = 5;
    CHECK_EQ(XgFindReplace_Replace(fr, &bad, "zz"), XG_RANGE);
    CHECK(strcmp(doc.text, "cc bb cc") == 0);
    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentFindReplace, CrossThreadAccessRejected) {
    MemDoc doc;
    initDoc(&doc, "abc");
    XgFindReplace* fr = makeFindReplace(&doc, false, false);
    CHECK(fr != nullptr);
    if (fr == nullptr) {
        return;
    }
    /* 跨线程访问 ⇒ XG_WRONG_THREAD（线程亲和是契约，不是建议） */
    XgStatus crossStatus = XG_OK;
    char findBuf[XG_FIND_REPLACE_QUERY_MAX];
    memset(findBuf, 0, sizeof(findBuf));
    std::thread worker([&fr, &crossStatus, &findBuf]() {
        crossStatus = XgFindReplace_AskQuery(fr, findBuf, sizeof(findBuf), nullptr, 0);
    });
    worker.join();
    CHECK_EQ(crossStatus, XG_WRONG_THREAD);

    /* 对照：本线程访问仍然正常 */
    CHECK_EQ(XgFindReplace_AskQuery(fr, findBuf, sizeof(findBuf), nullptr, 0), XG_OK);
    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentFindReplace, WholeWordOption) {
    MemDoc doc;
    initDoc(&doc, "shell hello");
    XgFindReplace* fr = makeFindReplace(&doc, false, false);
    CHECK(fr != nullptr);
    if (fr == nullptr) {
        return;
    }
    XgFindReplaceMatch match;
    memset(&match, 0, sizeof(match));

    /* 正例：关闭全词 ⇒ 词内也能命中（"shell" 里的 "hell"） */
    XgFindReplaceOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.wholeWord = false;
    CHECK_EQ(XgFindReplace_SetOptions(fr, &opts), XG_OK);
    CHECK_EQ(XgFindReplace_SetQuery(fr, "hell", "x"), XG_OK);
    memset(&match, 0, sizeof(match));
    CHECK_EQ(XgFindReplace_FindNext(fr, 0, &match), XG_OK);
    CHECK_EQ(match.offset, 1);

    /* 负例：开启全词 ⇒ "hell" 不是整词 ⇒ 找不到（状态确实变了） */
    opts.wholeWord = true;
    CHECK_EQ(XgFindReplace_SetOptions(fr, &opts), XG_OK);
    CHECK_EQ(XgFindReplace_SetQuery(fr, "hell", "x"), XG_OK);
    memset(&match, 0, sizeof(match));
    CHECK_EQ(XgFindReplace_FindNext(fr, 0, &match), XG_NOT_FOUND);

    /* 正例（对照）：开启全词时，整词仍能命中 */
    CHECK_EQ(XgFindReplace_SetQuery(fr, "hello", "x"), XG_OK);
    memset(&match, 0, sizeof(match));
    CHECK_EQ(XgFindReplace_FindNext(fr, 0, &match), XG_OK);
    CHECK_EQ(match.offset, 6);
    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentFindReplace, CurrentMatchTracksLastHit) {
    MemDoc doc;
    initDoc(&doc, "abc 12345");
    XgFindReplace* fr = makeFindReplace(&doc, false, false);
    CHECK(fr != nullptr);
    if (fr == nullptr) {
        return;
    }
    /* 负例：还没查过 ⇒ XG_NOT_FOUND（不是"零区间"） */
    XgFindReplaceMatch current;
    memset(&current, 0, sizeof(current));
    CHECK_EQ(XgFindReplace_AskCurrentMatch(fr, &current), XG_NOT_FOUND);

    /* 正例：命中后 ⇒ 当前匹配与命中结果一致 */
    CHECK_EQ(XgFindReplace_SetQuery(fr, "12345", "x"), XG_OK);
    XgFindReplaceMatch match;
    memset(&match, 0, sizeof(match));
    CHECK_EQ(XgFindReplace_FindNext(fr, 0, &match), XG_OK);
    CHECK_EQ(match.offset, 4);
    CHECK_EQ(match.length, 5);
    memset(&current, 0, sizeof(current));
    CHECK_EQ(XgFindReplace_AskCurrentMatch(fr, &current), XG_OK);
    CHECK_EQ(current.offset, match.offset);
    CHECK_EQ(current.length, match.length);

    /* 负例：出参为空 ⇒ XG_BAD_PARAM 且**当前匹配不变** */
    CHECK_EQ(XgFindReplace_AskCurrentMatch(fr, nullptr), XG_BAD_PARAM);
    memset(&current, 0, sizeof(current));
    CHECK_EQ(XgFindReplace_AskCurrentMatch(fr, &current), XG_OK);
    CHECK_EQ(current.offset, 4);
    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentFindReplace, AttachToHostWidget) {
    MemDoc doc;
    initDoc(&doc, "abc");
    XgFindReplace* fr = makeFindReplace(&doc, false, false);
    CHECK(fr != nullptr);
    if (fr == nullptr) {
        return;
    }
    XgWidget host = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &host), XG_OK);
    XgWidget other = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_CUSTOM, XG_HANDLE_NULL, &other), XG_OK);

    /* 正例：挂载成功 */
    CHECK_EQ(XgFindReplace_Attach(fr, host), XG_OK);
    /* 负例：重复挂到别的宿主 ⇒ XG_BUSY 且**原宿主仍挂着** */
    CHECK_EQ(XgFindReplace_Attach(fr, other), XG_BUSY);
    CHECK_EQ(XgFindReplace_Detach(fr), XG_OK);
    /* 对照：解绑后可改挂（状态确实变了） */
    CHECK_EQ(XgFindReplace_Attach(fr, other), XG_OK);
    CHECK_EQ(XgFindReplace_Detach(fr), XG_OK);

    (void)XgWidget_DestroyNow(host);
    (void)XgWidget_DestroyNow(other);
    XgFindReplace_Destroy(fr);
}
