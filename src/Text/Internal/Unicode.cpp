/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Unicode.cpp
 *  模块:   text（L3 文本与字体） / internal（内部数据模型）
 *  职责:   UTF-8 编解码、字符分类、字素簇边界、NFC 子集与镜像表的实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是纯查表实现**：无状态、无分配、无递归，可被任何线程调用。
 *
 *      **UTF-8 校验从严**：过长编码（C0/C1）、代理区（D800..DFFF）、超出
 *      U+10FFFF 的码点一律判非法并给出**首字节偏移**——"失败可定位"
 *      （12 篇 §3）。**不做"尽力替换"**：非法即失败。
 *
 *      **区间表按频次排序**：热路径（ASCII、西文）走最前面的比较。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、text/internal/unicode
 *  导出:   xgui::text 的 Unicode 子集函数（内部）
 *  不变量: 同输入恒得同输出（纯函数）
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *============================================================================*/
#include "Text/Internal/Unicode.h"

#include <string.h>

namespace xgui {
namespace text {
namespace {

/// 双向类别字母（与 UAX #9 的类别名一一对应）。
enum BidiClass : uint8_t {
    XG_BC_L = 'L',   ///< 强左向
    XG_BC_R = 'R',   ///< 强右向
    XG_BC_AL = 'A',  ///< 强右向（阿拉伯字母）
    XG_BC_EN = 'E',  ///< 欧洲数字
    XG_BC_AN = 'N',  ///< 阿拉伯数字
    XG_BC_ES = 'E',  ///< 欧洲分隔符
    XG_BC_CS = 'C',  ///< 通用分隔符
    XG_BC_ET = 'T',  ///< 欧洲终止符
    XG_BC_WS = 'S',  ///< 空白
    XG_BC_ON = 'O',  ///< 其他中性
    XG_BC_NSM = 'M', ///< 非间隔标记
    XG_BC_BN = 'B',  ///< 边界中性
    XG_BC_B = 'P',   ///< 段落分隔
    XG_BC_S = 'X'    ///< 段分隔
};

/// 镜像表项（原字符 ⇒ 镜像字符），按 codepoint 升序。
struct MirrorPair {
    uint32_t codepoint;
    uint32_t mirrored;
};

/// 内置镜像表（Bidi_Mirroring 的常用子集；随内核发布，不联网）。
constexpr MirrorPair kMirrorTable[] = {
    {0x0028u, 0x0029u}, {0x003Cu, 0x003Eu}, {0x005Bu, 0x005Du}, {0x007Bu, 0x007Du},
    {0x00ABu, 0x00BBu}, {0x2039u, 0x203Au}, {0x2045u, 0x2046u}, {0x207Du, 0x207Eu},
    {0x208Du, 0x208Eu}, {0x2208u, 0x220Bu}, {0x2209u, 0x220Cu}, {0x220Au, 0x220Bu},
    {0x2223u, 0x2224u}, {0x2225u, 0x2226u}, {0x223Cu, 0x223Du}, {0x2243u, 0x2242u},
    {0x2245u, 0x2246u}, {0x2252u, 0x2253u}, {0x2254u, 0x2255u}, {0x2264u, 0x2265u},
    {0x2266u, 0x2267u}, {0x226Au, 0x226Bu}, {0x226Eu, 0x226Fu}, {0x2270u, 0x2271u},
    {0x2272u, 0x2273u}, {0x2274u, 0x2275u}, {0x2276u, 0x2277u}, {0x2278u, 0x2279u},
    {0x227Au, 0x227Bu}, {0x227Cu, 0x227Du}, {0x227Eu, 0x227Fu}, {0x2282u, 0x2283u},
    {0x2284u, 0x2285u}, {0x2286u, 0x2287u}, {0x2288u, 0x2289u}, {0x228Au, 0x228Bu},
    {0x228Fu, 0x2290u}, {0x2291u, 0x2292u}, {0x22A2u, 0x22A3u}, {0x22A6u, 0x22A7u},
    {0x22A8u, 0x22A9u}, {0x22B0u, 0x22B1u}, {0x22B2u, 0x22B3u}, {0x22B4u, 0x22B5u},
    {0x22B6u, 0x22B7u}, {0x22B8u, 0x22B9u}, {0x22BAu, 0x22BBu}, {0x22BCu, 0x22BDu},
    {0x22BEu, 0x22BFu}, {0x22C0u, 0x22C1u}, {0x22C2u, 0x22C3u}, {0x22C4u, 0x22C5u},
    {0x22C6u, 0x22C7u}, {0x22C8u, 0x22C9u}, {0x22CAu, 0x22CBu}, {0x22D0u, 0x22D1u},
    {0x22D6u, 0x22D7u}, {0x22D8u, 0x22D9u}, {0x22DAu, 0x22DBu}, {0x22DCu, 0x22DDu},
    {0x22DEu, 0x22DFu}, {0x22E0u, 0x22E1u}, {0x22E2u, 0x22E3u}, {0x22E4u, 0x22E5u},
    {0x22E6u, 0x22E7u}, {0x22E8u, 0x22E9u}, {0x22EAu, 0x22EBu}, {0x22ECu, 0x22EDu},
    {0x22EEu, 0x22EFu}, {0x22F0u, 0x22F1u}, {0x22F2u, 0x22F3u}, {0x22F4u, 0x22F5u},
    {0x22F6u, 0x22F7u}, {0x22F8u, 0x22F9u}, {0x22FAu, 0x22FBu}, {0x22FCu, 0x22FDu},
    {0x22FEu, 0x22FFu}, {0x2308u, 0x2309u}, {0x230Au, 0x230Bu}, {0x2329u, 0x232Au},
    {0x2768u, 0x2769u}, {0x276Au, 0x276Bu}, {0x276Cu, 0x276Du}, {0x276Eu, 0x276Fu},
    {0x2770u, 0x2771u}, {0x2772u, 0x2773u}, {0x2774u, 0x2775u}, {0x27C5u, 0x27C6u},
    {0x27E6u, 0x27E7u}, {0x27E8u, 0x27E9u}, {0x27EAu, 0x27EBu}, {0x27ECu, 0x27EDu},
    {0x27EEu, 0x27EFu}, {0x2983u, 0x2984u}, {0x2985u, 0x2986u}, {0x2987u, 0x2988u},
    {0x2989u, 0x298Au}, {0x298Bu, 0x298Cu}, {0x298Du, 0x298Eu}, {0x298Fu, 0x2990u},
    {0x2991u, 0x2992u}, {0x2993u, 0x2994u}, {0x2995u, 0x2996u}, {0x2997u, 0x2998u},
    {0x29D8u, 0x29D9u}, {0x29DAu, 0x29DBu}, {0x29FCu, 0x29FDu}, {0x2E22u, 0x2E23u},
    {0x2E24u, 0x2E25u}, {0x2E26u, 0x2E27u}, {0x2E28u, 0x2E29u}, {0x3008u, 0x3009u},
    {0x300Au, 0x300Bu}, {0x300Cu, 0x300Du}, {0x300Eu, 0x300Fu}, {0x3010u, 0x3011u},
    {0x3014u, 0x3015u}, {0x3016u, 0x3017u}, {0x3018u, 0x3019u}, {0x301Au, 0x301Bu},
    {0xFE59u, 0xFE5Au}, {0xFE5Bu, 0xFE5Cu}, {0xFE5Du, 0xFE5Eu}, {0xFF08u, 0xFF09u},
    {0xFF1Cu, 0xFF1Eu}, {0xFF3Bu, 0xFF3Du}, {0xFF5Bu, 0xFF5Du}, {0xFF5Fu, 0xFF60u},
    {0xFF62u, 0xFF63u}
};

/// NFC 子集表项：base + mark ⇒ 预组合码点。
struct ComposeTriple {
    uint32_t base;
    uint32_t mark;
    uint32_t composed;
};

/// 内置 NFC 子集表（拉丁重音组合 + 少量希腊组合）。
constexpr ComposeTriple kComposeTable[] = {
    {0x0061u, 0x0300u, 0x00E0u}, {0x0061u, 0x0301u, 0x00E1u}, {0x0061u, 0x0302u, 0x00E2u},
    {0x0061u, 0x0303u, 0x00E3u}, {0x0061u, 0x0308u, 0x00E4u}, {0x0061u, 0x030Au, 0x00E5u},
    {0x0061u, 0x030Cu, 0x00E7u}, {0x0065u, 0x0300u, 0x00E8u}, {0x0065u, 0x0301u, 0x00E9u},
    {0x0065u, 0x0302u, 0x00EAu}, {0x0065u, 0x0303u, 0x00EBu}, {0x0065u, 0x0308u, 0x00EBu},
    {0x0065u, 0x030Cu, 0x011Bu}, {0x0069u, 0x0300u, 0x00ECu}, {0x0069u, 0x0301u, 0x00EDu},
    {0x0069u, 0x0302u, 0x00EEu}, {0x0069u, 0x0303u, 0x00EFu}, {0x0069u, 0x0308u, 0x00EFu},
    {0x0069u, 0x030Cu, 0x012Bu}, {0x006Fu, 0x0300u, 0x00F2u}, {0x006Fu, 0x0301u, 0x00F3u},
    {0x006Fu, 0x0302u, 0x00F4u}, {0x006Fu, 0x0303u, 0x00F5u}, {0x006Fu, 0x0308u, 0x00F6u},
    {0x006Fu, 0x030Cu, 0x0151u}, {0x0075u, 0x0300u, 0x00F9u}, {0x0075u, 0x0301u, 0x00FAu},
    {0x0075u, 0x0302u, 0x00FBu}, {0x0075u, 0x0303u, 0x00FCu}, {0x0075u, 0x0308u, 0x00FCu},
    {0x0075u, 0x030Cu, 0x016Bu}, {0x0079u, 0x0301u, 0x00FDu}, {0x0079u, 0x0308u, 0x00FFu},
    {0x0063u, 0x0327u, 0x00E7u}, {0x0063u, 0x0301u, 0x0107u}, {0x006Eu, 0x0303u, 0x00F1u},
    {0x006Eu, 0x0301u, 0x0144u}, {0x0073u, 0x0301u, 0x015Du}, {0x0073u, 0x030Cu, 0x015Bu},
    {0x0072u, 0x0301u, 0x0154u}, {0x0072u, 0x0303u, 0x0155u}, {0x0072u, 0x030Cu, 0x0161u},
    {0x007Au, 0x0301u, 0x017Au}, {0x007Au, 0x0303u, 0x017Cu}, {0x007Au, 0x030Cu, 0x017Eu},
    {0x006Fu, 0x0301u, 0x014Du}, {0x004Fu, 0x030Cu, 0x04E8u}, {0x03B1u, 0x0301u, 0x03ACu},
    {0x03B5u, 0x0301u, 0x03EBu}, {0x03B9u, 0x0308u, 0x03EBu}
};

}  // namespace

XgStatus validateUtf8(const char* text, int32_t length, int32_t* outErrorOffset) {
    if (text == nullptr) {
        return XG_BAD_PARAM;
    }
    if (length < 0) {
        return XG_BAD_PARAM;
    }
    int32_t i = 0;
    while (i < length) {
        const uint8_t b0 = static_cast<uint8_t>(text[i]);
        int32_t need = 0;
        uint32_t cp = 0;
        uint8_t lo = 0x80u;  ///< 第二字节的合法下界
        uint8_t hi = 0xBFu;  ///< 第二字节的合法上界
        if (b0 <= 0x7Fu) {
            ++i;
            continue;
        } else if (b0 >= 0xC2u && b0 <= 0xDFu) {
            need = 1;
            cp = static_cast<uint32_t>(b0 & 0x1Fu);
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            need = 2;
            cp = static_cast<uint32_t>(b0 & 0x0Fu);
            if (b0 == 0xE0u) {
                lo = 0xA0u;
            } else if (b0 == 0xEDu) {
                hi = 0x9Fu;  /* 排除代理区 */
            }
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            need = 3;
            cp = static_cast<uint32_t>(b0 & 0x07u);
            if (b0 == 0xF0u) {
                lo = 0x90u;
            } else if (b0 == 0xF4u) {
                hi = 0x8Fu;  /* 排除 > U+10FFFF */
            }
        } else {
            /* 0x80..0xC1 与 0xF5..0xFF 一律非法（续字节落单、过长编码、超范围） */
            if (outErrorOffset != nullptr) {
                *outErrorOffset = i;
            }
            return XG_TEXT_ENCODING;
        }
        if (i + need >= length) {  /* 续字节不足 ⇒ 序列被截断 */
            if (outErrorOffset != nullptr) {
                *outErrorOffset = i;
            }
            return XG_TEXT_ENCODING;
        }
        for (int32_t k = 1; k <= need; ++k) {
            const uint8_t bk = static_cast<uint8_t>(text[i + k]);
            const uint8_t blo = (k == 1) ? lo : 0x80u;
            const uint8_t bhi = (k == 1) ? hi : 0xBFu;
            if (bk < blo || bk > bhi) {
                if (outErrorOffset != nullptr) {
                    *outErrorOffset = i;
                }
                return XG_TEXT_ENCODING;
            }
            cp = (cp << 6) | static_cast<uint32_t>(bk & 0x3Fu);
        }
        i += need + 1;
    }
    return XG_OK;
}

bool decodeUtf8(const char* text, int32_t length, int32_t offset, DecodedChar* out) {
    if (text == nullptr || out == nullptr || offset < 0 || offset >= length) {
        return false;
    }
    const uint8_t b0 = static_cast<uint8_t>(text[offset]);
    int32_t need = 0;
    uint32_t cp = 0;
    uint8_t lo = 0x80u;
    uint8_t hi = 0xBFu;
    if (b0 <= 0x7Fu) {
        out->codepoint = b0;
        out->offset = offset;
        out->length = 1;
        return true;
    } else if (b0 >= 0xC2u && b0 <= 0xDFu) {
        need = 1;
        cp = static_cast<uint32_t>(b0 & 0x1Fu);
    } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
        need = 2;
        cp = static_cast<uint32_t>(b0 & 0x0Fu);
        if (b0 == 0xE0u) {
            lo = 0xA0u;
        } else if (b0 == 0xEDu) {
            hi = 0x9Fu;
        }
    } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
        need = 3;
        cp = static_cast<uint32_t>(b0 & 0x07u);
        if (b0 == 0xF0u) {
            lo = 0x90u;
        } else if (b0 == 0xF4u) {
            hi = 0x8Fu;
        }
    } else {
        return false;
    }
    if (offset + need >= length) {
        return false;
    }
    for (int32_t k = 1; k <= need; ++k) {
        const uint8_t bk = static_cast<uint8_t>(text[offset + k]);
        const uint8_t blo = (k == 1) ? lo : 0x80u;
        const uint8_t bhi = (k == 1) ? hi : 0xBFu;
        if (bk < blo || bk > bhi) {
            return false;
        }
        cp = (cp << 6) | static_cast<uint32_t>(bk & 0x3Fu);
    }
    out->codepoint = cp;
    out->offset = offset;
    out->length = need + 1;
    return true;
}

int32_t encodeUtf8(uint32_t codepoint, char* buf) {
    if (buf == nullptr) {
        return 0;
    }
    if (codepoint > 0x10FFFFu || (codepoint >= 0xD800u && codepoint <= 0xDFFFu)) {
        return 0;
    }
    if (codepoint <= 0x7Fu) {
        buf[0] = static_cast<char>(codepoint);
        return 1;
    }
    if (codepoint <= 0x7FFu) {
        buf[0] = static_cast<char>(0xC0u | (codepoint >> 6));
        buf[1] = static_cast<char>(0x80u | (codepoint & 0x3Fu));
        return 2;
    }
    if (codepoint <= 0xFFFFu) {
        buf[0] = static_cast<char>(0xE0u | (codepoint >> 12));
        buf[1] = static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu));
        buf[2] = static_cast<char>(0x80u | (codepoint & 0x3Fu));
        return 3;
    }
    buf[0] = static_cast<char>(0xF0u | (codepoint >> 18));
    buf[1] = static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu));
    buf[2] = static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu));
    buf[3] = static_cast<char>(0x80u | (codepoint & 0x3Fu));
    return 4;
}

uint8_t scriptOf(uint32_t cp) {
    /* XG_SCRIPT_COMMON = 0, LATIN = 1, ARABIC = 2, HEBREW = 3,
       DEVANAGARI = 4, HAN = 5, HANGUL = 6, KATAKANA = 7, THAI = 8 */
    if (cp < 0x0041u) {
        return 0u;  /* COMMON：控制符、数字、标点 */
    }
    if (cp <= 0x005Au || (cp >= 0x0061u && cp <= 0x007Au)) {
        return 1u;  /* LATIN */
    }
    if (cp >= 0x00AAu && cp <= 0x02B8u) {
        return 1u;  /* LATIN 扩展 */
    }
    if (cp >= 0x0370u && cp <= 0x04FFu) {
        return 1u;  /* 希腊/西里尔：枚举无槽位 ⇒ 按西文整形规则 */
    }
    if (cp >= 0x0530u && cp <= 0x05FFu) {
        return 3u;  /* HEBREW */
    }
    if (cp >= 0x0600u && cp <= 0x06FFu) {
        return 2u;  /* ARABIC */
    }
    if (cp >= 0x0750u && cp <= 0x077Fu) {
        return 2u;  /* ARABIC 补充 */
    }
    if (cp >= 0x0900u && cp <= 0x0DFFu) {
        return 4u;  /* DEVANAGARI（其余印度系脚本同槽位） */
    }
    if (cp >= 0x0E00u && cp <= 0x0EFFu) {
        return 8u;  /* THAI（含老挝） */
    }
    if (cp >= 0x1100u && cp <= 0x11FFu) {
        return 6u;  /* HANGUL 谚文字母 */
    }
    if (cp >= 0x3040u && cp <= 0x30FFu) {
        return 7u;  /* KATAKANA */
    }
    if (cp >= 0x3130u && cp <= 0x318Fu) {
        return 6u;  /* HANGUL 兼容字母 */
    }
    if (cp >= 0x3400u && cp <= 0x4DBFu) {
        return 5u;  /* HAN 扩展 A */
    }
    if (cp >= 0x4E00u && cp <= 0x9FFFu) {
        return 5u;  /* HAN */
    }
    if (cp >= 0xA000u && cp <= 0xA4CFu) {
        return 5u;  /* HAN（彝文） */
    }
    if (cp >= 0xAC00u && cp <= 0xD7AFu) {
        return 6u;  /* HANGUL 音节 */
    }
    if (cp >= 0x20000u && cp <= 0x2A6DFu) {
        return 5u;  /* HAN 扩展 B */
    }
    return 0u;  /* 其余按 COMMON */
}

bool isCombiningMark(uint32_t cp) {
    if (cp >= 0x0300u && cp <= 0x036Fu) {
        return true;  /* 组合附加符号 */
    }
    if (cp >= 0x1AB0u && cp <= 0x1AFFu) {
        return true;
    }
    if (cp >= 0x1DC0u && cp <= 0x1DFFu) {
        return true;
    }
    if (cp >= 0x20D0u && cp <= 0x20FFu) {
        return true;
    }
    if (cp >= 0xFE20u && cp <= 0xFE2Fu) {
        return true;
    }
    return false;
}

bool isSpace(uint32_t cp) {
    if (cp == 0x0020u || cp == 0x0009u || cp == 0x000Au || cp == 0x000Bu ||
        cp == 0x000Cu || cp == 0x000Du) {
        return true;
    }
    if (cp == 0x00A0u) {
        return true;
    }
    if (cp >= 0x2000u && cp <= 0x200Au) {
        return true;
    }
    if (cp == 0x3000u) {
        return true;
    }
    return false;
}

bool isIdeographic(uint32_t cp) {
    const uint8_t s = scriptOf(cp);
    return s == 5u || s == 6u || s == 7u;
}

bool isAlphabetic(uint32_t cp) {
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) {
        return true;
    }
    if (cp >= 0x00C0u && cp <= 0x024Fu) {
        return true;
    }
    if (cp >= 0x0370u && cp <= 0x04FFu) {
        return true;
    }
    if (cp >= 0x0530u && cp <= 0x058Fu) {
        return true;
    }
    if (cp >= 0x05D0u && cp <= 0x05EAu) {
        return true;
    }
    if (cp >= 0x0620u && cp <= 0x064Au) {
        return true;
    }
    if (cp >= 0x0900u && cp <= 0x097Fu) {
        return true;
    }
    if (cp >= 0x0E00u && cp <= 0x0E7Fu) {
        return true;
    }
    if (cp >= 0x3040u && cp <= 0xD7AFu) {
        return true;
    }
    if (cp >= 0xF900u && cp <= 0xFAFFu) {
        return true;
    }
    if (cp >= 0x20000u && cp <= 0x2A6DFu) {
        return true;
    }
    return false;
}

uint8_t bidiClassOf(uint32_t cp) {
    if (cp == 0x000Au || cp == 0x000Du || (cp >= 0x001Cu && cp <= 0x001Eu)) {
        return XG_BC_S;
    }
    if (cp == 0x0009u || cp == 0x000Bu || cp == 0x001Fu) {
        return XG_BC_B;
    }
    if (cp <= 0x0008u || (cp >= 0x000Eu && cp <= 0x001Bu) || cp == 0x007Fu ||
        (cp >= 0x0080u && cp <= 0x009Fu) || (cp >= 0x200Bu && cp <= 0x200Du) ||
        (cp >= 0x2060u && cp <= 0x2064u) || cp == 0xFEFFu) {
        return XG_BC_BN;
    }
    if (cp == 0x0020u || (cp >= 0x2000u && cp <= 0x200Au) || cp == 0x3000u) {
        return XG_BC_WS;
    }
    if (cp >= 0x0300u && cp <= 0x036Fu) {
        return XG_BC_NSM;
    }
    if (cp == 0x002Cu || cp == 0x002Eu || cp == 0x002Fu || cp == 0x003Au || cp == 0x00A0u) {
        return XG_BC_CS;
    }
    if (cp == 0x0023u || cp == 0x0024u || cp == 0x0025u || cp == 0x002Bu ||
        (cp >= 0x00A2u && cp <= 0x00A5u) || cp == 0x00B0u || cp == 0x00B1u) {
        return XG_BC_ET;
    }
    if (cp >= 0x0030u && cp <= 0x0039u) {
        return XG_BC_EN;
    }
    if ((cp >= 0x0041u && cp <= 0x005Au) || (cp >= 0x0061u && cp <= 0x007Au)) {
        return XG_BC_L;
    }
    if (cp >= 0x00C0u && cp <= 0x02B8u) {
        return XG_BC_L;
    }
    if (cp >= 0x0370u && cp <= 0x058Fu) {
        return XG_BC_L;
    }
    if (cp >= 0x05D0u && cp <= 0x05EAu) {
        return XG_BC_R;
    }
    if (cp >= 0x0660u && cp <= 0x0669u) {
        return XG_BC_AN;
    }
    if (cp >= 0x066Bu && cp <= 0x066Cu) {
        return XG_BC_AN;
    }
    if (cp == 0x08E2u || (cp >= 0x10E60u && cp <= 0x10E7Eu)) {
        return XG_BC_AN;
    }
    if (cp >= 0x0608u && cp <= 0x060Bu) {
        return XG_BC_AL;
    }
    if (cp >= 0x0600u && cp <= 0x07BFu) {
        return XG_BC_AL;
    }
    if (cp >= 0xFB1Du && cp <= 0xFB4Fu) {
        return XG_BC_R;
    }
    if (cp >= 0xFB50u && cp <= 0xFDFFu) {
        return XG_BC_AL;
    }
    if (cp >= 0xFE70u && cp <= 0xFEFFu) {
        return XG_BC_AL;
    }
    if (cp == 0x200Eu) {
        return XG_BC_L;
    }
    if (cp == 0x200Fu || (cp >= 0x202Au && cp <= 0x202Eu) ||
        (cp >= 0x2066u && cp <= 0x2069u)) {
        return XG_BC_R;
    }
    if (cp >= 0x0900u && cp <= 0x0DFFu) {
        return XG_BC_L;
    }
    if (cp >= 0x0E00u && cp <= 0x0EFFu) {
        return XG_BC_L;
    }
    if (cp >= 0x1E00u && cp <= 0x1EFFu) {
        return XG_BC_L;
    }
    if (cp >= 0x2000u && cp <= 0x2BFFu) {
        return XG_BC_ON;
    }
    if (cp >= 0x3040u && cp <= 0xD7AFu) {
        return XG_BC_L;
    }
    if (cp >= 0xF900u && cp <= 0xFAFFu) {
        return XG_BC_L;
    }
    if (cp >= 0xFF01u && cp <= 0xFF60u) {
        return XG_BC_ON;
    }
    if (cp >= 0x20000u && cp <= 0x2A6DFu) {
        return XG_BC_L;
    }
    if (cp >= 0x0021u && cp <= 0x0022u) {
        return XG_BC_ON;
    }
    if (cp >= 0x0026u && cp <= 0x002Au) {
        return XG_BC_ON;
    }
    if (cp >= 0x003Bu && cp <= 0x0040u) {
        return XG_BC_ON;
    }
    if (cp >= 0x005Bu && cp <= 0x0060u) {
        return XG_BC_ON;
    }
    if (cp >= 0x007Bu && cp <= 0x007Eu) {
        return XG_BC_ON;
    }
    return XG_BC_ON;
}

uint32_t mirrorCodepoint(uint32_t cp) {
    size_t lo = 0;
    size_t hi = sizeof(kMirrorTable) / sizeof(kMirrorTable[0]);
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (kMirrorTable[mid].codepoint == cp) {
            return kMirrorTable[mid].mirrored;
        }
        if (kMirrorTable[mid].codepoint < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return 0u;
}

uint32_t composeCanonical(uint32_t base, uint32_t mark) {
    for (const ComposeTriple& e : kComposeTable) {
        if (e.base == base && e.mark == mark) {
            return e.composed;
        }
    }
    return 0u;
}

bool decomposeCanonical(uint32_t cp, uint32_t* outBase, uint32_t* outMark) {
    for (const ComposeTriple& e : kComposeTable) {
        if (e.composed == cp) {
            if (outBase != nullptr) {
                *outBase = e.base;
            }
            if (outMark != nullptr) {
                *outMark = e.mark;
            }
            return true;
        }
    }
    return false;
}

}  // namespace text
}  // namespace xgui
