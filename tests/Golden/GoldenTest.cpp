/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   GoldenTest.cpp
 *  模块:   tests（黄金快照） / golden（快照比对器自测）
 *  职责:   黄金快照比对器（tools/golden.py）的自证：正例必须绿、负例必须红
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **夹具由引擎自己的 PNG 编码器产出**：夹具用 examples/Support/ImageIO.h
 *      的 PngEncode 写盘（自研 inflate/deflate，无第三方依赖），比对交给
 *      tools/golden.py 执行。于是一份夹具同时验证两件事：
 *        1. 比对器的**判定语义**（通过 / 判红 / SKIPPED）；
 *        2. 比对器的 **PNG 读回与引擎的 PNG 写出语义一致**——若读回解析错了
 *           （行距、滤波、通道序），差异统计不可能恰好等于期望值。
 *
 *      **负例是重点**：只测正例的门禁是"看起来测了"的假绿灯。本文件对每个
 *      判定分支都配了"**必须判红**"的负例：差 1 个像素在 ±0 档判红、
 *      尺寸不一致判红、R/B 色序互换在灰度档判红。
 *
 *      **SKIPPED 必须被当成 SKIPPED**：基线缺失时比对器返回 0，但输出里必须
 *      带 "SKIPPED" 字样——门禁编排据此如实登记为"已登记的门禁空洞"，
 *      而不是"通过"（与 tools/a11y_gate.py 同一纪律）。
 *------------------------------------------------------------------------------
 *  依赖:   tools/golden（门禁脚本，经解释器驱动）、xgsupport（PNG 编解码）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W2-O100：黄金快照门禁基建）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "ImageIO.h"

#ifndef XGUI_GOLDEN_PYTHON
#define XGUI_GOLDEN_PYTHON ""
#endif
#ifndef XGUI_GOLDEN_REPO_ROOT
#define XGUI_GOLDEN_REPO_ROOT ""
#endif

namespace {

/// 夹具目录（相对当前工作目录；ctest 在构建目录里跑）。
const char* kTmpDir = "golden-selftest";

/// 拼出 tools/golden.py 的绝对路径。
std::string goldenTool() {
    return std::string(XGUI_GOLDEN_REPO_ROOT) + "/tools/golden.py";
}

/// 夹具文件的绝对路径。
std::string fixture(const std::string& name) {
    return std::string(kTmpDir) + "/" + name;
}

/// 读整个文件（读不到返回空串）。
std::string readAll(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return std::string();
    }
    std::string out;
    char buf[1024];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
    }
    std::fclose(f);
    return out;
}

/// 写文件。
bool writeAll(const std::string& path, const std::vector<uint8_t>& data) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) {
        return false;
    }
    const size_t n = std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    return n == data.size();
}

/// 把子进程退出码折算成退出码（POSIX 下 system() 返回的是 wait 状态）。
int exitCodeOf(int raw) {
#ifdef _WIN32
    return raw;
#else
    if (raw < 0) {
        return raw;
    }
    if ((raw & 0x7F) != 0) {
        return 128 + (raw & 0x7F);
    }
    return (raw >> 8) & 0xFF;
#endif
}

/// 跑一次 tools/golden.py，返回退出码；stdout+stderr 收进 out。
///
/// @param[in]  args golden.py 的参数。
/// @param[out] out  合并后的输出。
/// @return golden.py 的退出码（0=通过/SKIPPED，1=判红，2=用法错误）。
int runGolden(const std::string& args, std::string* out) {
    const std::string logPath = fixture("golden-output.txt");
    const std::string cmd = "\"" + std::string(XGUI_GOLDEN_PYTHON) + "\" \"" +
                            goldenTool() + "\" " + args + " > \"" + logPath + "\" 2>&1";
    const int raw = std::system(cmd.c_str());
    if (out != nullptr) {
        *out = readAll(logPath);
    }
    return exitCodeOf(raw);
}

/// 造一张 w×h 的 RGBA 图：颜色由 (x,y) 决定，便于定位差异像素。
std::vector<uint8_t> makeImage(int32_t w, int32_t h) {
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            const size_t off = (static_cast<size_t>(y) * static_cast<size_t>(w) +
                                static_cast<size_t>(x)) * 4u;
            rgba[off] = static_cast<uint8_t>((x * 37) & 0xFF);
            rgba[off + 1] = static_cast<uint8_t>((y * 53) & 0xFF);
            rgba[off + 2] = static_cast<uint8_t>((x * y) & 0xFF);
            rgba[off + 3] = 255u;
        }
    }
    return rgba;
}

/// 造一张 R/B 通道互换的图（子像素抗锯齿的典型症状）。
std::vector<uint8_t> makeImageSwapped(int32_t w, int32_t h) {
    std::vector<uint8_t> rgba = makeImage(w, h);
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        const uint8_t t = rgba[i];
        rgba[i] = rgba[i + 2];
        rgba[i + 2] = t;
    }
    return rgba;
}

/// 用引擎自己的 PNG 编码器把 RGBA 写成 PNG。
bool writePng(const std::string& path, int32_t w, int32_t h,
              const std::vector<uint8_t>& rgba) {
    std::vector<uint8_t> png;
    if (!xgsupport::PngEncode(w, h, rgba.data(), png)) {
        return false;
    }
    return writeAll(path, png);
}

/// 造基线夹具（4×4）。
bool makeBase() {
    return writePng(fixture("base.png"), 4, 4, makeImage(4, 4));
}

/// 造"单像素差 1"的夹具。
bool makeDeltaOne() {
    std::vector<uint8_t> rgba = makeImage(4, 4);
    const size_t off = (static_cast<size_t>(1) * 4u + 2u) * 4u;  // 像素 (2,1)
    rgba[off] = static_cast<uint8_t>(rgba[off] + 1u);
    return writePng(fixture("delta1.png"), 4, 4, rgba);
}

/// 造"尺寸不同"的夹具（8×8）。
bool makeBig() {
    return writePng(fixture("big.png"), 8, 8, makeImage(8, 8));
}

/// 造"R/B 色序互换"的夹具。
bool makeSwapped() {
    return writePng(fixture("swapped.png"), 4, 4, makeImageSwapped(4, 4));
}

/// 拼出"单对文件模式"的参数串。
std::string pairArgs(const std::string& base, const std::string& cur,
                     const std::string& tier) {
    return "--check --baseline \"" + fixture(base) + "\" --current \"" + fixture(cur) +
           "\" --tolerance " + tier;
}

} // namespace

/* ── 正例 ─────────────────────────────────────────────────────────────────── */

XG_TEST(Golden, IdenticalImagesPass) {
    CHECK(makeBase());
    std::string out;
    const int rc = runGolden(pairArgs("base.png", "base.png", "none"), &out);
    CHECK_EQ(rc, 0);
    CHECK(out.find("verdict=PASS") != std::string::npos);
}

XG_TEST(Golden, SinglePixelDeltaPassesGrayAa) {
    CHECK(makeBase());
    CHECK(makeDeltaOne());
    std::string out;
    /* ±1 档：单像素差 1 **必须通过** */
    const int rc = runGolden(pairArgs("base.png", "delta1.png", "gray-aa"), &out);
    CHECK_EQ(rc, 0);
    CHECK(out.find("verdict=PASS") != std::string::npos);
}

XG_TEST(Golden, ColorSwapPassesOnlyInSubpixelTier) {
    CHECK(makeBase());
    CHECK(makeSwapped());
    std::string out;
    /* 子像素档：允许 R/B 色序互换 ⇒ 通过（且必须**报出**色序差异数） */
    const int rc = runGolden(pairArgs("base.png", "swapped.png", "subpixel-aa"), &out);
    CHECK_EQ(rc, 0);
    CHECK(out.find("verdict=PASS") != std::string::npos);
    CHECK(out.find("色序差异") != std::string::npos);
}

/* ── 负例（必须判红） ─────────────────────────────────────────────────────── */

XG_TEST(Golden, SinglePixelDeltaFailsExactTier) {
    CHECK(makeBase());
    CHECK(makeDeltaOne());
    std::string out;
    /* ±0 档：同一个差 1 的像素 **必须判红** */
    const int rc = runGolden(pairArgs("base.png", "delta1.png", "none"), &out);
    CHECK_EQ(rc, 1);
    CHECK(out.find("verdict=FAIL") != std::string::npos);
    /* 差异统计必须给出：差异像素数与最大通道差 */
    CHECK(out.find("差异 1") != std::string::npos);
    CHECK(out.find("最大通道差 1") != std::string::npos);
}

XG_TEST(Golden, SizeMismatchFailsAndReportsSize) {
    CHECK(makeBase());
    CHECK(makeBig());
    std::string out;
    const int rc = runGolden(pairArgs("base.png", "big.png", "none"), &out);
    CHECK_EQ(rc, 1);
    CHECK(out.find("verdict=SIZE-MISMATCH") != std::string::npos);
    /* 尺寸不一致必须**报出两个尺寸**，否则无法定位 */
    CHECK(out.find("4x4") != std::string::npos);
    CHECK(out.find("8x8") != std::string::npos);
}

XG_TEST(Golden, ColorSwapFailsInGrayAaTier) {
    CHECK(makeBase());
    CHECK(makeSwapped());
    std::string out;
    /* 灰度档不认色序差异 ⇒ **必须判红**（档位是场景显式声明的，不可临时放宽） */
    const int rc = runGolden(pairArgs("base.png", "swapped.png", "gray-aa"), &out);
    CHECK_EQ(rc, 1);
    CHECK(out.find("verdict=FAIL") != std::string::npos);
}

/* ── 基线缺失：SKIPPED ≠ 通过 ────────────────────────────────────────────── */

XG_TEST(Golden, RecordCreatesMissingBaseline) {
    CHECK(makeBase());
    const std::string base = fixture("recorded.png");
    std::remove(base.c_str());
    std::string out;
    const int rc = runGolden("--record --baseline \"" + base + "\" --current \"" +
                                 fixture("base.png") + "\"",
                             &out);
    CHECK_EQ(rc, 0);
    CHECK(out.find("RECORDED") != std::string::npos);
    /* 基线必须真的落盘，且内容与当前渲染**逐字节相同**（--record 不重新编码） */
    CHECK(readAll(base) == readAll(fixture("base.png")));
    /* 记录完必须能比对通过 */
    const int rc2 = runGolden("--check --baseline \"" + base + "\" --current \"" +
                                  fixture("base.png") + "\" --tolerance none",
                              &out);
    CHECK_EQ(rc2, 0);
}

XG_TEST(Golden, MissingBaselineIsSkippedNotGreen) {
    CHECK(makeBase());
    std::remove(fixture("absent.png").c_str());
    std::string out;
    const int rc = runGolden(pairArgs("absent.png", "base.png", "none"), &out);
    /* 退出码是 0，但输出必须带 SKIPPED —— 门禁编排据此登记为"门禁空洞" */
    CHECK_EQ(rc, 0);
    CHECK(out.find("SKIPPED") != std::string::npos);
    CHECK(out.find("基线尚未生成") != std::string::npos);
    CHECK(out.find("verdict=PASS") == std::string::npos);
}

/* ── 读回与引擎写出的一致性（绝对值核对） ────────────────────────────────── */

XG_TEST(Golden, DumpPixelMatchesEngineEncodedValue) {
    CHECK(makeBase());
    std::string out;
    const int rc = runGolden("--dump-pixel 2,1 --current \"" + fixture("base.png") + "\"",
                             &out);
    CHECK_EQ(rc, 0);
    /* makeImage(2,1) = R(2*37)=74, G(1*53)=53, B(2*1)=2, A=255 */
    CHECK(out.find("74,53,2,255") != std::string::npos);
}

int main() {
    if (std::string(XGUI_GOLDEN_PYTHON).empty()) {
        std::printf("[golden] SKIPPED: 未找到 Python 解释器，无法驱动 "
                    "tools/golden.py（这不是通过）\n");
        return 77;
    }
    std::error_code ec;
    std::filesystem::create_directories(kTmpDir, ec);
    const int failed = xgtest::RunAll();
    if (failed == 0) {
        std::filesystem::remove_all(kTmpDir, ec);
    }
    return failed == 0 ? 0 : 1;
}
