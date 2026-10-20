/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Status.cpp
 *  模块:   core（L0 底座） / status（错误码）
 *  职责:   错误码分段解析、严重级判定与稳定文本
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **严重级按"调用方该做什么"分类，不按"错误长什么样"分类**：
 *        MILD    → 能力缺失，正确反应是跳过该路径（能力探测）；
 *        SERIOUS → 一次真实失败，正确反应是报错/回滚/重试；
 *        FATAL   → 内核状态不可信，必须回滚到最近事务边界。
 *      把"磁盘满""权限不足"这类真实失败归到 MILD 是 XK 的实战教训——MILD 的
 *      语义是"可忽略的降级"，用它来描述已丢数据的操作等于邀请调用方忽略故障。
 *
 *      **未登记码一律按 SERIOUS 处理**（而非 NONE 或 MILD）：这是"宁可吵，不可
 *      静默"的取舍——一个内核自己都没登记的错误码，说明有代码路径绕过了契约，
 *      此时把它判成温和等于替它开脱。
 *------------------------------------------------------------------------------
 *  依赖:   core/status
 *  导出:   XgStatus_Segment/Number/Severity/Text
 *  不变量: XgStatus_Severity(XG_OK) == XG_SEV_NONE
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#include "XGUI/Core/Status.h"

#include <string.h>

namespace {

/* ── 错误码登记表 ──────────────────────────────────────────────────────────
 * 结构：段号 + 段内序号 + 严重级 + 稳定文本。
 * 新增错误码**只能追加到所属段的末尾**（01 篇 §6）；本表是唯一事实源。
 * ---------------------------------------------------------------------- */
struct StatusEntry {
    int32_t     segment;
    int32_t     number;
    XgSeverity  severity;
    const char* text;
};

const StatusEntry kStatusTable[] = {
    /* ── Core 段 ── */
    { XG_SEG_CORE,  1, XG_SEV_SERIOUS, "BAD_PARAM" },
    { XG_SEG_CORE,  2, XG_SEV_FATAL,   "OOM" },
    { XG_SEG_CORE,  3, XG_SEV_SERIOUS, "STALE_HANDLE" },
    { XG_SEG_CORE,  4, XG_SEV_SERIOUS, "WRONG_PARTITION" },
    { XG_SEG_CORE,  5, XG_SEV_MILD,    "NOT_IMPLEMENTED" },
    { XG_SEG_CORE,  6, XG_SEV_SERIOUS, "OVERFLOW" },
    { XG_SEG_CORE,  7, XG_SEV_SERIOUS, "WRONG_THREAD" },
    { XG_SEG_CORE,  8, XG_SEV_SERIOUS, "IN_USE" },
    { XG_SEG_CORE,  9, XG_SEV_MILD,    "UNSUPPORTED" },
    { XG_SEG_CORE, 10, XG_SEV_SERIOUS, "TIMEOUT" },
    { XG_SEG_CORE, 11, XG_SEV_SERIOUS, "CANCELLED" },
    { XG_SEG_CORE, 12, XG_SEV_SERIOUS, "QUEUE_FULL" },
    { XG_SEG_CORE, 13, XG_SEV_SERIOUS, "NOT_FOUND" },
    { XG_SEG_CORE, 14, XG_SEV_SERIOUS, "ALREADY_EXISTS" },
    { XG_SEG_CORE, 15, XG_SEV_SERIOUS, "READONLY" },
    { XG_SEG_CORE, 16, XG_SEV_SERIOUS, "RANGE" },
    { XG_SEG_CORE, 17, XG_SEV_SERIOUS, "BUSY" },

    /* ── Platform 段 ── */
    { XG_SEG_PLATFORM,  1, XG_SEV_SERIOUS, "PLATFORM_NO_DISPLAY" },
    { XG_SEG_PLATFORM,  2, XG_SEV_SERIOUS, "PLATFORM_WINDOW_LOST" },
    { XG_SEG_PLATFORM,  3, XG_SEV_SERIOUS, "PLATFORM_BACKEND_FAIL" },
    { XG_SEG_PLATFORM,  4, XG_SEV_SERIOUS, "PLATFORM_NO_SURFACE" },
    { XG_SEG_PLATFORM,  5, XG_SEV_SERIOUS, "PLATFORM_WINDOW_CREATE_FAIL" },
    { XG_SEG_PLATFORM,  6, XG_SEV_SERIOUS, "PLATFORM_SURFACE_LOST" },
    { XG_SEG_PLATFORM,  7, XG_SEV_MILD,    "PLATFORM_SCALE_UNSUPPORTED" },
    { XG_SEG_PLATFORM,  8, XG_SEV_MILD,    "PLATFORM_THEME_UNAVAILABLE" },
    { XG_SEG_PLATFORM,  9, XG_SEV_MILD,    "PLATFORM_CURSOR_UNAVAILABLE" },
    { XG_SEG_PLATFORM, 10, XG_SEV_MILD,    "PLATFORM_CLIPBOARD_UNAVAILABLE" },
    { XG_SEG_PLATFORM, 11, XG_SEV_SERIOUS, "PLATFORM_BACKEND_MISMATCH" },
    { XG_SEG_PLATFORM, 12, XG_SEV_MILD,    "PLATFORM_DISPLAY_CHANGED" },
    { XG_SEG_PLATFORM, 13, XG_SEV_SERIOUS, "PLATFORM_NO_BACKEND" },
    { XG_SEG_PLATFORM, 14, XG_SEV_MILD,    "PLATFORM_VSYNC_UNAVAILABLE" },
    { XG_SEG_PLATFORM, 15, XG_SEV_SERIOUS, "PLATFORM_INPUT_CONTEXT_FAIL" },

    /* ── Draw 段 ── */
    { XG_SEG_DRAW, 1, XG_SEV_SERIOUS, "DRAW_EMPTY_PATH" },
    { XG_SEG_DRAW, 2, XG_SEV_MILD,    "DRAW_UNSUPPORTED_BLEND" },
    { XG_SEG_DRAW, 3, XG_SEV_SERIOUS, "DRAW_IMAGE_DECODE" },
    { XG_SEG_DRAW, 4, XG_SEV_SERIOUS, "DRAW_IMAGE_LIMIT" },
    { XG_SEG_DRAW, 5, XG_SEV_SERIOUS, "DRAW_DEGENERATE" },

    /* ── Text 段 ── */
    { XG_SEG_TEXT, 1, XG_SEV_SERIOUS, "TEXT_NO_FONT" },
    { XG_SEG_TEXT, 2, XG_SEV_SERIOUS, "TEXT_ENCODING" },
    { XG_SEG_TEXT, 3, XG_SEV_SERIOUS, "TEXT_TOO_LONG" },
    { XG_SEG_TEXT, 4, XG_SEV_SERIOUS, "TEXT_LAYOUT_LIMIT" },
    { XG_SEG_TEXT, 5, XG_SEV_SERIOUS, "TEXT_GLYPH_MISSING" },

    /* ── Render 段 ── */
    { XG_SEG_RENDER, 1, XG_SEV_FATAL,   "RENDER_BACKEND_LOST" },
    { XG_SEG_RENDER, 2, XG_SEV_SERIOUS, "RENDER_NO_TARGET" },
    { XG_SEG_RENDER, 3, XG_SEV_SERIOUS, "RENDER_COMMAND_LIMIT" },
    { XG_SEG_RENDER, 4, XG_SEV_SERIOUS, "RENDER_TEXTURE_LIMIT" },
    { XG_SEG_RENDER, 5, XG_SEV_SERIOUS, "RENDER_GRAPH_CYCLE" },
    { XG_SEG_RENDER, 6, XG_SEV_MILD,    "RENDER_NO_BATCH" },
    { XG_SEG_RENDER, 7, XG_SEV_MILD,    "RENDER_DEVICE_RESET" },
    { XG_SEG_RENDER, 8, XG_SEV_SERIOUS, "RENDER_PRESENT_FAIL" },

    /* ── Input 段 ── */
    { XG_SEG_INPUT,  1, XG_SEV_SERIOUS, "INPUT_NO_DEVICE" },
    { XG_SEG_INPUT,  2, XG_SEV_SERIOUS, "INPUT_NO_IME" },
    { XG_SEG_INPUT,  3, XG_SEV_SERIOUS, "INPUT_IME_REJECTED" },
    { XG_SEG_INPUT,  4, XG_SEV_SERIOUS, "INPUT_CLIPBOARD_BUSY" },
    { XG_SEG_INPUT,  5, XG_SEV_SERIOUS, "INPUT_QUEUE_OVERFLOW" },
    { XG_SEG_INPUT,  6, XG_SEV_SERIOUS, "INPUT_KEY_UNMAPPED" },
    { XG_SEG_INPUT,  7, XG_SEV_SERIOUS, "INPUT_PHASE_INVALID" },
    { XG_SEG_INPUT,  8, XG_SEV_MILD,    "INPUT_IME_UNSUPPORTED" },
    { XG_SEG_INPUT,  9, XG_SEV_SERIOUS, "INPUT_GESTURE_REJECTED" },
    { XG_SEG_INPUT, 10, XG_SEV_SERIOUS, "INPUT_EVENT_REJECTED" },
    { XG_SEG_INPUT, 11, XG_SEV_SERIOUS, "INPUT_TOUCH_LIMIT" },

    /* ── Layout 段 ── */
    { XG_SEG_LAYOUT, 1, XG_SEV_SERIOUS, "LAYOUT_CYCLE" },
    { XG_SEG_LAYOUT, 2, XG_SEV_SERIOUS, "LAYOUT_INFEASIBLE" },
    { XG_SEG_LAYOUT, 3, XG_SEV_SERIOUS, "LAYOUT_DEPTH_LIMIT" },

    /* ── Widget 段 ── */
    { XG_SEG_WIDGET, 1, XG_SEV_SERIOUS, "WIDGET_REPARENTED" },
    { XG_SEG_WIDGET, 2, XG_SEV_SERIOUS, "WIDGET_STYLE_INVALID" },
    { XG_SEG_WIDGET, 3, XG_SEV_SERIOUS, "WIDGET_LAYOUT_CONFLICT" },
    { XG_SEG_WIDGET, 4, XG_SEV_MILD,    "WIDGET_STATE_MUTATED" },
    { XG_SEG_WIDGET, 5, XG_SEV_SERIOUS, "WIDGET_DEPTH_EXCEEDED" },
    { XG_SEG_WIDGET, 6, XG_SEV_MILD,    "WIDGET_BUSY" },
    { XG_SEG_WIDGET, 7, XG_SEV_MILD,    "WIDGET_KIND_LOCKED" },
    { XG_SEG_WIDGET, 8, XG_SEV_MILD,    "WIDGET_HOOK_CONFLICT" },
    { XG_SEG_WIDGET, 9, XG_SEV_MILD,    "WIDGET_VIEW_RANGE_INVALID" },

    /* ── A11y 段 ── */
    { XG_SEG_A11Y, 1, XG_SEV_SERIOUS, "A11Y_NO_SEMANTIC" },
    { XG_SEG_A11Y, 2, XG_SEV_SERIOUS, "A11Y_TREE_BROKEN" },
    { XG_SEG_A11Y, 3, XG_SEV_MILD,    "A11Y_UNSUPPORTED" },
    { XG_SEG_A11Y, 4, XG_SEV_SERIOUS, "A11Y_MAPPING_MISSING" },
    { XG_SEG_A11Y, 5, XG_SEV_MILD,    "A11Y_NOT_REGISTERED" },
    { XG_SEG_A11Y, 6, XG_SEV_MILD,    "A11Y_ROLE_LOCKED" },
};

const int kStatusTableCount = static_cast<int>(sizeof(kStatusTable) / sizeof(kStatusTable[0]));

} // namespace

int32_t XgStatus_Segment(XgStatus st) {
    return static_cast<int32_t>(static_cast<uint32_t>(st) >> 16);
}

int32_t XgStatus_Number(XgStatus st) {
    return static_cast<int32_t>(static_cast<uint32_t>(st) & 0xFFFFu);
}

XgSeverity XgStatus_Severity(XgStatus st) {
    if (st == XG_OK) {
        return XG_SEV_NONE;
    }
    const int32_t seg = XgStatus_Segment(st);
    const int32_t num = XgStatus_Number(st);
    for (int i = 0; i < kStatusTableCount; ++i) {
        const StatusEntry& e = kStatusTable[i];
        if (e.segment == seg && e.number == num) {
            return e.severity;
        }
    }
    /* 未登记码：按 SERIOUS 处理（见文件头说明） */
    return XG_SEV_SERIOUS;
}

const char* XgStatus_Text(XgStatus st) {
    if (st == XG_OK) {
        return "OK";
    }
    const int32_t seg = XgStatus_Segment(st);
    const int32_t num = XgStatus_Number(st);
    for (int i = 0; i < kStatusTableCount; ++i) {
        const StatusEntry& e = kStatusTable[i];
        if (e.segment == seg && e.number == num) {
            return e.text;
        }
    }
    /* 哨兵文本：**字面量，不是符号**，恒非 NULL（诊断路径上不得再失败） */
    return "XG_UNKNOWN";
}
