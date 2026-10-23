/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestExampleBoundary.cpp
 *  模块:   tests（单元测试） / examples / boundary（示例层归属边界断言）
 *  职责:   断言示例层"只组装、不造控件"，且每个示例都有入口/模型/注册/边界说明
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **E5 里程碑的判据是"产品级验收清单通过；且未自行实现任何控件"**
 *      （26 篇 §8）。前半句由各示例自己的自检 + ctest 覆盖；**后半句由本用例
 *      变成可执行断言**。
 *      **为什么用"禁调用清单"而不是"靠人看"**：归属错位最容易在迭代中被
 *      "顺手加一点自绘"侵蚀；把它变成门禁，侵蚀会在当轮就被抓住。
 *
 *      **清单内容**（三类"自己实现控件"的手法）：
 *        ① 直接发绘制命令（`XgPaintSink_Emit` / `XgPaintCmd`）——绕过控件层；
 *        ② 自定义控件的绘制/钩子（`XgWidget_SetPaintHandler` /
 *           `XgWidget_SetHooks` / `XgItem_*`）——自己在画 ⇒ 自造控件；
 *        ③ 引用引擎**内部私有头**（`Widget/Internal/` / `Component/Internal/`）
 *           ——示例应当只用公共面 + Component 的公开头。
 *
 *      **扫描前先剥注释**：注释里提到某个 API 不等于调用它（否则本用例的
 *      说明文字会把自己也判红）。
 *------------------------------------------------------------------------------
 *  依赖:   xgtest（断言与用例注册）、std::filesystem（仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E5 示例批次 B4）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

/// 六个示例的目录名（26 篇 §4 的 B4 批次）。
const char* const kApps[] = {"textpad", "ribbon", "wordpad", "sheet", "ideshell", "codeview"};

/// "自造控件"的禁调用清单（命中即判红）。
struct Forbidden {
    const char* api;    ///< 被禁的 API
    const char* reason; ///< 为什么被禁
};

const Forbidden kForbidden[] = {
    {"XgPaintSink_Emit", "直接发绘制命令 ⇒ 绕过控件层（自绘）"},
    {"XgPaintSink_Create", "示例自己建绘制接收器 ⇒ 绕过控件层"},
    {"XgPaintCmd", "示例自己构造绘制命令 ⇒ 绕过控件层"},
    {"XgWidget_SetPaintHandler", "自定义控件绘制 ⇒ 自造控件（应用宿主绘制）"},
    {"XgWidget_SetHooks", "子类化控件（measure/arrange/hit/paint）⇒ 自造控件"},
    {"XgItem_Create", "自造绘制项 ⇒ 自绘"},
    {"XgItem_SetPaintHandler", "自造绘制项 ⇒ 自绘"},
    {"Widget/Internal/", "引用引擎内部私有头 ⇒ 示例应当只用公共面"},
    {"Component/Internal/", "引用 Component 内部私有头 ⇒ 示例应当只用公开头"},
};

/// 推导仓库根（`__FILE__` 形如 `<root>/tests/Unit/Examples/xxx.cpp`）。
bool findRepoRoot(std::string* out) {
    const std::string file(__FILE__);
    const std::string marker("tests/Unit/Examples/");
    const size_t pos = file.find(marker);
    if (pos == std::string::npos) {
        return false;
    }
    *out = file.substr(0, pos);
    return true;
}

/// 剥掉注释（避免说明文字里的 API 名造成误判）。
std::string stripComments(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool inBlock = false;
    bool inLine = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const char next = (i + 1 < text.size()) ? text[i + 1] : '\0';
        if (inBlock) {
            if (c == '*' && next == '/') {
                inBlock = false;
                ++i;
            }
            continue;
        }
        if (inLine) {
            if (c == '\n') {
                inLine = false;
                out.push_back(c);
            }
            continue;
        }
        if (c == '/' && next == '*') {
            inBlock = true;
            ++i;
            continue;
        }
        if (c == '/' && next == '/') {
            inLine = true;
            ++i;
            continue;
        }
        out.push_back(c);
    }
    return out;
}

/// 是否是"词字符"（字母/数字/下划线）——用于判断名字是否是独立一项。
bool isWordChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/// 读整个文件。
std::string readFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return std::string();
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

}  // namespace

XG_TEST(ExampleBoundary, ExamplesDoNotDrawTheirOwnWidgets) {
    std::string root;
    CHECK(findRepoRoot(&root));
    if (root.empty()) {
        return;
    }
    const fs::path examples = fs::path(root) / "examples";
    CHECK(fs::exists(examples));
    if (!fs::exists(examples)) {
        return;
    }
    int32_t fileCount = 0;
    int32_t violationCount = 0;
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(examples)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string ext = entry.path().extension().string();
        if (ext != ".h" && ext != ".cpp") {
            continue;
        }
        ++fileCount;
        const std::string content = stripComments(readFile(entry.path()));
        for (size_t w = 0; w < sizeof(kForbidden) / sizeof(kForbidden[0]); ++w) {
            if (content.find(kForbidden[w].api) != std::string::npos) {
                ++violationCount;
                xgtest::Fail(__FILE__, __LINE__, "no-self-drawn-widget",
                             std::string("示例出现自造控件手法 '") + kForbidden[w].api + "'（" +
                                 kForbidden[w].reason + "）：" + entry.path().filename().string());
            }
        }
    }
    /* 扫描到的文件数必须为正（否则扫描本身是空转 ⇒ 假绿灯）。 */
    CHECK(fileCount > 0);
    CHECK(violationCount == 0);
}

XG_TEST(ExampleBoundary, EveryExampleHasEntryModelAndBoundaryNote) {
    std::string root;
    CHECK(findRepoRoot(&root));
    if (root.empty()) {
        return;
    }
    const fs::path examples = fs::path(root) / "examples";
    for (size_t i = 0; i < sizeof(kApps) / sizeof(kApps[0]); ++i) {
        const std::string app(kApps[i]);
        const fs::path dir = examples / app;
        CHECK(fs::exists(dir));
        if (!fs::exists(dir)) {
            continue;
        }
        /* ① 可跑入口。 */
        CHECK(fs::exists(dir / "Main.cpp"));
        /* ② 边界说明（README）。 */
        CHECK(fs::exists(dir / "README.md"));
        /* ③ 私有业务模型（header-only；至少一个 .h）。 */
        int32_t headerCount = 0;
        for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
            if (entry.is_regular_file() && entry.path().extension().string() == ".h") {
                ++headerCount;
            }
        }
        CHECK(headerCount >= 1);
    }
}

XG_TEST(ExampleBoundary, EveryExampleIsRegisteredInCmakeAndCtest) {
    std::string root;
    CHECK(findRepoRoot(&root));
    if (root.empty()) {
        return;
    }
    const fs::path cmake = fs::path(root) / "examples" / "CMakeLists.txt";
    CHECK(fs::exists(cmake));
    if (!fs::exists(cmake)) {
        return;
    }
    const std::string content = readFile(cmake);
    /* ① 六个应用必须**逐个列在目标列表里**（不是"文件某处出现过这个名字"）。 */
    const size_t listBegin = content.find("set(XGUI_EXAMPLE_TARGETS");
    CHECK(listBegin != std::string::npos);
    if (listBegin == std::string::npos) {
        return;
    }
    const size_t listEnd = content.find(')', listBegin);
    CHECK(listEnd != std::string::npos);
    if (listEnd == std::string::npos) {
        return;
    }
    const std::string list = content.substr(listBegin, listEnd - listBegin);
    for (size_t i = 0; i < sizeof(kApps) / sizeof(kApps[0]); ++i) {
        const std::string app(kApps[i]);
        bool listed = false;
        size_t pos = 0;
        while (!listed) {
            const size_t hit = list.find(app, pos);
            if (hit == std::string::npos) {
                break;
            }
            /* 该名字必须是列表里的**独立一项**（前后不是字母/数字/下划线）。 */
            const char before = (hit == 0) ? ' ' : list[hit - 1];
            const char after = list[hit + app.size()];
            const bool boundaryBefore = !isWordChar(before);
            const bool boundaryAfter = !isWordChar(after);
            if (boundaryBefore && boundaryAfter) {
                listed = true;
            }
            pos = hit + 1;
        }
        CHECK(listed);
    }
    /* ② 每个示例都必须有可执行目标与 ctest 条目（通用循环模板 ⇒ 逐个生效）。 */
    CHECK(content.find("add_executable(xgui_example_") != std::string::npos);
    CHECK(content.find("add_test(NAME xgui_example_") != std::string::npos);
    CHECK(content.find("target_link_libraries(xgui_example_") != std::string::npos);
    /* ③ 示例**不进核心库**：CMake 里不得把示例挂到 xgui_core 上。 */
    CHECK(content.find("target_link_libraries(xgui_core") == std::string::npos);
}
