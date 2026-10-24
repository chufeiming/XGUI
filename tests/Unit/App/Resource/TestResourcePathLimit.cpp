/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestResourcePathLimit.cpp
 *  模块:   tests（单元测试） / app（应用与扩展） / resource（资源包路径长度限额）
 *  职责:   资源包**条目路径**越限时 XgResource_Open 的错误码与出参契约断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件只钉一件事**：公共头 `include/XGUI/App/Resource.h` 的
 *      `@retval XG_OVERFLOW 超出限额（12 篇 §2）` 对**包内条目路径**同样成立 ——
 *      条目路径长度 > `XG_APP_MAX_PATH_BYTES` 时 `XgResource_Open` 必须回
 *      `XG_OVERFLOW`（**不是**"内容损坏"码 `XG_APP_IO_OPEN_FAILED`）。层内其余三条
 *      限额（条目数 / 条目字节 / 总字节）本来就是 `XG_OVERFLOW` ⇒ 本条与它们**同形**。
 *
 *      **E0（失败不写出参）**：越限失败时出参句柄**不得被写**（公共头
 *      `@param[out] out …（失败时不写）`）⇒ 用**非空哨兵句柄**入参，失败后断言它
 *      **逐字节未变**（若实现写了 `XG_HANDLE_NULL`，哨兵断言同样能抓到）。
 *
 *      **限额前置 ＋ 边界含端点**：越限样本**刻意不带载荷**（路径行之后什么都没有）
 *      ⇒ 仍必须回 `XG_OVERFLOW` ⇒ 若实现改成"先校验载荷再判限额"，该码会退化成
 *      损坏码 ⇒ 报红；条目路径长度**恰等于** `XG_APP_MAX_PATH_BYTES` **不被**这条
 *      越限检查拒绝（层内判据是 `pathLen > XG_APP_MAX_PATH_BYTES`）⇒ 该例同时是
 *      越限用例的**正例对照**（证明被拒的是"超限路径"而不是"长路径"）。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/resource、app/application
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（闭合"公共头承诺 XG_OVERFLOW / 实现给
 *                       XG_APP_IO_OPEN_FAILED"这条层内违约）
 *============================================================================*/
#include <stdio.h>
#include <string.h>

#include <string>

#if defined(_WIN32)
#  include <process.h>
#else
#  include <unistd.h>
#endif

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppStore.h"
#include "App/Internal/AppTypes.h"

#include "XGUI/App/Resource.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

namespace {

/// 本进程 ID（临时包文件名按进程唯一 ⇒ 避免与同目录其它用例互相覆盖）。
long ProcessId() {
#if defined(_WIN32)
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}

/// 临时包文件名（**每进程唯一**；名字与 `tests/Unit/App/TestResource.cpp` 的
/// 临时包不同 ⇒ 同一工作目录下并存不互相覆盖）。
const std::string& bundleFileName() {
    static const std::string name =
        std::string("xgui_app_test_pathlimit_") + std::to_string(ProcessId()) + ".bundle";
    return name;
}

/// 临时包文件名（落在当前工作目录；用例结束即删）。
const char* const kBundleFile = bundleFileName().c_str();

/// 出参哨兵（**非空** ⇒ 失败路径若写了 `XG_HANDLE_NULL`，本断言同样能抓到）。
const XgResourceBundle kOutSentinel = static_cast<XgResourceBundle>(0x5A5A5A5A5A5A5A5Aull);

/// 造一份"单条目"包（条目路径由调用方给；载荷固定 1 字节 'x'）。
std::string buildBundle(const std::string& entryPath) {
    std::string out = "XGUIBUNDLE1\n";
    out += "1\n";
    out += entryPath;
    out += "\n";
    out += std::to_string(static_cast<int>(XG_RESOURCE_RAW));
    out += "\n";
    out += "1\n";
    out += "x\n";
    return out;
}

/// 造一份"路径行之后什么都没有"的包（**刻意不带载荷** ⇒ 检验限额前置）。
std::string buildTruncatedBundle(const std::string& entryPath) {
    std::string out = "XGUIBUNDLE1\n";
    out += "1\n";
    out += entryPath;
    out += "\n";
    return out;
}

/// 把内容写成文件。
bool writeFile(const std::string& content) {
    FILE* fp = fopen(kBundleFile, "wb");
    if (fp == nullptr) {
        return false;
    }
    const size_t written = fwrite(content.data(), 1u, content.size(), fp);
    fclose(fp);
    return written == content.size();
}

/// 删掉临时文件。
void removeFile() {
    std::remove(kBundleFile);
}

/// 复位 L9 进程级状态（用例之间必须隔离）。
void resetApp() {
    XgI_App_ResetAll();
}

}  // namespace

XG_TEST(AppResourcePathLimit, EntryPathOverLimitReturnsOverflow) {
    resetApp();
    /* 条目路径比上限多 1 字节 ⇒ 越限（上限含端点 ⇒ +1 才是越限）。 */
    const std::string overPath(static_cast<size_t>(XG_APP_MAX_PATH_BYTES) + 1u, 'p');
    CHECK(writeFile(buildBundle(overPath)));
    XgResourceBundle bundle = kOutSentinel;  /* E0：出参先置**非空**哨兵 */
    const XgStatus st = XgResource_Open(kBundleFile, &bundle);
    /* 公共头承诺：超出限额 ⇒ XG_OVERFLOW。 */
    CHECK_EQ(st, XG_OVERFLOW);
    /* 明确排除"内容损坏"码 ⇒ 这条断言正是本次闭合的违约点。 */
    CHECK_NE(st, XG_APP_IO_OPEN_FAILED);
    /* E0：失败不写出参 ⇒ 哨兵句柄逐字节未变。 */
    CHECK_EQ(bundle, kOutSentinel);
    removeFile();
}

XG_TEST(AppResourcePathLimit, OverLimitRejectedBeforePayload) {
    resetApp();
    /* 越限样本**刻意不带载荷**（路径行之后什么都没有）⇒ 限额必须在读载荷之前生效。 */
    const std::string overPath(static_cast<size_t>(XG_APP_MAX_PATH_BYTES) + 1u, 'p');
    CHECK(writeFile(buildTruncatedBundle(overPath)));
    XgResourceBundle bundle = kOutSentinel;
    const XgStatus st = XgResource_Open(kBundleFile, &bundle);
    /* 仍是限额码（不是"内容损坏"码）⇒ 证明限额检查前置。 */
    CHECK_EQ(st, XG_OVERFLOW);
    CHECK_NE(st, XG_APP_IO_OPEN_FAILED);
    CHECK_EQ(bundle, kOutSentinel);  /* E0 */
    removeFile();
}

XG_TEST(AppResourcePathLimit, EntryPathAtLimitAccepted) {
    resetApp();
    /* 边界：条目路径长度**恰等于**上限 ⇒ 不被这条越限检查拒绝。 */
    const std::string atLimit(static_cast<size_t>(XG_APP_MAX_PATH_BYTES), 'p');
    CHECK(writeFile(buildBundle(atLimit)));
    XgResourceBundle bundle = kOutSentinel;
    const XgStatus st = XgResource_Open(kBundleFile, &bundle);
    CHECK_EQ(st, XG_OK);
    CHECK(bundle != kOutSentinel);  /* 成功 ⇒ 出参被写成真句柄 */
    CHECK(bundle != XG_HANDLE_NULL);
    /* 护栏：框架断言**不中断**用例 ⇒ 空指针不得解引用 */
    if (bundle != XG_HANDLE_NULL) {
        CHECK_EQ(XgResource_Mount(bundle), XG_OK);
        XgResourceKind kind = XG_RESOURCE_UNKNOWN;
        const void* found = XgResource_Find(atLimit.c_str(), &kind);
        CHECK(found != nullptr);  /* 正例：恰在上限的路径仍查得到 */
        if (found != nullptr) {
            CHECK_EQ(kind, XG_RESOURCE_RAW);
            CHECK(strcmp(static_cast<const char*>(found), "x") == 0);
        }
        CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
        CHECK_EQ(XgResource_Close(bundle), XG_OK);
    }
    removeFile();
}

XG_TEST(AppResourcePathLimit, ShortPathAccepted) {
    resetApp();
    /* 正例对照：普通短路径的包照常打开（证明上面的负例不是"包一律打不开"）。 */
    CHECK(writeFile(buildBundle("a.txt")));
    XgResourceBundle bundle = kOutSentinel;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK(bundle != XG_HANDLE_NULL);
    if (bundle != XG_HANDLE_NULL) {
        CHECK_EQ(XgResource_Mount(bundle), XG_OK);
        CHECK(XgResource_Find("a.txt", nullptr) != nullptr);
        CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
        CHECK_EQ(XgResource_Close(bundle), XG_OK);
    }
    removeFile();
}
