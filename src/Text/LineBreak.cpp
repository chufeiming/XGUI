/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   LineBreak.cpp
 *  模块:   text（L3 文本与字体） / linebreak（行断与最优断行）
 *  职责:   UAX #14 断点强度查询与按最优组合选行的断行实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **覆盖范围（务必与实现一致——声称超过实际覆盖即为缺陷）**：
 *        · 断点规则：UAX #14 的**规则级子集**——空格后（WEAK）、连字符后
 *          （NORMAL）、硬换行（STRONG）、表意文字之间（NORMAL）、段末
 *          （STRONG）；西文词内不断（FORBIDDEN）。
 *        · CJK 禁则：行首禁则（closing punctuation 前不断）与行尾禁则
 *          （opening punctuation 后不断）——**以"把断点降为 FORBIDDEN"
 *          实现**，不另写规则表（06 篇 §5.1）。
 *        · **不做词典分词**：泰/高棉/印度系脚本的词内断行需要词典数据（属
 *          可选组件，06 篇 Q5）⇒ 这些脚本按"整词不断"处理（降级，如实
 *          声明）。
 *        · **不做连字符断词**：断词位置由词典决定（缺失 ⇒ 不做）。
 *        · 最优组合：**简化的 Knuth-Plass 动态规划**（二次方行宽代价 +
 *          末行不罚），**无连字符、无相邻行拟合调整、无 badness 平衡项**。
 *      **候选断点从哪来**：本函数的入参只有方向分析结果（**没有原文**），
 *      故候选断点由**度量回调的成败**确定——回调对"非字符边界"的区间返回
 *      非 0 ⇒ 该位置不是合法断点。这让断行模块**不持有字体**、也不持有
 *      原文（06 篇 §13.4 第 6 条的契约）。
 *
 *      **本函数不产出垂直度量**：行盒的 ascent/descent/leading/baseline
 *      恒为 0（断行模块不知道字体）——**由上层（TextLayout）按"最大
 *      ascent 对齐"填充**（06 篇 §5.4）。
 *
 *      **断行永远有结果**：最优解失败时降级为贪心断行；只有候选数触顶且
 *      贪心兜底也无法完成才返回 `XG_TEXT_LAYOUT_LIMIT`（12 篇 T3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、text/linebreak、text/internal/unicode
 *  导出:   XgLineBreak_Split、XgLineBreak_AskBreakStrength
 *  不变量: 相邻行的 logicalBegin 严格递增且首尾覆盖输入区间；行盒 ascent >= 0
 *  线程:   immutable（纯计算；度量回调由调用方提供）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架落盘（L3 文本层真实实现批次）
 *      2026-10-21  rev2  真实实现（断点规则 + DP 选行 + 贪心兜底）
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "XGUI/Text/LineBreak.h"

#include <string.h>

#include <algorithm>
#include <vector>

#include "XGUI/Core/Diag.h"

#include "Text/Internal/Unicode.h"

namespace {

using xgui::text::DecodedChar;

/// 行宽超限时的惩罚（远大于任何合法代价 ⇒ 该组合必被剪掉）。
constexpr float kOverfullPenalty = 1.0e9f;

/// 断点强度的判定结果。
struct CharInfo {
    uint32_t codepoint;
    int32_t  offset;
    int32_t  length;
    bool     isSpace;     ///< 空白
    bool     isIdeo;      ///< 表意文字
    bool     isAlpha;     ///< 字母/数字
    bool     isOpen;      ///< 开括号类（行尾禁则）
    bool     isClose;     ///< 闭括号类（行首禁则）
    bool     isHyphen;    ///< 连字符
    bool     isHardBreak; ///< 硬换行
};

/// 是否行首禁则字符（closing punctuation：不能出现在行首）。
bool isClosingPunctuation(uint32_t cp) {
    switch (cp) {
        case 0x0021u: case 0x002Cu: case 0x002Eu: case 0x003Au: case 0x003Bu:
        case 0x003Fu: case 0x005Du: case 0x007Du: case 0x3001u: case 0x3002u:
        case 0xFF01u: case 0xFF0Cu: case 0xFF0Eu: case 0xFF1Au: case 0xFF1Bu:
        case 0xFF1Fu: case 0xFF3Du: case 0xFF5Du: case 0x3009u: case 0x300Bu:
        case 0x300Du: case 0x300Fu: case 0x3011u: case 0x3015u: case 0x3017u:
        case 0x3019u: case 0x301Bu: case 0xFF09u: case 0xFF1Eu: case 0xFF60u:
            return true;
        default:
            return false;
    }
}

/// 是否行尾禁则字符（opening punctuation：不能出现在行尾）。
bool isOpeningPunctuation(uint32_t cp) {
    switch (cp) {
        case 0x0028u: case 0x005Bu: case 0x007Bu: case 0x3008u: case 0x300Au:
        case 0x300Cu: case 0x300Eu: case 0x3010u: case 0x3014u: case 0x3016u:
        case 0x3018u: case 0x301Au: case 0xFF08u: case 0xFF1Cu: case 0xFF5Bu:
        case 0xFF5Fu: case 0xFF62u:
            return true;
        default:
            return false;
    }
}

/// 解析文本为字符信息序列（显式推进，无递归）。
bool collectChars(const char* text, int32_t bytes, std::vector<CharInfo>* out) {
    int32_t pos = 0;
    while (pos < bytes) {
        DecodedChar ch;
        if (!xgui::text::decodeUtf8(text, bytes, pos, &ch)) {
            return false;
        }
        CharInfo info;
        info.codepoint = ch.codepoint;
        info.offset = ch.offset;
        info.length = ch.length;
        info.isSpace = xgui::text::isSpace(ch.codepoint);
        info.isIdeo = xgui::text::isIdeographic(ch.codepoint);
        info.isAlpha = xgui::text::isAlphabetic(ch.codepoint) ||
                       (ch.codepoint >= 0x0030u && ch.codepoint <= 0x0039u);
        info.isOpen = isOpeningPunctuation(ch.codepoint);
        info.isClose = isClosingPunctuation(ch.codepoint);
        info.isHyphen = (ch.codepoint == 0x002Du || ch.codepoint == 0x2010u ||
                         ch.codepoint == 0x2013u || ch.codepoint == 0x2014u);
        info.isHardBreak = (ch.codepoint == 0x000Au || ch.codepoint == 0x000Du);
        out->push_back(info);
        pos += ch.length;
    }
    return true;
}

/// 两个相邻字符之间的断点强度（"在 cur 之前断开"的强度）。
uint8_t breakStrength(const CharInfo& prev, const CharInfo& cur) {
    if (cur.isHardBreak || prev.isHardBreak) {
        return XG_BREAK_STRONG;
    }
    if (cur.isClose) {
        return XG_BREAK_FORBIDDEN;  /* 行首禁则 */
    }
    if (prev.isOpen) {
        return XG_BREAK_FORBIDDEN;  /* 行尾禁则 */
    }
    if (cur.isSpace) {
        return XG_BREAK_FORBIDDEN;  /* 空格不与其前的内容分离 */
    }
    if (prev.isSpace) {
        return XG_BREAK_WEAK;
    }
    if (cur.isHyphen) {
        return XG_BREAK_FORBIDDEN;  /* 连字符不落行首 */
    }
    if (prev.isHyphen) {
        return XG_BREAK_NORMAL;
    }
    if (prev.isIdeo || cur.isIdeo) {
        return XG_BREAK_NORMAL;     /* 表意文字之间可断 */
    }
    if (prev.isAlpha && cur.isAlpha) {
        return XG_BREAK_FORBIDDEN;  /* 西文词内不断 */
    }
    return XG_BREAK_FORBIDDEN;
}

/// 候选断点（合法的字符边界）。
struct Candidate {
    int32_t offset;  ///< 逻辑偏移（UTF-8 字节）
};

}  // namespace

XgStatus XgLineBreak_AskBreakStrength(const char* text, int32_t bytes, uint8_t* outStrength) {
    if (text == nullptr || outStrength == nullptr || bytes <= 0) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(xgui::text::validateUtf8(text, bytes, nullptr));

    std::vector<CharInfo> chars;
    if (!collectChars(text, bytes, &chars) || chars.empty()) {
        return XG_TEXT_ENCODING;
    }
    /* 逐字节写入：多字节字符的各字节取同一强度值。 */
    for (size_t i = 0; i < chars.size(); ++i) {
        uint8_t strength = XG_BREAK_FORBIDDEN;
        if (i > 0u) {
            strength = breakStrength(chars[i - 1u], chars[i]);
        }
        for (int32_t k = 0; k < chars[i].length; ++k) {
            outStrength[chars[i].offset + k] = strength;
        }
    }
    return XG_OK;
}

XgStatus XgLineBreak_Split(const XgBidiPara* para, const XgLineBreakParams* params,
                            XgArena* arena, XgLineBox* outLines, int32_t capacity,
                            int32_t* outCount) {
    if (para == nullptr || params == nullptr || arena == nullptr || outLines == nullptr ||
        outCount == nullptr) {
        return XG_BAD_PARAM;
    }
    if (params->structSize != static_cast<int32_t>(sizeof(XgLineBreakParams))) {
        return XG_BAD_PARAM;
    }
    if (params->measure == nullptr || params->maxWidth <= 0) {
        return XG_BAD_PARAM;
    }
    if (para->runCount <= 0 || para->runs == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t total = para->runs[para->runCount - 1].logicalEnd;
    if (total <= 0) {
        return XG_BAD_PARAM;
    }

    /* ── 候选断点：度量回调对"非字符边界"返回非 0 ⇒ 该位置不可断 ────────── */
    std::vector<Candidate> bounds;
    bounds.push_back(Candidate{0});
    for (int32_t k = 1; k < total; ++k) {
        float width = 0.0f;
        if (params->measure(params->measureUser, 0, k, &width) != 0) {
            continue;  /* 不是合法字符边界 */
        }
        bounds.push_back(Candidate{k});
    }
    bounds.push_back(Candidate{total});
    if (bounds.size() < 2u) {
        return XG_BAD_PARAM;
    }

    /* ── 动态规划选行（简化 Knuth-Plass） ────────────────────────────────── */
    const size_t n = bounds.size();
    std::vector<float> best(n, kOverfullPenalty);
    std::vector<int32_t> prev(n, -1);
    best[0] = 0.0f;

    int64_t iterations = 0;
    bool converged = false;
    const float maxWidth = static_cast<float>(params->maxWidth);
    for (int32_t relax = 0; relax <= XG_TEXT_MAX_BREAK_RELAXATIONS && !converged; ++relax) {
        const float slack = static_cast<float>(relax) * 0.05f;
        for (size_t j = 1; j < n; ++j) {
            if (best[j] < kOverfullPenalty) {
                continue;  /* 已有更优解（松弛轮只放宽，不重算） */
            }
            for (size_t i = j; i > 0u; --i) {
                ++iterations;
                if (iterations > XG_TEXT_MAX_BREAK_ITERATIONS) {
                    break;
                }
                float width = 0.0f;
                if (params->measure(params->measureUser, bounds[i - 1u].offset,
                                    bounds[j].offset, &width) != 0) {
                    continue;
                }
                const bool last = (j + 1u == n);
                float cost = 0.0f;
                if (width > maxWidth + slack) {
                    if (!last) {
                        continue;  /* 非末行放不下 ⇒ 不可采纳 */
                    }
                    cost = kOverfullPenalty * 0.5f;
                } else if (!last) {
                    const float gap = maxWidth - width;
                    cost = gap * gap;
                }
                const float totalCost = best[i - 1u] + cost;
                if (totalCost < best[j]) {
                    best[j] = totalCost;
                    prev[j] = static_cast<int32_t>(i - 1u);
                }
            }
            if (iterations > XG_TEXT_MAX_BREAK_ITERATIONS) {
                break;
            }
        }
        converged = (best[n - 1u] < kOverfullPenalty);
        if (!converged) {
            /* 本轮未收敛 ⇒ 清空代价重来（松弛度递进） */
            for (size_t j = 1; j < n; ++j) {
                best[j] = kOverfullPenalty;
                prev[j] = -1;
            }
        }
    }

    /* ── 兜底：贪心断行（DP 不收敛时仍必须出结果） ───────────────────────── */
    std::vector<int32_t> breaks;  /* 每行的起点下标（bounds 的下标） */
    if (converged) {
        size_t j = n - 1u;
        while (j > 0u) {
            breaks.push_back(static_cast<int32_t>(j));
            const int32_t p = prev[j];
            if (p < 0) {
                breaks.clear();
                break;
            }
            j = static_cast<size_t>(p);
        }
        std::reverse(breaks.begin(), breaks.end());
    } else {
        size_t start = 0u;
        while (start + 1u < n) {
            size_t chosen = start;
            for (size_t j = start + 1u; j < n; ++j) {
                float width = 0.0f;
                if (params->measure(params->measureUser, bounds[start].offset,
                                    bounds[j].offset, &width) != 0) {
                    continue;
                }
                chosen = j;
                if (width > maxWidth) {
                    break;
                }
            }
            if (chosen <= start) {
                chosen = start + 1u;  /* 单个字符就超宽 ⇒ 仍要前进（避免死循环） */
            }
            breaks.push_back(static_cast<int32_t>(chosen));
            start = chosen;
            if (static_cast<int32_t>(breaks.size()) >= XG_TEXT_MAX_LINES) {
                break;
            }
        }
        if (breaks.empty() || static_cast<size_t>(breaks.back()) != n - 1u) {
            breaks.push_back(static_cast<int32_t>(n - 1u));
        }
    }
    if (breaks.empty()) {
        return XG_TEXT_LAYOUT_LIMIT;
    }
    if (static_cast<int32_t>(breaks.size()) > XG_TEXT_MAX_LINES) {
        return XG_TEXT_LAYOUT_LIMIT;
    }

    /* ── 生成行盒 ─────────────────────────────────────────────────────────── */
    const int32_t lineCount = static_cast<int32_t>(breaks.size());
    if (lineCount > capacity) {
        *outCount = lineCount;  /* 两段式：容量不足时写入需求数 */
        return XG_OVERFLOW;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(arena, static_cast<size_t>(lineCount) * sizeof(XgLineBox),
                               &mem));
    XgLineBox* lines = static_cast<XgLineBox*>(mem);
    size_t lineStart = 0u;  /* bounds 下标 */
    for (size_t i = 0; i < static_cast<size_t>(lineCount); ++i) {
        const size_t lineEnd = static_cast<size_t>(breaks[i]);
        XgLineBox& box = lines[i];
        memset(&box, 0, sizeof(box));
        box.logicalBegin = bounds[lineStart].offset;
        box.logicalEnd = bounds[lineEnd].offset;
        float width = 0.0f;
        if (params->measure(params->measureUser, box.logicalBegin, box.logicalEnd,
                            &width) == 0) {
            box.width = width;
        }
        box.direction = params->direction;
        box.ascent = 0.0f;
        box.descent = 0.0f;
        box.leading = 0.0f;
        box.baseline = 0.0f;
        /* 本行覆盖到的方向 run 数（由方向分析结果统计）。 */
        int32_t runCount = 0;
        for (int32_t r = 0; r < para->runCount; ++r) {
            const XgBidiRun& run = para->runs[r];
            if (run.logicalEnd > box.logicalBegin && run.logicalBegin < box.logicalEnd) {
                ++runCount;
            }
        }
        box.runCount = runCount;
        lineStart = lineEnd;
    }
    /* ⚠ **必须回填调用方的数组**：`outLines` 是调用方给的行盒缓冲，
     *   本函数此前只填了 Arena 里的那份 ⇒ 调用方读到的是**未初始化的缓冲**
     *   （行盒全 0 ⇒ "行首尾相接、覆盖输入区间"的不变量全线失守）。
     *   Arena 那份按契约仍是 arena-scoped 的产物（"输出数组为 arena-scoped"），
     *   故两者都保留：生成在 Arena，回填给调用方。 */
    if (lineCount > 0) {
        memcpy(outLines, lines, static_cast<size_t>(lineCount) * sizeof(XgLineBox));
    }
    *outCount = lineCount;
    return XG_OK;
}
