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
 *      公共头新增的码，必须同步登记到这里（rev3 补登记）：
 *        公共头加了码而本表没登记 ⇒ 该码没有可读文本（查表落哨兵
 *        "XG_UNKNOWN" + 默认 SERIOUS）⇒ 宿主拿到它打印不出任何有意义的信息。
 *        ⚠ 这一类偏差现有门禁全都看不见：sigcheck 只看函数签名、ghostapi
 *          查的是符号在不在、exportcount 查的是公共头自身的导出一致性 ⇒
 *          只有"逐码查表结果"才看得见（tests/Unit/Core/TestStatus.cpp 的
 *          期望表就是这道网）。补登记的纪律：公共面加了东西，实现侧必须跟上。
 *
 *      **查表是 O(1) 直查，不是线性扫描（rev2 性能修复）**：
 *        原实现逐条比较登记项的 (段号, 段内序号) ⇒ 查一个码的代价随登记表
 *        长度线性增长。实测：Platform 段从 4 条扩到 15 条后，查一个 Draw 段
 *        码要扫过 35 项而不是 24 项（+46%）⇒ `XgStatus_Text` 吞吐回退
 *        15%~19%，G6 性能门禁判红。根因不是某条码慢，是"表长参与查表代价"。
 *        ⇒ 现改为编译期构建的稠密直查索引：槽位下标 = 段号 × 每段槽位数
 *          + (段内序号 - 1)，一次定址即命中 ⇒ 表再长也不影响查表代价。
 *        登记表（唯一事实源）仍是按段可读列表，索引由它在编译期生成 ⇒
 *        "新增错误码只能追加到所属段末尾"的纪律与可读性都不受影响。
 *        语义（每个码的文本/严重级、未登记码的哨兵）逐码不变，由
 *        tests/Unit/Core/TestStatus.cpp 的期望表逐条锁定。
 *------------------------------------------------------------------------------
 *  依赖:   core/status
 *  导出:   XgStatus_Segment/Number/Severity/Text
 *  不变量: XgStatus_Severity(XG_OK) == XG_SEV_NONE
 *  线程:   immutable（只读表，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *      2026-10-21  rev2  查表由线性扫描改为 O(1) 直查（性能回退修复，语义不变）
 *      2026-10-21  rev3  补登记 XG_DRAW_IMAGE_OFFSET / XG_APP_IO_OPEN_FAILED
 *      2026-10-23  rev4  「说明」段数收敛：4→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *      2026-10-23  rev5  补登记三个文本段错误码（批次 6 议题一）：XG_TEXT_FONT_PARSE(6) /
 *                      XG_TEXT_FONT_LIMIT(7) / XG_TEXT_FONT_UNSUPPORTED(8)——
 *                      **公共头加了码而本表没登记 ⇒ 该码查表落哨兵 "XG_UNKNOWN"**
 *                      （见本文件「未登记码一律按 SERIOUS 处理」段的纪律）
 *============================================================================*/
#include "XGUI/Core/Status.h"

namespace {

/* ── 错误码登记表（唯一事实源） ─────────────────────────────────────────────
 * 结构：段号 + 段内序号 + 严重级 + 稳定文本。
 * 新增错误码**只能追加到所属段的末尾**（01 篇 §6）；本表是唯一事实源。
 * ⚠ 本表是**编译期数据**（constexpr）：查表用的稠密索引由它在编译期生成，
 *   运行期不再逐条扫描 ⇒ 表长不再参与查表代价。
 * ---------------------------------------------------------------------- */
struct StatusEntry {
    int32_t     segment;
    int32_t     number;
    XgSeverity  severity;
    const char* text;
};

constexpr StatusEntry kStatusTable[] = {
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
    { XG_SEG_DRAW, 6, XG_SEV_SERIOUS, "DRAW_IMAGE_OFFSET" },

    /* ── Text 段 ── */
    { XG_SEG_TEXT, 1, XG_SEV_SERIOUS, "TEXT_NO_FONT" },
    { XG_SEG_TEXT, 2, XG_SEV_SERIOUS, "TEXT_ENCODING" },
    { XG_SEG_TEXT, 3, XG_SEV_SERIOUS, "TEXT_TOO_LONG" },
    { XG_SEG_TEXT, 4, XG_SEV_SERIOUS, "TEXT_LAYOUT_LIMIT" },
    { XG_SEG_TEXT, 5, XG_SEV_SERIOUS, "TEXT_GLYPH_MISSING" },
    { XG_SEG_TEXT, 6, XG_SEV_SERIOUS, "TEXT_FONT_PARSE" },
    { XG_SEG_TEXT, 7, XG_SEV_SERIOUS, "TEXT_FONT_LIMIT" },
    { XG_SEG_TEXT, 8, XG_SEV_MILD,    "TEXT_FONT_UNSUPPORTED" },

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

    /* ── App 段 ── */
    { XG_SEG_APP, 1, XG_SEV_SERIOUS, "APP_IO_OPEN_FAILED" },

    /* ── A11y 段 ── */
    { XG_SEG_A11Y, 1, XG_SEV_SERIOUS, "A11Y_NO_SEMANTIC" },
    { XG_SEG_A11Y, 2, XG_SEV_SERIOUS, "A11Y_TREE_BROKEN" },
    { XG_SEG_A11Y, 3, XG_SEV_MILD,    "A11Y_UNSUPPORTED" },
    { XG_SEG_A11Y, 4, XG_SEV_SERIOUS, "A11Y_MAPPING_MISSING" },
    { XG_SEG_A11Y, 5, XG_SEV_MILD,    "A11Y_NOT_REGISTERED" },
    { XG_SEG_A11Y, 6, XG_SEV_MILD,    "A11Y_ROLE_LOCKED" },
};

constexpr int kTableCount = static_cast<int>(sizeof(kStatusTable) / sizeof(kStatusTable[0]));

/* ── 直查索引（编译期由登记表生成） ─────────────────────────────────────────
 *
 * 槽位布局：下标 = 段号 × kNumSlots + (段内序号 - 1)
 *   · kSegSlots = 最大段号 + 1（段号是稠密的 0..N ⇒ 下标无需再查）
 *   · kNumSlots = 最大段内序号（段内序号自 1 起 ⇒ 偏移 -1）
 *   · 未登记的槽位 text == nullptr ⇒ 命中即"未登记"，走哨兵分支
 * 规模：11 段 × 17 槽 = 187 槽 × 16 B = 2.9 KB（常量初始化 ⇒ 运行期只读；
 *   因槽内是指针，落 .data.rel.ro —— 重定位完成后即为只读段）
 *
 * ⚠ **登记表的自洽性由 static_assert 把关**：稠密索引要求 (段号, 段内序号)
 *   唯一，否则"先登记者为准"会与线性扫描的"首个命中"产生分歧；而段内序号 0
 *   在布局里没有位置（会被当成未登记静默丢掉）⇒ 两者都在编译期挡住。
 * ---------------------------------------------------------------------- */
constexpr int MaxSegment() {
    int seg = 0;
    for (int i = 0; i < kTableCount; ++i) {
        if (kStatusTable[i].segment > seg) {
            seg = kStatusTable[i].segment;
        }
    }
    return seg;
}

constexpr int MaxNumber() {
    int num = 0;
    for (int i = 0; i < kTableCount; ++i) {
        if (kStatusTable[i].number > num) {
            num = kStatusTable[i].number;
        }
    }
    return num;
}

constexpr int kSegSlots = MaxSegment() + 1;
constexpr int kNumSlots = MaxNumber();

/// 索引槽位：文本 + 严重级（text == nullptr ⇒ 该码未登记）。
struct StatusSlot {
    const char* text;
    XgSeverity  severity;
};

/// 直查索引容器（编译期生成 ⇒ 运行期只读）。
struct StatusIndex {
    StatusSlot slots[kSegSlots * kNumSlots];
};

/// 登记表自洽性：(段号, 段内序号) 唯一，且段内序号 ≥ 1。
constexpr bool TableIsSelfConsistent() {
    for (int i = 0; i < kTableCount; ++i) {
        if (kStatusTable[i].number < 1) {
            return false;
        }
        for (int j = i + 1; j < kTableCount; ++j) {
            if (kStatusTable[i].segment == kStatusTable[j].segment &&
                kStatusTable[i].number == kStatusTable[j].number) {
                return false;
            }
        }
    }
    return true;
}

static_assert(TableIsSelfConsistent(),
              "错误码登记表不自洽：(段号, 段内序号) 重复，或段内序号为 0");

/// 由登记表生成稠密索引（**先登记者为准** ⇒ 与线性扫描的"首个命中"一致）。
constexpr StatusIndex BuildIndex() {
    StatusIndex index{};
    for (int i = 0; i < kSegSlots * kNumSlots; ++i) {
        index.slots[i] = StatusSlot{nullptr, XG_SEV_SERIOUS};
    }
    for (int i = 0; i < kTableCount; ++i) {
        const StatusEntry& e = kStatusTable[i];
        if (e.segment < 0 || e.segment >= kSegSlots) {
            continue;  /* 不可能：kSegSlots 由表推导；此处只为免 UB */
        }
        if (e.number < 1 || e.number > kNumSlots) {
            continue;  /* 不可能：kNumSlots 由表推导；此处只为免 UB */
        }
        StatusSlot& slot = index.slots[e.segment * kNumSlots + (e.number - 1)];
        if (slot.text == nullptr) {
            slot.text = e.text;
            slot.severity = e.severity;
        }
    }
    return index;
}

constexpr StatusIndex kStatusIndex = BuildIndex();

/// 定位码对应的登记槽位；未登记（含越界段/越界序号）返回 nullptr。
const StatusSlot* FindSlot(XgStatus st) {
    const uint32_t seg = static_cast<uint32_t>(XgStatus_Segment(st));
    const uint32_t num = static_cast<uint32_t>(XgStatus_Number(st));
    if (seg >= static_cast<uint32_t>(kSegSlots) || num == 0u ||
        num > static_cast<uint32_t>(kNumSlots)) {
        return nullptr;
    }
    const StatusSlot& slot =
        kStatusIndex.slots[seg * static_cast<uint32_t>(kNumSlots) + (num - 1u)];
    return slot.text != nullptr ? &slot : nullptr;
}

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
    const StatusSlot* slot = FindSlot(st);
    if (slot == nullptr) {
        /* 未登记码：按 SERIOUS 处理（见文件头说明） */
        return XG_SEV_SERIOUS;
    }
    return slot->severity;
}

const char* XgStatus_Text(XgStatus st) {
    if (st == XG_OK) {
        return "OK";
    }
    const StatusSlot* slot = FindSlot(st);
    if (slot == nullptr) {
        /* 哨兵文本：**字面量，不是符号**，恒非 NULL（诊断路径上不得再失败） */
        return "XG_UNKNOWN";
    }
    return slot->text;
}
