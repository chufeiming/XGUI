/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestResource.cpp
 *  模块:   tests（单元测试） / app/resource（资源包与资源查找）
 *  职责:   App/Resource.h 6 个导出的正常/错误/限额/挂载顺序路径断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **包格式由本层定义**（见 src/App/Resource.cpp 的文件头）：测试按同一格式
 *      现场造包（`XGUIBUNDLE1\n<条目数>\n<路径>\n<种类>\n<字节数>\n<载荷>\n`），
 *      造包的临时文件落在**当前工作目录**（ctest 的工作目录是构建目录），
 *      用例结束即删除。
 *      **临时包文件名必须带进程号（每进程唯一）**：ctest 的 `xgui_unit` 与
 *      `xgui_contracts` 现在是**两个独立可执行文件**、且**工作目录不同**
 *      （tests/CMakeLists.txt 里各自 WORKING_DIRECTORY 到不同子目录）⇒ 两者
 *      的临时包天然落在不同目录。
 *      但**进程号后缀仍然保留**：它是"每进程唯一"的第二道保险——若将来出现
 *      "同一目录、同一时刻两个实例"的场景（例如有人手工并发跑两遍），
 *      固定名依然会互相覆盖。
 *      若临时包用固定文件名，实例 A 写的包会被实例 B 的"写/删"覆盖 ⇒ A 打开到的
 *      可能是 B 的内容（B 的包），或 B 刚删掉文件导致 A 直接打开失败 ⇒ 表现为
 *      **非确定性的断言失败**，并因下面的"断言不中断"约定放大成**空指针崩溃**。
 *      （实测：ASan 构型并发双跑 20/20 轮必现，单跑 0/20；ASan 只是把窗口拉宽。）
 *
 *      **后挂载优先**是本层的核心契约：两个包含同名资源时，后挂载的赢；
 *      卸载后挂载的那个 ⇒ 之前那个重新可见。
 *      **负例为何非空转**：每个负例都配同入口同形状的正例，并断言
 *      ① 正例确实读到了内容，② 负例**读不到**（返回码/空指针）且状态没被改。
 *
 *      **断言失败不中断 ⇒ 指针必须护着解引用**：本框架的断言**不中断用例**
 *      （见 Framework/Assert.h），所以"CHECK(p != nullptr)"**不会**阻止随后的
 *      `strcmp(p, ...)` 执行 ⇒ 一旦前置条件不成立就是**解引用空指针**（SIGSEGV），
 *      整个二进制在那一行夭折、后续用例一条断言都不再上报。故凡是"CHECK 过的
 *      指针"，解引用处一律加 `if (p != nullptr)` 护栏（断言本身一条不减）。
 *      **两段式口径**：`XgResource_ReadBytes` 的"需求字节数"**含结尾 NUL**
 *      （与厂内两段式文本交付 `XgI_CopyTwoStage` 同口径，见
 *      `Platform/Internal/SurfaceImpl.h`）：查询（buf=NULL/cap=0）与缓冲不足
 *      （XG_OVERFLOW）都写**需求长度**（载荷 + 1），成功则写**实际长度**
 *      （不含结尾 NUL）且内容以 NUL 结尾。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/resource、app/application
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：资源包测试）
 *      2026-10-21  rev2  修 ReadBytes 用例的两段式期望：需求字节数含结尾 NUL
 *                       （10 ⇒ 11），并补 NUL 结尾断言、cap 恰等于载荷长度的
 *                       边界负例、非法 buf/cap 组合负例与两段式闭环正例
 *      2026-10-22  rev3  修并发下的非确定性失败：临时包文件名改为**按进程唯一**
 *                       （原固定名 ⇒ xgui_unit 与 xgui_contracts 两个 ctest 条目
 *                       跑同一二进制、同一工作目录，并发时互相覆盖临时包）；并给
 *                       "CHECK 过的指针"的解引用加空指针护栏（框架断言不中断用例，
 *                       否则前置条件不成立时是解引用空指针 ⇒ SIGSEGV 掩盖后续用例）
 *      2026-10-22  rev4  两个 ctest 条目已拆成**两个独立二进制 + 两个不同工作
 *                       目录** ⇒ 同步更新本文件里描述旧结构的注释（**断言未改**）
 *      2026-10-23  rev5  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include <stddef.h>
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

#include "XGUI/App/Application.h"
#include "XGUI/App/Locale.h"
#include "XGUI/App/Resource.h"
#include "XGUI/Core/Status.h"

namespace {

/// 本进程 ID（临时包文件名按进程唯一 ⇒ 见 bundleFileName 的说明）。
/// 跨平台取法与 examples/Support/FileIO.cpp 的 ProcessId() 同源。
long ProcessId() {
#if defined(_WIN32)
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}

/// 临时包文件名（**每进程唯一**）。
///
/// ⚠ **为什么仍带进程号**：`xgui_unit` 与 `xgui_contracts` 现在是**两个独立
///   可执行文件 + 两个不同的工作目录**（结构上已消除"同目录并发覆盖"），
///   但进程号后缀是**第二道保险**：任何"同一目录、同一时刻、两个实例"的场景
///   （例如有人手工并发跑两遍）下，固定文件名仍会互相覆盖 ⇒ A 打开到的可能是
///   B 的内容，或 B 删掉文件后 A 打开直接失败 ⇒ 非确定性失败。
///   进程号后缀让每个实例只碰自己那份文件 ⇒ 并发互不干扰。
const std::string& bundleFileName() {
    static const std::string name =
        std::string("xgui_app_test_bundle_") + std::to_string(ProcessId()) + ".bin";
    return name;
}

/// 临时包文件名（落在当前工作目录；用例结束即删）。
const char* const kBundleFile = bundleFileName().c_str();

/// 造一份包内容（文本化格式，见 src/App/Resource.cpp 的文件头）。
std::string buildBundle(const std::string& entryPath, uint32_t kind, const std::string& payload) {
    std::string out = "XGUIBUNDLE1\n";
    out += "1\n";
    out += entryPath;
    out += "\n";
    out += std::to_string(kind);
    out += "\n";
    out += std::to_string(payload.size());
    out += "\n";
    out += payload;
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

XG_TEST(AppResource, OpenMountFindRead) {
    resetApp();
    const std::string payload = "hello-resource";
    CHECK(writeFile(buildBundle("icons/logo.txt", XG_RESOURCE_TEXT, payload)));
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK(bundle != XG_HANDLE_NULL);  /* 正例：包被真正打开 */
    CHECK_EQ(XgResource_Mount(bundle), XG_OK);

    XgResourceKind kind = XG_RESOURCE_UNKNOWN;
    const void* found = XgResource_Find("icons/logo.txt", &kind);
    CHECK(found != nullptr);  /* 正例：找得到 */
    CHECK_EQ(kind, XG_RESOURCE_TEXT);
    /* 护栏：框架断言**不中断**用例 ⇒ found 为空时不得解引用（否则 SIGSEGV 掩盖后续用例） */
    if (found != nullptr) {
        CHECK(strcmp(static_cast<const char*>(found), payload.c_str()) == 0);
    }

    char buffer[64];
    int32_t len = 0;
    CHECK_EQ(XgResource_ReadBytes("icons/logo.txt", buffer, 64, &len), XG_OK);
    CHECK_EQ(len, static_cast<int32_t>(payload.size()));  /* 实际长度（不含结尾 NUL） */
    CHECK_EQ(buffer[payload.size()], '\0');               /* 内容以 NUL 结尾（公共头契约） */
    CHECK(strcmp(buffer, payload.c_str()) == 0);

    CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    removeFile();
}

XG_TEST(AppResource, OpenMissingFileRejected) {
    resetApp();
    XgResourceBundle bundle = XG_HANDLE_NULL;
    /* 负例：文件不存在 ⇒ XG_APP_IO_OPEN_FAILED（**不是** XG_NOT_FOUND：
     * "打开失败"与"查找失败"语义不同，报 NOT_FOUND 会让宿主以为文件不存在
     *  从而错误地创建它） */
    CHECK_EQ(XgResource_Open("xgui_app_test_no_such_file.bin", &bundle), XG_APP_IO_OPEN_FAILED);
    CHECK_EQ(bundle, XG_HANDLE_NULL);
    /* 负例：空路径 / 空出参 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgResource_Open("", &bundle), XG_BAD_PARAM);
    CHECK_EQ(XgResource_Open(kBundleFile, nullptr), XG_BAD_PARAM);
    /* 正例对照：造一个合法包 ⇒ 打开成功 */
    CHECK(writeFile(buildBundle("a.txt", XG_RESOURCE_RAW, "x")));
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK(bundle != XG_HANDLE_NULL);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    removeFile();
}

XG_TEST(AppResource, OpenBadFormatRejected) {
    resetApp();
    CHECK(writeFile(std::string("NOT-A-BUNDLE\n")));
    XgResourceBundle bundle = XG_HANDLE_NULL;
    /* 负例：魔数不符（格式不符）⇒ XG_APP_IO_OPEN_FAILED */
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_APP_IO_OPEN_FAILED);
    CHECK_EQ(bundle, XG_HANDLE_NULL);
    /* 负例：结构损坏（条目数缺失）⇒ XG_APP_IO_OPEN_FAILED */
    CHECK(writeFile(std::string("XGUIBUNDLE1\n")));
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_APP_IO_OPEN_FAILED);
    /* 正例对照：格式正确 ⇒ 打开成功 */
    CHECK(writeFile(buildBundle("a.txt", XG_RESOURCE_RAW, "x")));
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK(bundle != XG_HANDLE_NULL);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    removeFile();
}

XG_TEST(AppResource, MountTwiceRejected) {
    resetApp();
    CHECK(writeFile(buildBundle("a.txt", XG_RESOURCE_RAW, "x")));
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK_EQ(XgResource_Mount(bundle), XG_OK);
    /* 负例：重复挂载 ⇒ XG_ALREADY_EXISTS */
    CHECK_EQ(XgResource_Mount(bundle), XG_ALREADY_EXISTS);
    /* 正例对照：卸载后可以再挂载 */
    CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
    CHECK_EQ(XgResource_Mount(bundle), XG_OK);
    CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    removeFile();
}

XG_TEST(AppResource, UnmountNotMountedRejected) {
    resetApp();
    CHECK(writeFile(buildBundle("a.txt", XG_RESOURCE_RAW, "x")));
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    /* 负例：未挂载就卸载 ⇒ XG_NOT_FOUND */
    CHECK_EQ(XgResource_Unmount(bundle), XG_NOT_FOUND);
    /* 正例对照：挂载后卸载成功 */
    CHECK_EQ(XgResource_Mount(bundle), XG_OK);
    CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    removeFile();
}

XG_TEST(AppResource, CloseWhileMountedRejected) {
    resetApp();
    CHECK(writeFile(buildBundle("a.txt", XG_RESOURCE_RAW, "x")));
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK_EQ(XgResource_Mount(bundle), XG_OK);
    /* 负例：挂载中关闭 ⇒ XG_IN_USE */
    CHECK_EQ(XgResource_Close(bundle), XG_IN_USE);
    /* 正例对照：卸载后关闭成功 */
    CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    removeFile();
}

XG_TEST(AppResource, FindMissingReturnsNull) {
    resetApp();
    CHECK(writeFile(buildBundle("a.txt", XG_RESOURCE_RAW, "x")));
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK_EQ(XgResource_Mount(bundle), XG_OK);
    XgResourceKind kind = XG_RESOURCE_KIND_IMAGE;
    /* 负例：查不到 ⇒ 空指针（且不写 kind） */
    CHECK(XgResource_Find("no/such/entry.txt", &kind) == nullptr);
    CHECK_EQ(kind, XG_RESOURCE_KIND_IMAGE);
    /* 负例：空路径 */
    CHECK(XgResource_Find(nullptr, &kind) == nullptr);
    /* 正例对照：已挂载的条目查得到 */
    CHECK(XgResource_Find("a.txt", &kind) != nullptr);
    CHECK_EQ(kind, XG_RESOURCE_RAW);
    CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    removeFile();
}

XG_TEST(AppResource, ReadBytesOverflowAndTwoStage) {
    resetApp();
    const std::string payload = "0123456789";
    CHECK(writeFile(buildBundle("a.txt", XG_RESOURCE_RAW, payload)));
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK_EQ(XgResource_Mount(bundle), XG_OK);
    int32_t needed = 0;
    /* 两段式：先查需求长度。**需求字节数含结尾 NUL**（与厂内两段式文本交付
     * `XgI_CopyTwoStage` 同口径：查询写需求长度、成功写实际长度不含 NUL）⇒
     * 10 字节载荷的需求长度是 11（不是 10）。 */
    CHECK_EQ(XgResource_ReadBytes("a.txt", nullptr, 0, &needed), XG_OK);
    CHECK_EQ(needed, 11);
    /* 负例：缓冲不足 ⇒ XG_OVERFLOW 且写回需求长度（含结尾 NUL） */
    char small[4];
    int32_t smallLen = 0;
    CHECK_EQ(XgResource_ReadBytes("a.txt", small, 4, &smallLen), XG_OVERFLOW);
    CHECK_EQ(smallLen, 11);
    /* 负例（边界）：cap 恰等于载荷字节数（10）⇒ 仍差结尾 NUL ⇒ XG_OVERFLOW
     * （若实现把需求长度报成 10，这里就会越界写 1 字节 ⇒ ASan 可抓） */
    char exact[10];
    int32_t exactLen = 0;
    CHECK_EQ(XgResource_ReadBytes("a.txt", exact, 10, &exactLen), XG_OVERFLOW);
    CHECK_EQ(exactLen, 11);
    /* 负例：buf/cap 的其余非法组合 ⇒ XG_BAD_PARAM（buf 非空但 cap 为 0；
     * buf 为空但 cap 非 0） */
    char one[1];
    int32_t badLen = 0;
    CHECK_EQ(XgResource_ReadBytes("a.txt", one, 0, &badLen), XG_BAD_PARAM);
    CHECK_EQ(XgResource_ReadBytes("a.txt", nullptr, 4, &badLen), XG_BAD_PARAM);
    /* 负例：资源不存在 */
    int32_t missLen = 0;
    CHECK_EQ(XgResource_ReadBytes("no.txt", small, 4, &missLen), XG_NOT_FOUND);
    /* 正例对照：缓冲足够 ⇒ 读出全部内容（且以 NUL 结尾） */
    char buffer[32];
    int32_t len = 0;
    CHECK_EQ(XgResource_ReadBytes("a.txt", buffer, 32, &len), XG_OK);
    CHECK_EQ(len, 10);
    CHECK(memcmp(buffer, payload.data(), 10) == 0);
    CHECK_EQ(buffer[10], '\0');
    /* 正例对照（两段式闭环）：按查询给出的需求长度**精确**分配 ⇒ 恰好够用 */
    char exactFit[11];
    int32_t exactFitLen = 0;
    CHECK_EQ(XgResource_ReadBytes("a.txt", exactFit, needed, &exactFitLen), XG_OK);
    CHECK_EQ(exactFitLen, 10);
    CHECK(strcmp(exactFit, payload.c_str()) == 0);
    CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    removeFile();
}

XG_TEST(AppResource, LaterMountWins) {
    resetApp();
    const std::string first = "first";
    const std::string second = "second";
    CHECK(writeFile(buildBundle("shared.txt", XG_RESOURCE_RAW, first)));
    XgResourceBundle bundleA = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundleA), XG_OK);
    CHECK_EQ(XgResource_Mount(bundleA), XG_OK);
    CHECK(writeFile(buildBundle("shared.txt", XG_RESOURCE_RAW, second)));
    XgResourceBundle bundleB = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundleB), XG_OK);
    CHECK_EQ(XgResource_Mount(bundleB), XG_OK);

    const void* found = XgResource_Find("shared.txt", nullptr);
    CHECK(found != nullptr);
    /* 正例：后挂载优先 */
    /* 护栏：断言不中断 ⇒ 空指针不得解引用 */
    if (found != nullptr) {
        CHECK(strcmp(static_cast<const char*>(found), second.c_str()) == 0);
    }

    /* 卸载后挂载的那个 ⇒ 前一个重新可见 */
    CHECK_EQ(XgResource_Unmount(bundleB), XG_OK);
    found = XgResource_Find("shared.txt", nullptr);
    CHECK(found != nullptr);
    if (found != nullptr) {
        CHECK(strcmp(static_cast<const char*>(found), first.c_str()) == 0);
    }

    CHECK_EQ(XgResource_Unmount(bundleA), XG_OK);
    CHECK_EQ(XgResource_Close(bundleA), XG_OK);
    CHECK_EQ(XgResource_Close(bundleB), XG_OK);
    removeFile();
}

XG_TEST(AppResource, AppDestroyBlockedByMountedBundle) {
    resetApp();
    XgAppConfig config;
    memset(&config, 0, sizeof(config));
    config.structSize = static_cast<int32_t>(sizeof(XgAppConfig));
    config.appName = "res-test";
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    CHECK(writeFile(buildBundle("a.txt", XG_RESOURCE_RAW, "x")));
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK_EQ(XgResource_Mount(bundle), XG_OK);
    /* 负例：还有资源包挂着 ⇒ 应用实例不能销毁 */
    CHECK_EQ(XgApplication_Destroy(app), XG_IN_USE);
    /* 正例对照：卸载后销毁成功 */
    CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    removeFile();
}

XG_TEST(AppResource, MountedTextFeedsTranslationLookup) {
    resetApp();
    XgLocaleDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(XgLocaleDesc));
    desc.language = "zh-Hans-CN";
    desc.direction = -1;
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(&desc, &locale), XG_OK);
    bool found = false;
    CHECK_EQ(XgLocale_AskMissing(locale, "greeting", &found), XG_OK);
    CHECK(!found);  /* 负例：还没挂资源包 ⇒ 查不到 */

    CHECK(writeFile(buildBundle("locale/zh/greeting.txt", XG_RESOURCE_TEXT, "greeting=\xE4\xBD\xA0\xE5\xA5\xBD\n")));
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK_EQ(XgResource_Open(kBundleFile, &bundle), XG_OK);
    CHECK_EQ(XgResource_Mount(bundle), XG_OK);
    /* 正例：挂上资源包后查得到 */
    CHECK_EQ(XgLocale_AskMissing(locale, "greeting", &found), XG_OK);
    CHECK(found);
    CHECK_EQ(XgResource_Unmount(bundle), XG_OK);
    CHECK_EQ(XgResource_Close(bundle), XG_OK);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
    removeFile();
}
