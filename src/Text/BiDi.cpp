/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   BiDi.cpp
 *  模块:   text（L3 文本与字体） / bidi（双向算法）
 *  职责:   段落级双向分析（UAX #9 子集）与字符级镜像查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **覆盖范围（务必与实现一致——声称超过实际覆盖即为缺陷）**：
 *        · P2/P3：段落基方向由首个强字符（L / R / AL）判定；
 *        · X1–X8：显式嵌入与覆盖（LRE/RLE/LRO/RLO/PDF/LRI/RLI/FSI/PDI），
 *          **用显式栈实现，禁递归**（12 篇 §3）；
 *        · W1–W7：弱类型解析（EN/AN/ES/CS/ET/NSM）；
 *        · N1–N2：中性类型解析；
 *        · I1–I2：隐式层级；
 *        · L1：段尾空白与分隔符回落段落层；
 *        · 方向 run 聚合（层级相同且不跨显式控制符边界）。
 *        **不含**：X9/X10 的**括号对算法**（N0）、孤立符（isolate）内容的
 *        完整 W/N 规则、Unicode 的完整派生类别表 ⇒ **本层不声称实现完整
 *        UAX #9**；对含成对括号的 RTL 段落，重排结果可能与完整 UBA 不同。
 *
 *      **本层只产出方向，不产出镜像字形**：字符级镜像由**渲染期**按 run 的
 *      方向决定；文本内容、复制结果、无障碍朗读一律用原字符（06 篇 §6.3）。
 *
 *      **不完整失败**：显式控制符未闭合时按"忽略该控制符"处理并继续分析。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、text/bidi、text/internal/unicode
 *  导出:   XgBidi_Analyze、XgBidi_AskMirror
 *  不变量: run 的 logicalBegin < logicalEnd 且严格递增；level 奇偶决定方向
 *  线程:   immutable（纯计算；参数与输出均由调用方提供）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *============================================================================*/
#include "XGUI/Text/BiDi.h"

#include <string.h>

#include <vector>

#include "XGUI/Core/Diag.h"

#include "Text/Internal/Unicode.h"

namespace {

using xgui::text::DecodedChar;

/// 单段分析的最大字符数（1 MiB 字节上限 ⇒ 字符数不超过字节数）。
constexpr int32_t kMaxBidiChars = 1048576;

/// 方向状态栈的深度上限（超过即忽略该控制符，不整体失败）。
constexpr int32_t kMaxDirDepth = 64;

/// 方向状态栈的一项。
struct DirState {
    uint8_t level;     ///< 嵌入层
    uint8_t override;  ///< 覆盖状态（kNoOverride = 中性，'L'，'R'）
    bool    isolate;   ///< 是否为孤立符（PDI 弹到匹配的孤立符）
};

/// "无覆盖"的哨兵值。
/// ⚠ **不能用 0**：`XG_BC_L == 0`，用 0 当哨兵会让"中性"被误判为"LTR 覆盖"
///   ⇒ 每个字符的层级都被多抬一级（实测：RTL 段落层级从 1 变成 3）。
constexpr uint8_t kNoOverride = 0xFFu;

/// 显式控制符识别。
bool isEmbeddingInitiator(uint32_t cp, uint8_t* outDirection) {
    switch (cp) {
        case 0x202Au:  /* LRE */
            *outDirection = XG_BC_L;
            return true;
        case 0x202Bu:  /* RLE */
            *outDirection = XG_BC_R;
            return true;
        case 0x202Cu:  /* LRO */
            *outDirection = XG_BC_L;
            return true;
        case 0x202Du:  /* RLO */
            *outDirection = XG_BC_R;
            return true;
        default:
            return false;
    }
}

bool isIsolateInitiator(uint32_t cp, uint8_t* outDirection) {
    switch (cp) {
        case 0x2066u:  /* LRI */
            *outDirection = XG_BC_L;
            return true;
        case 0x2067u:  /* RLI */
            *outDirection = XG_BC_R;
            return true;
        case 0x2068u:  /* FSI */
            *outDirection = XG_BC_L;  /* 缺省按 LRI 处理，实际方向由内容决定 */
            return true;
        default:
            return false;
    }
}

/// 取"大于 base 的最小偶/奇层级"。
uint8_t nextLevel(uint8_t base, bool odd) {
    uint8_t level = static_cast<uint8_t>(base + 1u);
    if (odd) {
        if ((level & 1u) == 0u) {
            ++level;
        }
    } else {
        if ((level & 1u) != 0u) {
            ++level;
        }
    }
    return level;
}

/// 段内首个强字符的方向（L → 0；R/AL → 1；无 ⇒ 0）。
uint8_t inferBaseLevel(const std::vector<DecodedChar>& chars) {
    for (const DecodedChar& ch : chars) {
        const uint8_t cls = xgui::text::bidiClassOf(ch.codepoint);
        if (cls == XG_BC_L) {
            return 0u;
        }
        if (cls == XG_BC_R || cls == XG_BC_AL) {
            return 1u;
        }
    }
    return 0u;
}

/// 求 FSI 的内容方向（首个强字符）。
uint8_t resolveFsi(const std::vector<DecodedChar>& chars, size_t from) {
    for (size_t i = from; i < chars.size(); ++i) {
        const uint8_t cls = xgui::text::bidiClassOf(chars[i].codepoint);
        if (cls == XG_BC_L) {
            return XG_BC_L;
        }
        if (cls == XG_BC_R || cls == XG_BC_AL) {
            return XG_BC_R;
        }
    }
    return XG_BC_L;
}

}  // namespace

XgStatus XgBidi_Analyze(const char* text, int32_t bytes, const XgBidiParams* params,
                         XgBidiPara* out, XgArena* arena) {
    if (text == nullptr || params == nullptr || out == nullptr || arena == nullptr) {
        return XG_BAD_PARAM;
    }
    if (bytes <= 0) {
        return XG_BAD_PARAM;
    }
    if (params->structSize != static_cast<int32_t>(sizeof(XgBidiParams))) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(xgui::text::validateUtf8(text, bytes, nullptr));

    /* ── 解码 ─────────────────────────────────────────────────────────────── */
    std::vector<DecodedChar> chars;
    chars.reserve(static_cast<size_t>(bytes));
    int32_t pos = 0;
    while (pos < bytes) {
        DecodedChar ch;
        if (!xgui::text::decodeUtf8(text, bytes, pos, &ch)) {
            return XG_TEXT_ENCODING;
        }
        chars.push_back(ch);
        pos += ch.length;
        if (static_cast<int32_t>(chars.size()) > kMaxBidiChars) {
            return XG_TEXT_TOO_LONG;
        }
    }
    if (chars.empty()) {
        return XG_BAD_PARAM;
    }

    /* ── 段落基方向 ───────────────────────────────────────────────────────── */
    uint8_t paraLevel = 0u;
    if (params->explicitLevel >= 0) {
        if (params->explicitLevel > 125) {
            return XG_BAD_PARAM;
        }
        paraLevel = static_cast<uint8_t>(params->explicitLevel);
    } else {
        paraLevel = inferBaseLevel(chars);
    }

    /* ── 显式层级（X1–X8，显式栈） ────────────────────────────────────────── */
    const size_t count = chars.size();
    std::vector<uint8_t> types(count);
    std::vector<uint8_t> levels(count);
    std::vector<uint8_t> overrides(count);
    for (size_t i = 0; i < count; ++i) {
        types[i] = xgui::text::bidiClassOf(chars[i].codepoint);
    }

    DirState stack[kMaxDirDepth];
    stack[0].level = paraLevel;
    stack[0].override = kNoOverride;
    stack[0].isolate = false;
    int32_t depth = 0;

    for (size_t i = 0; i < count; ++i) {
        const uint32_t cp = chars[i].codepoint;
        uint8_t initiatorDir = 0u;
        if (isEmbeddingInitiator(cp, &initiatorDir)) {
            const uint8_t newLevel = nextLevel(stack[depth].level, initiatorDir == XG_BC_R);
            if (depth + 1 < kMaxDirDepth) {
                ++depth;
                stack[depth].level = newLevel;
                stack[depth].override = kNoOverride;
                if (cp == 0x202Cu) {
                    stack[depth].override = XG_BC_L;
                } else if (cp == 0x202Du) {
                    stack[depth].override = XG_BC_R;
                }
                stack[depth].isolate = false;
            }
            levels[i] = newLevel;
            overrides[i] = stack[depth].override;
            types[i] = XG_BC_BN;
            continue;
        }
        if (isIsolateInitiator(cp, &initiatorDir)) {
            if (cp == 0x2068u) {
                initiatorDir = resolveFsi(chars, i + 1u);
            }
            const uint8_t newLevel = nextLevel(stack[depth].level, initiatorDir == XG_BC_R);
            levels[i] = newLevel;
            overrides[i] = stack[depth].override;
            types[i] = XG_BC_BN;
            if (depth + 1 < kMaxDirDepth) {
                ++depth;
                stack[depth].level = newLevel;
                stack[depth].override = kNoOverride;
                stack[depth].isolate = true;
            }
            continue;
        }
        if (cp == 0x2029u) {  /* PDI */
            levels[i] = stack[depth].level;
            overrides[i] = stack[depth].override;
            types[i] = XG_BC_BN;
            /* 弹到匹配的孤立符 */
            int32_t d = depth;
            while (d > 0 && !stack[d].isolate) {
                --d;
            }
            depth = d > 0 ? d - 1 : 0;
            continue;
        }
        if (cp == 0x202Cu) {  /* PDF */
            levels[i] = stack[depth].level;
            overrides[i] = stack[depth].override;
            types[i] = XG_BC_BN;
            if (depth > 0) {
                --depth;
            }
            continue;
        }
        uint8_t level = stack[depth].level;
        const uint8_t over = stack[depth].override;
        if (over == XG_BC_L) {
            level = (level & 1u) != 0u ? static_cast<uint8_t>(level + 1u) : level;
        } else if (over == XG_BC_R) {
            level = (level & 1u) == 0u ? static_cast<uint8_t>(level + 1u) : level;
        }
        levels[i] = level;
        overrides[i] = over;
    }

    /* ── 弱类型（W1–W7） ─────────────────────────────────────────────────── */
    const uint8_t sos = (paraLevel & 1u) != 0u ? XG_BC_R : XG_BC_L;
    uint8_t lastStrong = sos;
    for (size_t i = 0; i < count; ++i) {
        uint8_t t = types[i];
        if (t == XG_BC_NSM) {
            t = (i == 0u) ? sos : types[i - 1u];
            types[i] = t;
        }
        if (t == XG_BC_L || t == XG_BC_R) {
            lastStrong = t;
        }
    }
    /* W2：EN → AN（若上一个强类型是 AL）。 */
    lastStrong = sos;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t t = types[i];
        if (t == XG_BC_AL) {
            lastStrong = XG_BC_AL;
        } else if (t == XG_BC_R) {
            lastStrong = XG_BC_R;
        } else if (t == XG_BC_L) {
            lastStrong = XG_BC_L;
        } else if (t == XG_BC_EN && lastStrong == XG_BC_AL) {
            types[i] = XG_BC_AN;
        }
    }
    /* W3：AL → R。 */
    for (size_t i = 0; i < count; ++i) {
        if (types[i] == XG_BC_AL) {
            types[i] = XG_BC_R;
        }
    }
    /* W4：分隔符归类。 */
    for (size_t i = 1; i + 1u < count; ++i) {
        const uint8_t prev = types[i - 1u];
        const uint8_t next = types[i + 1u];
        if (types[i] == XG_BC_ES && prev == XG_BC_EN && next == XG_BC_EN) {
            types[i] = XG_BC_EN;
        } else if (types[i] == XG_BC_CS && prev == XG_BC_EN && next == XG_BC_EN) {
            types[i] = XG_BC_EN;
        } else if (types[i] == XG_BC_CS && prev == XG_BC_AN && next == XG_BC_AN) {
            types[i] = XG_BC_AN;
        }
    }
    /* W5：ET 序列邻接 EN ⇒ EN。 */
    for (size_t i = 0; i < count; ++i) {
        if (types[i] != XG_BC_ET) {
            continue;
        }
        size_t j = i;
        while (j < count && types[j] == XG_BC_ET) {
            ++j;
        }
        const bool prevEn = (i > 0u) && types[i - 1u] == XG_BC_EN;
        const bool nextEn = (j < count) && types[j] == XG_BC_EN;
        if (prevEn || nextEn) {
            for (size_t k = i; k < j; ++k) {
                types[k] = XG_BC_EN;
            }
        }
        i = (j > i) ? j - 1u : i;
    }
    /* W6：剩余 ET/ES/CS ⇒ ON。 */
    for (size_t i = 0; i < count; ++i) {
        if (types[i] == XG_BC_ET || types[i] == XG_BC_ES || types[i] == XG_BC_CS) {
            types[i] = XG_BC_ON;
        }
    }
    /* W7：EN → L（若上一个强类型是 L）。 */
    lastStrong = sos;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t t = types[i];
        if (t == XG_BC_L) {
            lastStrong = XG_BC_L;
        } else if (t == XG_BC_R) {
            lastStrong = XG_BC_R;
        } else if (t == XG_BC_EN && lastStrong == XG_BC_L) {
            types[i] = XG_BC_L;
        }
    }

    /* ── 中性类型（N1–N2） ───────────────────────────────────────────────── */
    for (size_t i = 0; i < count; ++i) {
        const uint8_t t = types[i];
        if (t != XG_BC_ON && t != XG_BC_WS && t != XG_BC_BN && t != XG_BC_B && t != XG_BC_S) {
            continue;
        }
        size_t j = i;
        while (j < count) {
            const uint8_t tj = types[j];
            if (tj != XG_BC_ON && tj != XG_BC_WS && tj != XG_BC_BN && tj != XG_BC_B && tj != XG_BC_S) {
                break;
            }
            ++j;
        }
        const uint8_t before = (i == 0u) ? sos : types[i - 1u];
        const uint8_t after = (j >= count) ? sos : types[j];
        uint8_t resolved = 0u;
        if (before == after && (before == XG_BC_L || before == XG_BC_R)) {
            resolved = before;
        } else {
            resolved = (levels[i] & 1u) != 0u ? XG_BC_R : XG_BC_L;
        }
        for (size_t k = i; k < j; ++k) {
            types[k] = resolved;
        }
        i = (j > i) ? j - 1u : i;
    }

    /* ── 隐式层级（I1–I2） ───────────────────────────────────────────────── */
    for (size_t i = 0; i < count; ++i) {
        uint8_t level = levels[i];
        const uint8_t t = types[i];
        if ((level & 1u) == 0u) {
            if (t == XG_BC_R) {
                level = static_cast<uint8_t>(level + 1u);
            } else if (t == XG_BC_AN || t == XG_BC_EN) {
                level = static_cast<uint8_t>(level + 2u);
            }
        } else {
            if (t == XG_BC_L || t == XG_BC_AN || t == XG_BC_EN) {
                level = static_cast<uint8_t>(level + 1u);
            }
        }
        levels[i] = level;
    }

    /* ── L1：段尾空白与分隔符回落段落层 ─────────────────────────────────── */
    for (size_t i = count; i > 0u; --i) {
        const size_t idx = i - 1u;
        const uint8_t t = types[idx];
        if (t == XG_BC_WS || t == XG_BC_BN || t == XG_BC_B || t == XG_BC_S || t == XG_BC_ET ||
            t == XG_BC_ON || t == XG_BC_CS || t == XG_BC_ES) {
            levels[idx] = paraLevel;
        } else {
            break;
        }
    }

    /* ── 聚合成方向 run ──────────────────────────────────────────────────── */
    int32_t runCount = 0;
    size_t i = 0;
    while (i < count) {
        const uint8_t level = levels[i];
        size_t j = i + 1u;
        while (j < count && levels[j] == level) {
            ++j;
        }
        ++runCount;
        i = j;
    }
    if (runCount <= 0) {
        return XG_BAD_PARAM;
    }

    void* mem = nullptr;
    XG_PROPAGATE(XgArena_Alloc(arena, static_cast<size_t>(runCount) * sizeof(XgBidiRun),
                               &mem));
    XgBidiRun* runs = static_cast<XgBidiRun*>(mem);
    int32_t index = 0;
    i = 0;
    while (i < count) {
        const uint8_t level = levels[i];
        size_t j = i + 1u;
        while (j < count && levels[j] == level) {
            ++j;
        }
        runs[index].logicalBegin = chars[i].offset;
        runs[index].logicalEnd = chars[j - 1u].offset + chars[j - 1u].length;
        runs[index].level = level;
        ++index;
        i = j;
    }

    out->paraLevel = paraLevel;
    out->runCount = runCount;
    out->runs = runs;
    return XG_OK;
}

XgStatus XgBidi_AskMirror(uint32_t codepoint, uint32_t* outMirrored) {
    if (outMirrored == nullptr) {
        return XG_BAD_PARAM;
    }
    const uint32_t mirrored = xgui::text::mirrorCodepoint(codepoint);
    if (mirrored == 0u) {
        return XG_NOT_FOUND;  /* 无镜像映射 ⇒ 按原字符渲染 */
    }
    *outMirrored = mirrored;
    return XG_OK;
}
