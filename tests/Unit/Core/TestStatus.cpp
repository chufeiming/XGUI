/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestStatus.cpp
 *  模块:   tests（单元测试） / core（L0 底座） / status（错误码）
 *  职责:   错误码查表的**逐码语义不变**护栏（线性扫描 → O(1) 直查重构的回归网）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **查表提速最容易踩的坑是"顺手改了语义"**：错误码文本/严重级是对外可观测的
 *      行为（诊断日志、工具输出都依赖它），重构查表结构时**一个字都不能变**。
 *      ⇒ 本文件把**每个码**的期望文本与严重级**写成字面量**逐条比对，
 *        并对整个码空间做扫描式对账（实现见"参照实现"一节）。
 *
 *      **参照实现 = 重构前的线性扫描语义**：期望表本身就是参照实现的数据源，
 *      查表命中即返回登记值、未命中即返回哨兵（文本 "XG_UNKNOWN" / 严重级
 *      XG_SEV_SERIOUS）。⇒ 生产实现与参照实现在**全码空间**上逐码对账，
 *        任何一条文本/严重级的漂移都会立刻红。
 *
 *      **这张表同时是"公共头 ⇄ 实现侧登记表"的对账面**：公共头加了码而实现侧
 *      漏登记 ⇒ 该码**没有可读文本**（查表落哨兵）⇒ 宿主打印不出有意义信息。
 *      ⚠ 现有门禁全都看不见这一类偏差（sigcheck 只看函数签名、ghostapi 查符号
 *        在不在、exportcount 查公共头自身一致性）⇒ **只有逐码查表结果看得见**。
 *      本次补登记的 XG_DRAW_IMAGE_OFFSET / XG_APP_IO_OPEN_FAILED 正是这样暴露的
 *      ⇒ 本表就是那道网：**公共头新增错误码时必须同步增改本表**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）
 *  导出:   无（测试用例注册）
 *  不变量: 每个码的文本/严重级与期望表逐字一致
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（Status 查表 O(1) 化的语义护栏）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

#include <cstring>

namespace {

/// 单个码的期望行为（字面量 ⇒ 与实现无关）。
struct ExpectedRow {
    XgStatus    code;
    XgSeverity  severity;
    const char* text;
};

/* ── 期望表：**公共头的每一个错误码各一行**（84 条，按段序，与登记表同序） ──
 * ⚠ 这张表同时是"公共头 ⇄ 实现侧登记表"的对账面：公共头加码而实现侧漏登记，
 *   本表就与实现分叉（本次补登记的两条码正是这样暴露出来的）。
 *   ⇒ **公共头新增/改动错误码时，本表必须同步增改**（否则门禁全绿而行为已漂）。
 * ---------------------------------------------------------------------- */
const ExpectedRow kExpected[] = {
    { XG_BAD_PARAM,                    XG_SEV_SERIOUS, "BAD_PARAM" },
    { XG_OOM,                          XG_SEV_FATAL, "OOM" },
    { XG_STALE_HANDLE,                 XG_SEV_SERIOUS, "STALE_HANDLE" },
    { XG_WRONG_PARTITION,              XG_SEV_SERIOUS, "WRONG_PARTITION" },
    { XG_NOT_IMPLEMENTED,              XG_SEV_MILD, "NOT_IMPLEMENTED" },
    { XG_OVERFLOW,                     XG_SEV_SERIOUS, "OVERFLOW" },
    { XG_WRONG_THREAD,                 XG_SEV_SERIOUS, "WRONG_THREAD" },
    { XG_IN_USE,                       XG_SEV_SERIOUS, "IN_USE" },
    { XG_UNSUPPORTED,                  XG_SEV_MILD, "UNSUPPORTED" },
    { XG_TIMEOUT,                      XG_SEV_SERIOUS, "TIMEOUT" },
    { XG_CANCELLED,                    XG_SEV_SERIOUS, "CANCELLED" },
    { XG_QUEUE_FULL,                   XG_SEV_SERIOUS, "QUEUE_FULL" },
    { XG_NOT_FOUND,                    XG_SEV_SERIOUS, "NOT_FOUND" },
    { XG_ALREADY_EXISTS,               XG_SEV_SERIOUS, "ALREADY_EXISTS" },
    { XG_READONLY,                     XG_SEV_SERIOUS, "READONLY" },
    { XG_RANGE,                        XG_SEV_SERIOUS, "RANGE" },
    { XG_BUSY,                         XG_SEV_SERIOUS, "BUSY" },
    { XG_PLATFORM_NO_DISPLAY,          XG_SEV_SERIOUS, "PLATFORM_NO_DISPLAY" },
    { XG_PLATFORM_WINDOW_LOST,         XG_SEV_SERIOUS, "PLATFORM_WINDOW_LOST" },
    { XG_PLATFORM_BACKEND_FAIL,        XG_SEV_SERIOUS, "PLATFORM_BACKEND_FAIL" },
    { XG_PLATFORM_NO_SURFACE,          XG_SEV_SERIOUS, "PLATFORM_NO_SURFACE" },
    { XG_PLATFORM_WINDOW_CREATE_FAIL,  XG_SEV_SERIOUS, "PLATFORM_WINDOW_CREATE_FAIL" },
    { XG_PLATFORM_SURFACE_LOST,        XG_SEV_SERIOUS, "PLATFORM_SURFACE_LOST" },
    { XG_PLATFORM_SCALE_UNSUPPORTED,   XG_SEV_MILD, "PLATFORM_SCALE_UNSUPPORTED" },
    { XG_PLATFORM_THEME_UNAVAILABLE,   XG_SEV_MILD, "PLATFORM_THEME_UNAVAILABLE" },
    { XG_PLATFORM_CURSOR_UNAVAILABLE,  XG_SEV_MILD, "PLATFORM_CURSOR_UNAVAILABLE" },
    { XG_PLATFORM_CLIPBOARD_UNAVAILABLE, XG_SEV_MILD, "PLATFORM_CLIPBOARD_UNAVAILABLE" },
    { XG_PLATFORM_BACKEND_MISMATCH,    XG_SEV_SERIOUS, "PLATFORM_BACKEND_MISMATCH" },
    { XG_PLATFORM_DISPLAY_CHANGED,     XG_SEV_MILD, "PLATFORM_DISPLAY_CHANGED" },
    { XG_PLATFORM_NO_BACKEND,          XG_SEV_SERIOUS, "PLATFORM_NO_BACKEND" },
    { XG_PLATFORM_VSYNC_UNAVAILABLE,   XG_SEV_MILD, "PLATFORM_VSYNC_UNAVAILABLE" },
    { XG_PLATFORM_INPUT_CONTEXT_FAIL,  XG_SEV_SERIOUS, "PLATFORM_INPUT_CONTEXT_FAIL" },
    { XG_DRAW_EMPTY_PATH,              XG_SEV_SERIOUS, "DRAW_EMPTY_PATH" },
    { XG_DRAW_UNSUPPORTED_BLEND,       XG_SEV_MILD, "DRAW_UNSUPPORTED_BLEND" },
    { XG_DRAW_IMAGE_DECODE,            XG_SEV_SERIOUS, "DRAW_IMAGE_DECODE" },
    { XG_DRAW_IMAGE_LIMIT,             XG_SEV_SERIOUS, "DRAW_IMAGE_LIMIT" },
    { XG_DRAW_DEGENERATE,              XG_SEV_SERIOUS, "DRAW_DEGENERATE" },
    { XG_DRAW_IMAGE_OFFSET,            XG_SEV_SERIOUS, "DRAW_IMAGE_OFFSET" },
    { XG_TEXT_NO_FONT,                 XG_SEV_SERIOUS, "TEXT_NO_FONT" },
    { XG_TEXT_ENCODING,                XG_SEV_SERIOUS, "TEXT_ENCODING" },
    { XG_TEXT_TOO_LONG,                XG_SEV_SERIOUS, "TEXT_TOO_LONG" },
    { XG_TEXT_LAYOUT_LIMIT,            XG_SEV_SERIOUS, "TEXT_LAYOUT_LIMIT" },
    { XG_TEXT_GLYPH_MISSING,           XG_SEV_SERIOUS, "TEXT_GLYPH_MISSING" },
    { XG_TEXT_FONT_PARSE,               XG_SEV_SERIOUS, "TEXT_FONT_PARSE" },
    { XG_TEXT_FONT_LIMIT,               XG_SEV_SERIOUS, "TEXT_FONT_LIMIT" },
    { XG_TEXT_FONT_UNSUPPORTED,         XG_SEV_MILD,    "TEXT_FONT_UNSUPPORTED" },
    { XG_RENDER_BACKEND_LOST,          XG_SEV_FATAL, "RENDER_BACKEND_LOST" },
    { XG_RENDER_NO_TARGET,             XG_SEV_SERIOUS, "RENDER_NO_TARGET" },
    { XG_RENDER_COMMAND_LIMIT,         XG_SEV_SERIOUS, "RENDER_COMMAND_LIMIT" },
    { XG_RENDER_TEXTURE_LIMIT,         XG_SEV_SERIOUS, "RENDER_TEXTURE_LIMIT" },
    { XG_RENDER_GRAPH_CYCLE,           XG_SEV_SERIOUS, "RENDER_GRAPH_CYCLE" },
    { XG_RENDER_NO_BATCH,              XG_SEV_MILD, "RENDER_NO_BATCH" },
    { XG_RENDER_DEVICE_RESET,          XG_SEV_MILD, "RENDER_DEVICE_RESET" },
    { XG_RENDER_PRESENT_FAIL,          XG_SEV_SERIOUS, "RENDER_PRESENT_FAIL" },
    { XG_INPUT_NO_DEVICE,              XG_SEV_SERIOUS, "INPUT_NO_DEVICE" },
    { XG_INPUT_NO_IME,                 XG_SEV_SERIOUS, "INPUT_NO_IME" },
    { XG_INPUT_IME_REJECTED,           XG_SEV_SERIOUS, "INPUT_IME_REJECTED" },
    { XG_INPUT_CLIPBOARD_BUSY,         XG_SEV_SERIOUS, "INPUT_CLIPBOARD_BUSY" },
    { XG_INPUT_QUEUE_OVERFLOW,         XG_SEV_SERIOUS, "INPUT_QUEUE_OVERFLOW" },
    { XG_INPUT_KEY_UNMAPPED,           XG_SEV_SERIOUS, "INPUT_KEY_UNMAPPED" },
    { XG_INPUT_PHASE_INVALID,          XG_SEV_SERIOUS, "INPUT_PHASE_INVALID" },
    { XG_INPUT_IME_UNSUPPORTED,        XG_SEV_MILD, "INPUT_IME_UNSUPPORTED" },
    { XG_INPUT_GESTURE_REJECTED,       XG_SEV_SERIOUS, "INPUT_GESTURE_REJECTED" },
    { XG_INPUT_EVENT_REJECTED,         XG_SEV_SERIOUS, "INPUT_EVENT_REJECTED" },
    { XG_INPUT_TOUCH_LIMIT,            XG_SEV_SERIOUS, "INPUT_TOUCH_LIMIT" },
    { XG_LAYOUT_CYCLE,                 XG_SEV_SERIOUS, "LAYOUT_CYCLE" },
    { XG_LAYOUT_INFEASIBLE,            XG_SEV_SERIOUS, "LAYOUT_INFEASIBLE" },
    { XG_LAYOUT_DEPTH_LIMIT,           XG_SEV_SERIOUS, "LAYOUT_DEPTH_LIMIT" },
    { XG_WIDGET_REPARENTED,            XG_SEV_SERIOUS, "WIDGET_REPARENTED" },
    { XG_WIDGET_STYLE_INVALID,         XG_SEV_SERIOUS, "WIDGET_STYLE_INVALID" },
    { XG_WIDGET_LAYOUT_CONFLICT,       XG_SEV_SERIOUS, "WIDGET_LAYOUT_CONFLICT" },
    { XG_WIDGET_STATE_MUTATED,         XG_SEV_MILD, "WIDGET_STATE_MUTATED" },
    { XG_WIDGET_DEPTH_EXCEEDED,        XG_SEV_SERIOUS, "WIDGET_DEPTH_EXCEEDED" },
    { XG_WIDGET_BUSY,                  XG_SEV_MILD, "WIDGET_BUSY" },
    { XG_WIDGET_KIND_LOCKED,           XG_SEV_MILD, "WIDGET_KIND_LOCKED" },
    { XG_WIDGET_HOOK_CONFLICT,         XG_SEV_MILD, "WIDGET_HOOK_CONFLICT" },
    { XG_WIDGET_VIEW_RANGE_INVALID,    XG_SEV_MILD, "WIDGET_VIEW_RANGE_INVALID" },
    { XG_APP_IO_OPEN_FAILED,           XG_SEV_SERIOUS, "APP_IO_OPEN_FAILED" },
    { XG_A11Y_NO_SEMANTIC,             XG_SEV_SERIOUS, "A11Y_NO_SEMANTIC" },
    { XG_A11Y_TREE_BROKEN,             XG_SEV_SERIOUS, "A11Y_TREE_BROKEN" },
    { XG_A11Y_UNSUPPORTED,             XG_SEV_MILD, "A11Y_UNSUPPORTED" },
    { XG_A11Y_MAPPING_MISSING,         XG_SEV_SERIOUS, "A11Y_MAPPING_MISSING" },
    { XG_A11Y_NOT_REGISTERED,          XG_SEV_MILD, "A11Y_NOT_REGISTERED" },
    { XG_A11Y_ROLE_LOCKED,             XG_SEV_MILD, "A11Y_ROLE_LOCKED" },
};

constexpr int kExpectedCount = static_cast<int>(sizeof(kExpected) / sizeof(kExpected[0]));

/* ── 参照实现：重构前的"线性扫描 + 首个命中"语义 ───────────────────────────
 * 数据源就是上面的期望表（字面量）⇒ 参照实现与生产实现**互不依赖**。
 * ---------------------------------------------------------------------- */
const ExpectedRow* refFind(XgStatus st) {
    if (st == XG_OK) {
        return nullptr;
    }
    for (int i = 0; i < kExpectedCount; ++i) {
        if (kExpected[i].code == st) {
            return &kExpected[i];
        }
    }
    return nullptr;
}

const char* refText(XgStatus st) {
    if (st == XG_OK) {
        return "OK";
    }
    const ExpectedRow* row = refFind(st);
    return row != nullptr ? row->text : "XG_UNKNOWN";
}

XgSeverity refSeverity(XgStatus st) {
    if (st == XG_OK) {
        return XG_SEV_NONE;
    }
    const ExpectedRow* row = refFind(st);
    return row != nullptr ? row->severity : XG_SEV_SERIOUS;
}

/// 逐码比对生产实现与参照实现（文本 + 严重级）。
void checkOne(XgStatus st) {
    const char* got = XgStatus_Text(st);
    const char* want = refText(st);
    if (std::strcmp(got, want) != 0) {
        CHECK(std::strcmp(got, want) == 0);
        return;
    }
    CHECK_EQ(XgStatus_Severity(st), static_cast<long long>(refSeverity(st)));
}

} // namespace

/* ── 逐码：文本与严重级逐条比对期望值 ──────────────────────────────────────── */

XG_TEST(Core, StatusTextPerCodeUnchanged) {
    /* 期望表条数 == **公共头错误码总数**（84）：少一条 ⇒ 公共头加了码而本表没同步
     * （那正是本次补登记暴露的那类偏差）；多一条 ⇒ 本表有公共头不存在的码。 */
    CHECK_EQ(kExpectedCount, 84);
    for (int i = 0; i < kExpectedCount; ++i) {
        const char* got = XgStatus_Text(kExpected[i].code);
        CHECK(got != nullptr);
        if (got != nullptr) {
            CHECK(std::strcmp(got, kExpected[i].text) == 0);
        }
    }
}

XG_TEST(Core, StatusSeverityPerCodeUnchanged) {
    for (int i = 0; i < kExpectedCount; ++i) {
        CHECK_EQ(XgStatus_Severity(kExpected[i].code),
                 static_cast<long long>(kExpected[i].severity));
    }
}

/* ── 全码空间扫描：生产实现 ≡ 参照实现 ────────────────────────────────────── */

XG_TEST(Core, StatusLookupMatchesLinearScanReference) {
    /* (1) 已登记段 × 段内序号全覆盖（含未登记的段与越界序号） */
    for (int32_t seg = 0; seg <= 0x10; ++seg) {
        for (int32_t num = 0; num <= 64; ++num) {
            checkOne(XG_MAKE_STATUS(seg, num));
        }
    }
    /* (2) 边界码：0 / 全 1 / 符号位 / 段内序号全 1 */
    const XgStatus edges[] = {
        XG_OK,
        static_cast<XgStatus>(0xFFFFFFFF),
        static_cast<XgStatus>(0x80000000),
        static_cast<XgStatus>(0x7FFFFFFF),
        XG_MAKE_STATUS(0x0000, 0xFFFF),
        XG_MAKE_STATUS(0xFFFF, 0x0001),
        XG_MAKE_STATUS(XG_SEG_EXT, 1),
        XG_MAKE_STATUS(XG_SEG_EXT, 0xFFFF),
        XG_MAKE_STATUS(XG_SEG_A11Y, 0xFFFF),
    };
    for (const XgStatus st : edges) {
        checkOne(st);
    }
    /* (3) 伪随机码（确定性 LCG，覆盖高位段号的组合） */
    uint32_t seed = 0x13579BDFu;
    for (int i = 0; i < 4096; ++i) {
        seed = seed * 1664525u + 1013904223u;
        checkOne(static_cast<XgStatus>(seed));
    }
}

/* ── 未知码：哨兵文本与默认严重级不得变 ────────────────────────────────────── */

XG_TEST(Core, StatusUnknownCodeSentinelUnchanged) {
    const XgStatus unknowns[] = {
        XG_MAKE_STATUS(XG_SEG_CORE, 18),        /* Core 段下一号（尚未登记） */
        XG_MAKE_STATUS(XG_SEG_PLATFORM, 16),    /* Platform 段下一号 */
        XG_MAKE_STATUS(XG_SEG_DRAW, 7),         /* Draw 段下一号（6 号已登记） */
        XG_MAKE_STATUS(XG_SEG_SHELL, 1),        /* Shell 段无登记码 */
        XG_MAKE_STATUS(XG_SEG_APP, 2),          /* App 段下一号（1 号已登记） */
        XG_MAKE_STATUS(XG_SEG_EXT, 1),          /* 扩展段无登记码 */
        XG_MAKE_STATUS(0x0FFE, 0x7FFF),         /* 未定义段 */
        XG_MAKE_STATUS(XG_SEG_CORE, 0xFFFF),    /* 段内序号越界（注意：序号 0 是 XG_OK） */
    };
    for (const XgStatus st : unknowns) {
        const char* got = XgStatus_Text(st);
        CHECK(got != nullptr);
        if (got != nullptr) {
            CHECK(std::strcmp(got, "XG_UNKNOWN") == 0);
        }
        CHECK_EQ(XgStatus_Severity(st), static_cast<long long>(XG_SEV_SERIOUS));
    }
    /* XG_OK 是唯一的特例：文本 "OK"、严重级 NONE */
    CHECK(std::strcmp(XgStatus_Text(XG_OK), "OK") == 0);
    CHECK_EQ(XgStatus_Severity(XG_OK), static_cast<long long>(XG_SEV_NONE));
}
