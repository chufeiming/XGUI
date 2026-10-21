/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestComponentBoundary.cpp
 *  模块:   tests（单元测试） / component / boundary（归属边界断言）
 *  职责:   断言 Component 层只含机制、不含业务语义（26 篇 §0.1 的推论 1）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **E4 里程碑的判据是"机制与业务解耦的边界断言"**（26 篇 §8）。本用例
 *      把这条判据变成**可执行**的断言：扫描 `src/Component/` 下的全部源文件，
 *      一旦出现业务语义词汇（公式语言、版本控制模型、工程文件格式、语言实现
 *      …）就判红。
 *
 *      **为什么用词表而不是靠人看**：边界是最容易在迭代中被"顺手加一点业务"
 *      侵蚀的地方；把它变成门禁，侵蚀会在当轮就被抓住，而不是等到示例层
 *      才发现"引擎里已经有了业务语义"。
 *
 *      **词表刻意保守**：只收录**明确属于业务语义**的词（公式、版本控制、
 *      工程文件格式、语言实现），不收录机制词（正则、token、折叠、缩进…）。
 *      匹配按**词边界**做（避免 "jsonp" 之类误判），大小写不敏感。
 *------------------------------------------------------------------------------
 *  依赖:   xgtest（断言与用例注册）、std::filesystem（仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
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

/// 业务语义词表（明确属于"应用语义"而非"机制"的词）。
const char* const kBusinessWords[] = {
    "formula",   /* 公式语言 */
    "spreadsheet", /* 电子表格 */
    "commit",    /* 版本控制模型 */
    "mercurial",
    "subversion",
    "vcs",
    "latex",
    "docx",
    "opendocument",
    "interpreter", /* 语言实现 */
    "bytecode",
    "opcode",
};

/// 五个组件的公共头（必须齐备 ⇒ 骨架已落地）。
const char* const kComponentHeaders[] = {
    "Component/Ribbon/Ribbon.h",
    "Component/CommandPalette/CommandPalette.h",
    "Component/PropertyGrid/PropertyGrid.h",
    "Component/FindReplace/FindReplace.h",
    "Component/CodeEditor/CodeEditor.h",
};

/// 推导仓库根（`__FILE__` 形如 `<root>/tests/Unit/Component/xxx.cpp`）。
bool findRepoRoot(std::string* out) {
    const std::string file(__FILE__);
    const std::string marker("tests/Unit/Component/");
    const size_t pos = file.find(marker);
    if (pos == std::string::npos) {
        return false;
    }
    *out = file.substr(0, pos);
    return true;
}

/// 是否为词字符。
bool isWordChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
           || c == '_';
}

/// 字符转小写。
char lowerAscii(char c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

/// 按词边界、不区分大小写地查找（命中返回 true）。
bool containsWord(const std::string& text, const char* word) {
    const std::string needle(word);
    const size_t nlen = needle.size();
    if (nlen == 0) {
        return false;
    }
    for (size_t i = 0; i + nlen <= text.size(); ++i) {
        if (i > 0 && isWordChar(text[i - 1])) {
            continue;
        }
        size_t k = 0;
        while (k < nlen && lowerAscii(text[i + k]) == lowerAscii(needle[k])) {
            ++k;
        }
        if (k != nlen) {
            continue;
        }
        const size_t after = i + nlen;
        if (after < text.size() && isWordChar(text[after])) {
            continue;
        }
        return true;
    }
    return false;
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

XG_TEST(ComponentBoundary, PublicHeadersAreLanded) {
    std::string root;
    CHECK(findRepoRoot(&root));
    if (root.empty()) {
        return;
    }
    for (size_t i = 0; i < sizeof(kComponentHeaders) / sizeof(kComponentHeaders[0]); ++i) {
        const fs::path path = fs::path(root) / "src" / kComponentHeaders[i];
        CHECK(fs::exists(path));
    }
}

XG_TEST(ComponentBoundary, NoBusinessSemanticsInComponentLayer) {
    std::string root;
    CHECK(findRepoRoot(&root));
    if (root.empty()) {
        return;
    }
    const fs::path dir = fs::path(root) / "src" / "Component";
    CHECK(fs::exists(dir));
    if (!fs::exists(dir)) {
        return;
    }
    int32_t fileCount = 0;
    int32_t violationCount = 0;
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(dir)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string ext = entry.path().extension().string();
        if (ext != ".h" && ext != ".cpp") {
            continue;
        }
        ++fileCount;
        const std::string content = readFile(entry.path());
        for (size_t w = 0; w < sizeof(kBusinessWords) / sizeof(kBusinessWords[0]); ++w) {
            if (containsWord(content, kBusinessWords[w])) {
                ++violationCount;
                xgtest::Fail(__FILE__, __LINE__, "no-business-semantics",
                             std::string("业务语义词 '") + kBusinessWords[w] + "' 出现在 "
                                 + entry.path().filename().string());
            }
        }
    }
    /* 扫描到的文件数必须为正（否则扫描本身是空转） */
    CHECK(fileCount > 0);
    CHECK_EQ(violationCount, 0);
}
