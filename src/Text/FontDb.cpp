/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FontDb.cpp
 *  模块:   text（L3 文本与字体） / fontdb（字体库、匹配与回退链）
 *  职责:   字体库的打开/关闭/重扫、族内匹配、按脚本分链的回退链构造与族列举
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **字体库是长生命周期对象**：由宿主创建、持有并关闭；关闭后所有由它
 *      派生的字体句柄失效（`XG_STALE_HANDLE`），不做"隐式重建"。
 *      **字体来源**：① 内建兜底位图字体（自研，无第三方二进制）；② 宿主
 *      **注入的字体源**（`XgFontDb_AddSource`，TrueType 字节，公共入口——
 *      冻结面原先只有 `XgFontDb_Open` 扫描系统源，宿主无法注入自己的字体）。
 *      **内核不做文件系统 IO**（12 篇 §2）：宿主读出字节后交给引擎。
 *
 *      **匹配必须确定性**：同分候选按"字体加入顺序 + face 下标"取第一个，
 *      否则"同一描述两次调用返回不同字体"会让排版缓存键与实际渲染错位。
 *
 *      **回退链按脚本分链**：不同脚本的最优回退源不同，单链会把一行文本
 *      逼成"逐字符换字体"的碎片。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、core/diag、
 *          text/fontdb、text/font、text/internal/fontstore、
 *          text/internal/fontsource、text/internal/builtinfont、
 *          text/internal/unicode
 *  导出:   XgFontDb_Open/Close/Scan/Match/BuildFallbackChain/AskFamily/
 *          AddSource/AddSourcePath
 *  不变量: 链的 fontCount >= chainCount；chainOffsets[0] == 0；匹配结果确定；
 *          注入字体与库内 face **分池**（扫描不误伤注入源）
 *  线程:   thread-affine（字体库绑定创建线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *      2026-10-22  rev2  修 `XgFontDb_Scan` 的**未初始化读**（真修，不降级）：
 *                       三个暂存数组（kept/added/stale）**整体零初始化** ⇒
 *                       消除 `-Werror=maybe-uninitialized`（只在 -O2/-O3 + UBSan
 *                       的内联优化下暴露 ⇒ **挡住 UBSan 全仓构建**）；语义不变。
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-23  rev4  **宿主注入字体源**（批次 6 议题一）：新增
 *                      `XgFontDb_AddSource`（注入字体参与匹配/回退链/族列举，
 *                      按内容哈希去重）与 `XgFontDb_AddSourcePath`（本波
 *                      **不支持** ⇒ 恒返回 `XG_UNSUPPORTED`）；注入 face 与
 *                      库内 face **分池** ⇒ `XgFontDb_Scan` 不误伤注入源。
 *      2026-10-23  rev5  **限额闸门前置**（接管核验发现）：`XgFontDb_AddSource`
 *                      原先**先算内容哈希、后查字节限额** ⇒ `hashBytes` 会按
 *                      声明的 size **逐字节读满** ⇒ 宿主传"声明 size 很大、
 *                      实际缓冲很小"的指针时**越界读 32 MiB**（12 篇 §2.2/
 *                      §3「不信任长度字段」）⇒ 闸门前移到**第一处字节读取之前**
 *                      （并排在「注入源数量上限」之前 ⇒ 同一类失败恒定同一个码）。
 *                      注释订正：「内核不执行文件系统 IO」的出处由「12 篇 §7」
 *                      （实为隐私）改为 **01 篇 §8**（最小权限）。
 *      2026-10-23  rev6  `XgFontDb_AddSource` 注入的字体标记为「**由字体库
 *                      持有**」⇒ 宿主单独 `XgFont_Close` 被拒（`XG_UNSUPPORTED`，
 *                      公共头已承诺）⇒ 不会让字体从库里**静默消失**。
 *============================================================================*/
#include "XGUI/Text/FontDb.h"

#include <string.h>

#include <string>
#include <vector>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

#include "Text/Internal/BuiltinFont.h"
#include "Text/Internal/FontSource.h"
#include "Text/Internal/FontStore.h"
#include "Text/Internal/Unicode.h"

/// 单个字体库最多持有的 face 数（内建 1 个 + 宿主来源上限 64 个 + 余量）。
constexpr int32_t kMaxDbFaces = 72;

/// 宿主注入字体（TrueType）的数量上限（注入源由宿主持有，不是系统视图）。
constexpr int32_t kMaxDbInjected = 32;

/// 字体库对象（**全局作用域**：公共头以 `typedef struct XgFontDb XgFontDb`
/// 声明了不透明类型 ⇒ 此处补全它；由 XgMem 分配，**owned** 所有权）。
struct XgFontDb {
    XgThreadId owner;        ///< 亲和线程
    uint32_t generation;     ///< 代次（变更即令回退链缓存失效）
    int32_t faceCount;       ///< 本库持有的 face 数
    XgHandle faces[kMaxDbFaces];  ///< 本库派生的 face 句柄
    int32_t injectedCount;   ///< 宿主注入的字体数（TrueType；**独立分池**）
    XgHandle injectedFaces[kMaxDbInjected];  ///< 注入字体的句柄
    uint32_t injectedHashes[kMaxDbInjected]; ///< 注入字体的内容哈希（去重）
};

namespace {

/// 每个脚本链的候选上限（= XG_FONT_FALLBACK_CHAIN_MAX）。
constexpr uint32_t kChainMax = XG_FONT_FALLBACK_CHAIN_MAX;

/// 各脚本的取样字符（用于估算 face 对某脚本的覆盖率）。
struct ScriptSample {
    uint8_t script;
    const char* sample;
};

constexpr ScriptSample kScriptSamples[] = {
    {1u, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789"},
    {2u, "\xD8\xA7\xD8\xA8\xD8\xAA\xD8\xAB\xD8\xAC\xD8\xAD\xD8\xAE\xD8\xAF"
         "\xD9\x88\xD9\x89\xD9\x8A\xD9\x8B\xD9\x8C\xD9\x8D\xD9\x8E\xD9\x8F"
         "\xD9\x90\xD9\x91\xD9\x92\xD9\x93\xD9\x94\xD9\x95\xD9\x96"},
    {3u, "\xD7\x90\xD7\x91\xD7\x92\xD7\x93\xD7\x94\xD7\x95\xD7\x96\xD7\x97"
         "\xD7\x98\xD7\x99\xD7\x9A\xD7\x9B\xD7\x9C\xD7\x9D\xD7\x9E\xD7\x9F"
         "\xD7\xA0\xD7\xA1\xD7\xA2\xD7\xA3\xD7\xA4"},
    {4u, "\xE0\xA4\x95\xE0\xA4\x96\xE0\xA4\x97\xE0\xA4\x98\xE0\xA4\x99"
         "\xE0\xA4\x9A\xE0\xA4\x9B\xE0\xA4\x9C\xE0\xA4\x9D\xE0\xA4\x9E"
         "\xE0\xA4\x9F\xE0\xA4\xA0\xE0\xA4\xA1\xE0\xA4\xA2\xE0\xA4\xA3"},
    {5u, "\xE4\xB8\x80\xE4\xB8\x81\xE4\xB8\x89\xE4\xB8\x9A\xE4\xB8\xA7"
         "\xE4\xBA\xBA\xE4\xBA\xBA\xE5\xAD\x97\xE6\x97\xA5\xE6\x9C\x88"
         "\xE6\x9C\xA8\xE8\xA1\x8C\xE9\xA6\x96\xE9\xA6\x99\xE9\xBB\x84"},
    {6u, "\xEA\xB0\x80\xEA\xB0\x81\xEA\xB0\x82\xEA\xB0\x83\xEA\xB0\x84"
         "\xEA\xB0\x85\xEA\xB0\x86\xEA\xB0\x87\xEA\xB0\x88\xEA\xB0\x89"
         "\xEA\xB0\x8A\xEA\xB0\x8B\xEA\xB0\x8C\xEA\xB0\x8D\xEA\xB0\x8E"},
    {7u, "\xE3\x82\xA2\xE3\x82\xA4\xE3\x82\xA6\xE3\x82\xA8\xE3\x82\xAA"
         "\xE3\x82\xAC\xE3\x82\xAE\xE3\x82\xB0\xE3\x82\xB2\xE3\x82\xB4"
         "\xE3\x82\xB6\xE3\x82\xB8\xE3\x82\xBA\xE3\x82\xBC\xE3\x82\xBE"},
    {8u, "\xE0\xB8\x81\xE0\xB8\x82\xE0\xB8\x83\xE0\xB8\x84\xE0\xB8\x85"
         "\xE0\xB8\x86\xE0\xB8\x87\xE0\xB8\x88\xE0\xB8\x89\xE0\xB8\x8A"
         "\xE0\xB8\x8B\xE0\xB8\x8C\xE0\xB8\x8D\xE0\xB8\x8E\xE0\xB8\x8F"}
};

/// ASCII 全覆盖的取样（通用兜底链用）。
constexpr const char* kAsciiSample =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";

/// ASCII 折叠（仅 A-Z；家族名以 ASCII 为主，非 ASCII 码点按原样比较）。
char foldAscii(char c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

/// 家族名是否相等（大小写不敏感）。
bool familyEquals(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    size_t i = 0;
    for (; a[i] != '\0'; ++i) {
        if (b[i] == '\0') {
            return false;
        }
        if (foldAscii(a[i]) != foldAscii(b[i])) {
            return false;
        }
    }
    return b[i] == '\0';
}

/// 家族名别名匹配（a ≈ b ⇒ "Noto Sans CJK SC" 之于 "Noto Sans CJK"）。
bool familyAlias(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    const size_t len = strlen(b);
    if (len == 0u || len >= strlen(a)) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (foldAscii(a[i]) != foldAscii(b[i])) {
            return false;
        }
    }
    return true;
}

/// 家族名别名匹配（b 以 a 开头）。
bool familyAliasOf(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    const size_t len = strlen(a);
    if (len == 0u || len >= strlen(b)) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (foldAscii(a[i]) != foldAscii(b[i])) {
            return false;
        }
    }
    return true;
}

/// 断言字体库线程亲和。
XgStatus checkAffinity(const XgFontDb* db) {
    if (db == nullptr) {
        return XG_BAD_PARAM;
    }
    if (XgThread_Current() != db->owner) {
        return XG_WRONG_THREAD;
    }
    return XG_OK;
}

/// 把解析好的 face 登记进全局注册表（返回句柄；**不**触碰字体库的 face 列表）。
XgStatus createFace(XgFontDb* db, xgui::text::FontFace* face, XgHandle* outHandle) {
    if (db == nullptr || face == nullptr || outHandle == nullptr) {
        return XG_BAD_PARAM;
    }
    face->owner = db->owner;
    *outHandle = xgui::text::fontRegistry().addFace(*face);
    return XG_OK;
}

/// 登记 face 并追加到字体库的 face 列表。
XgStatus registerFace(XgFontDb* db, xgui::text::FontFace* face) {
    if (db->faceCount >= kMaxDbFaces) {
        return XG_TEXT_TOO_LONG;
    }
    XgHandle handle = XG_HANDLE_NULL;
    const XgStatus st = createFace(db, face, &handle);
    if (st != XG_OK) {
        return st;
    }
    db->faces[db->faceCount] = handle;
    ++db->faceCount;
    return XG_OK;
}

/// face 对某脚本取样字符的覆盖率（0..1）。
///
/// 说明：走**统一入口**（库内位图字体与注入的 TrueType 字体同一条路）⇒
/// 注入字体参与脚本链排序（06 篇 §3.3 的回退链按脚本分链）。
float scriptCoverage(XgHandle handle, const char* sample) {
    if (sample == nullptr || sample[0] == '\0') {
        return 0.0f;
    }
    size_t total = 0;
    size_t covered = 0;
    int32_t pos = 0;
    const int32_t len = static_cast<int32_t>(strlen(sample));
    while (pos < len) {
        xgui::text::DecodedChar ch;
        if (!xgui::text::decodeUtf8(sample, len, pos, &ch)) {
            break;
        }
        ++total;
        if (xgui::text::faceCoversCodepoint(handle, ch.codepoint)) {
            ++covered;
        }
        pos += ch.length;
    }
    if (total == 0u) {
        return 0.0f;
    }
    return static_cast<float>(covered) / static_cast<float>(total);
}

/// 收集库内**全部** face 句柄（库内位图字体 + 宿主注入字体）。
///
/// 说明：两类 face **分池存放**（注入源不是系统视图 ⇒ 扫描逻辑不误伤），
/// 但对外是**同一个字体池**（匹配/回退链/族列举一视同仁）。
int32_t collectFaces(const XgFontDb* db, XgHandle* out, int32_t capacity) {
    int32_t count = 0;
    for (int32_t i = 0; i < db->faceCount && count < capacity; ++i) {
        out[count] = db->faces[i];
        ++count;
    }
    for (int32_t i = 0; i < db->injectedCount && count < capacity; ++i) {
        out[count] = db->injectedFaces[i];
        ++count;
    }
    return count;
}

}  // namespace

XgStatus XgFontDb_Open(XgFontDb** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Alloc(sizeof(XgFontDb), &mem));
    XgFontDb* db = static_cast<XgFontDb*>(mem);
    memset(db, 0, sizeof(*db));
    db->owner = XgThread_Current();
    db->generation = 1u;

    /* ① 内建兜底字体：与宿主字体走**同一个解析器**。 */
    std::vector<uint8_t> blob;
    const XgStatus built = xgui::text::buildBuiltinFontBlob(&blob);
    if (built != XG_OK) {
        XgMem_Free(mem);
        return built;
    }
    xgui::text::FontFace builtin;
    builtin.sourceHash = xgui::text::hashBytes(blob.data(), blob.size());
    const XgStatus parsed = xgui::text::parseFontBlob(blob.data(), blob.size(), &builtin);
    if (parsed != XG_OK) {
        XgMem_Free(mem);
        return parsed;
    }
    const XgStatus reg = registerFace(db, &builtin);
    if (reg != XG_OK) {
        XgMem_Free(mem);
        return reg;
    }

    /* ② 宿主提供的字体来源：单个来源解析失败**不整体失败**（记诊断、跳过）。 */
    const std::vector<std::vector<uint8_t>>& sources = xgui::text::fontRegistry().sources();
    for (const std::vector<uint8_t>& src : sources) {
        xgui::text::FontFace face;
        face.sourceHash = xgui::text::hashBytes(src.data(), src.size());
        const XgStatus st = xgui::text::parseFontBlob(src.data(), src.size(), &face);
        if (st != XG_OK) {
            (void)XgDiag_Emit(XG_DIAG_WARN, st, "fontdb: font source rejected (parse failed)",
                               __FILE__, __LINE__);
            continue;
        }
        if (registerFace(db, &face) != XG_OK) {
            break;
        }
    }
    *out = db;
    return XG_OK;
}

void XgFontDb_Close(XgFontDb* db) {
    if (db == nullptr) {
        return;
    }
    for (int32_t i = 0; i < db->faceCount; ++i) {
        xgui::text::fontRegistry().invalidate(db->faces[i]);
    }
    db->faceCount = 0;
    /* 宿主注入的字体随库关闭一并失效（它们由本库持有 ⇒ 宿主不能再用）。 */
    for (int32_t i = 0; i < db->injectedCount; ++i) {
        xgui::text::injectedFonts().invalidate(db->injectedFaces[i]);
    }
    db->injectedCount = 0;
    XgMem_Free(db);
}

XgStatus XgFontDb_Scan(XgFontDb* db, uint32_t* outGeneration) {
    if (db == nullptr || outGeneration == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkAffinity(db));

    /* 重扫：内容未变的来源**保留原 face 句柄**（否则热插拔会让界面上的
       字体句柄全部悬空），内容变化的来源换新 face 并让旧句柄失效。 */
    const int32_t originalCount = db->faceCount;
    /* ⚠ 三个暂存数组**整体零初始化**（2026-10-22 修，未初始化读 ⇒ 潜在 UB）：
     *
     *   **现象**：编译器在 **-O2/-O3 + UBSan** 下无法证明"读到的下标一定已被
     *   写过"（下标与 keptCount/addedCount/staleCount 的关联在跨内联后不可追踪）
     *   ⇒ 报 `-Werror=maybe-uninitialized`（`kept[0] may be used uninitialized`，
     *   指向下面的 `db->faces[db->faceCount] = kept[i];`）⇒ **挡住 UBSan 全仓构建**。
     *   （常规构型与 ASan 构型不报 ⇒ 这是"只在 UBSan 内联优化下才暴露"的一处。）
     *
     *   **修法（真修，不降级）**：数组**整体零初始化** ⇒ "最坏情况读到的是**空句柄
     *   XG_HANDLE_NULL**"而不是**未定内存** ⇒ 未初始化读被消除。
     *
     *   **语义不变**：已赋值区 `[0, count)` 的行为与修前**完全一致**（每个下标都是
     *   "先写后计数"，写入内容逐字节相同）；零值只可能出现在"计数与写入不一致"的
     *   病态路径上，而那条路径本就不该被读到。 */
    XgHandle kept[kMaxDbFaces] = {};
    int32_t keptCount = 0;
    XgHandle added[kMaxDbFaces] = {};
    int32_t addedCount = 0;
    XgHandle stale[kMaxDbFaces] = {};
    int32_t staleCount = 0;

    /* 在**原有** face 中按内容哈希查找（新增的不参与查找，避免自匹配）。 */
    const auto findByHash = [&](uint32_t hash) -> XgHandle {
        for (int32_t i = 0; i < originalCount; ++i) {
            xgui::text::FontFace* face = xgui::text::fontRegistry().resolve(db->faces[i]);
            if (face != nullptr && face->sourceHash == hash) {
                return db->faces[i];
            }
        }
        return XG_HANDLE_NULL;
    };

    std::vector<uint8_t> blob;
    if (xgui::text::buildBuiltinFontBlob(&blob) == XG_OK) {
        const uint32_t hash = xgui::text::hashBytes(blob.data(), blob.size());
        const XgHandle existing = findByHash(hash);
        if (existing != XG_HANDLE_NULL) {
            kept[keptCount] = existing;
            ++keptCount;
        } else {
            xgui::text::FontFace face;
            face.sourceHash = hash;
            if (xgui::text::parseFontBlob(blob.data(), blob.size(), &face) == XG_OK) {
                XgHandle handle = XG_HANDLE_NULL;
                if (createFace(db, &face, &handle) == XG_OK) {
                    added[addedCount] = handle;
                    ++addedCount;
                }
            }
        }
    }

    const std::vector<std::vector<uint8_t>>& sources = xgui::text::fontRegistry().sources();
    for (const std::vector<uint8_t>& src : sources) {
        const uint32_t hash = xgui::text::hashBytes(src.data(), src.size());
        if (findByHash(hash) != XG_HANDLE_NULL) {
            continue;
        }
        xgui::text::FontFace face;
        face.sourceHash = hash;
        if (xgui::text::parseFontBlob(src.data(), src.size(), &face) != XG_OK) {
            continue;
        }
        XgHandle handle = XG_HANDLE_NULL;
        if (createFace(db, &face, &handle) != XG_OK) {
            break;
        }
        added[addedCount] = handle;
        ++addedCount;
    }

    /* 未被复用的旧 face ⇒ 失效（世代号递增 ⇒ 旧句柄必然失配）。 */
    for (int32_t i = 0; i < originalCount; ++i) {
        bool keep = false;
        for (int32_t k = 0; k < keptCount; ++k) {
            if (kept[k] == db->faces[i]) {
                keep = true;
                break;
            }
        }
        if (!keep) {
            stale[staleCount] = db->faces[i];
            ++staleCount;
        }
    }
    for (int32_t i = 0; i < staleCount; ++i) {
        xgui::text::fontRegistry().invalidate(stale[i]);
    }

    /* 重建 face 列表（保留者在前 ⇒ 匹配结果确定）。 */
    db->faceCount = 0;
    for (int32_t i = 0; i < keptCount; ++i) {
        db->faces[db->faceCount] = kept[i];
        ++db->faceCount;
    }
    for (int32_t i = 0; i < addedCount; ++i) {
        db->faces[db->faceCount] = added[i];
        ++db->faceCount;
    }
    ++db->generation;
    *outGeneration = db->generation;
    return XG_OK;
}

XgStatus XgFontDb_Match(XgFontDb* db, const XgFontDesc* desc, XgHandle* outFont) {
    if (db == nullptr || desc == nullptr || outFont == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->sizePx <= 0.0f) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkAffinity(db));

    const char* want = (desc->family != nullptr) ? desc->family : "";
    XgHandle all[kMaxDbFaces + kMaxDbInjected];
    const int32_t faceTotal = collectFaces(db, all, static_cast<int32_t>(sizeof(all) / sizeof(all[0])));
    int32_t bestIndex = -1;
    int32_t bestScore = 0;
    for (int32_t i = 0; i < faceTotal; ++i) {
        xgui::text::FaceView view;
        if (!xgui::text::describeFace(all[i], &view)) {
            continue;  /* 句柄已失效 ⇒ 不是候选 */
        }
        int32_t score = 0;
        if (familyEquals(view.family, want)) {
            score = 1000;
        } else if (familyAlias(view.family, want) || familyAliasOf(want, view.family)) {
            score = 800;
        } else {
            continue;  /* 家族不匹配 ⇒ 不是候选 */
        }
        if (view.style == desc->style) {
            score += 100;
        } else {
            score -= 50;  /* 降级候选（可合成斜体） */
        }
        const int32_t weightDelta = static_cast<int32_t>(desc->weight) -
                                    static_cast<int32_t>(view.weight);
        if (weightDelta == 0) {
            score += 50;
        } else {
            score -= (weightDelta < 0 ? -weightDelta : weightDelta) / 100;
        }
        const int32_t stretchDelta = static_cast<int32_t>(desc->stretch) -
                                     static_cast<int32_t>(view.stretch);
        if (stretchDelta == 0) {
            score += 20;
        } else {
            score -= (stretchDelta < 0 ? -stretchDelta : stretchDelta) / 25;
        }
        if (bestIndex < 0 || score > bestScore) {
            bestIndex = i;
            bestScore = score;
        }
    }
    if (bestIndex < 0) {
        return XG_TEXT_NO_FONT;
    }
    const XgHandle matched = all[bestIndex];
    /* 字体本身不携带字号，但**整形输出以逻辑像素给出** ⇒ face 绑定本次
       描述的字号，供整形阶段换算推进量（见 FontStore.h 的 sizePx 说明）。 */
    xgui::text::InjectedFont* injected = xgui::text::injectedFonts().resolve(matched);
    if (injected != nullptr) {
        injected->sizePx = desc->sizePx;
    } else {
        xgui::text::FontFace* face = xgui::text::fontRegistry().resolve(matched);
        if (face == nullptr) {
            return XG_TEXT_NO_FONT;
        }
        face->sizePx = desc->sizePx;
    }
    *outFont = matched;
    return XG_OK;
}

XgStatus XgFontDb_BuildFallbackChain(XgFontDb* db, uint32_t localeHash,
                                      const XgFontDesc* desc, XgArena* arena,
                                      XgFontFallbackChain* out) {
    if (db == nullptr || desc == nullptr || arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->sizePx <= 0.0f) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkAffinity(db));

    /* ── 收集候选 ─────────────────────────────────────────────────────────── */
    XgHandle all[kMaxDbFaces + kMaxDbInjected];
    const int32_t allCount =
        collectFaces(db, all, static_cast<int32_t>(sizeof(all) / sizeof(all[0])));
    XgHandle fonts[kMaxDbFaces * 2];
    uint32_t chainOffsets[16];
    uint8_t chainCounts[16];
    uint8_t chainScripts[16];
    int32_t fontCount = 0;
    int32_t chainCount = 0;

    /* 链 0：首选 + 通用兜底（覆盖全 ASCII 者）。 */
    XgHandle preferred = XG_HANDLE_NULL;
    XgStatus matchStatus = XgFontDb_Match(db, desc, &preferred);
    if (matchStatus != XG_OK && matchStatus != XG_TEXT_NO_FONT) {
        return matchStatus;
    }
    if (matchStatus == XG_OK) {
        fonts[fontCount] = preferred;
        ++fontCount;
    }
    for (int32_t i = 0; i < allCount && fontCount < kMaxDbFaces; ++i) {
        if (all[i] == preferred) {
            continue;
        }
        if (scriptCoverage(all[i], kAsciiSample) < XG_FONT_COVERAGE_MIN) {
            continue;
        }
        fonts[fontCount] = all[i];
        ++fontCount;
    }
    chainOffsets[chainCount] = 0u;
    const int32_t chain0Count = (fontCount > static_cast<int32_t>(kChainMax))
                                    ? static_cast<int32_t>(kChainMax)
                                    : fontCount;
    chainCounts[chainCount] = static_cast<uint8_t>(chain0Count);
    chainScripts[chainCount] = 0u;  /* COMMON */
    ++chainCount;
    if (fontCount > static_cast<int32_t>(kChainMax)) {
        fontCount = static_cast<int32_t>(kChainMax);  /* 链 0 的候选上限 */
    }

    /* 脚本链：按覆盖率降序、同覆盖率按注册顺序（确定性）。 */
    for (const ScriptSample& sample : kScriptSamples) {
        if (chainCount >= 16) {
            break;
        }
        XgHandle candidates[kMaxDbFaces + kMaxDbInjected];
        float scores[kMaxDbFaces + kMaxDbInjected];
        int32_t candidateCount = 0;
        for (int32_t i = 0; i < allCount; ++i) {
            const float coverage = scriptCoverage(all[i], sample.sample);
            if (coverage <= 0.0f) {
                continue;
            }
            candidates[candidateCount] = all[i];
            scores[candidateCount] = coverage;
            ++candidateCount;
        }
        if (candidateCount == 0) {
            continue;  /* 该脚本无覆盖者 ⇒ 不产出空链 */
        }
        for (int32_t i = 1; i < candidateCount; ++i) {
            XgHandle h = candidates[i];
            float s = scores[i];
            int32_t j = i - 1;
            while (j >= 0 && scores[j] < s) {
                candidates[j + 1] = candidates[j];
                scores[j + 1] = scores[j];
                --j;
            }
            candidates[j + 1] = h;
            scores[j + 1] = s;
        }
        chainOffsets[chainCount] = static_cast<uint32_t>(fontCount);
        const int32_t take = (candidateCount < static_cast<int32_t>(kChainMax))
                                 ? candidateCount
                                 : static_cast<int32_t>(kChainMax);
        for (int32_t i = 0; i < take; ++i) {
            fonts[fontCount] = candidates[i];
            ++fontCount;
        }
        chainCounts[chainCount] = static_cast<uint8_t>(take);
        chainScripts[chainCount] = sample.script;
        ++chainCount;
    }

    /* ── 写入 Arena ───────────────────────────────────────────────────────── */
    void* fontMem = nullptr;
    void* offsetMem = nullptr;
    void* countMem = nullptr;
    void* scriptMem = nullptr;
    const size_t fontBytes = static_cast<size_t>(fontCount) * sizeof(XgHandle);
    XG_PROPAGATE(XgArena_Alloc(arena, fontBytes, &fontMem));
    XG_PROPAGATE(XgArena_Alloc(arena, static_cast<size_t>(chainCount) * sizeof(uint32_t),
                               &offsetMem));
    XG_PROPAGATE(XgArena_Alloc(arena, static_cast<size_t>(chainCount) * sizeof(uint8_t),
                               &countMem));
    XG_PROPAGATE(XgArena_Alloc(arena, static_cast<size_t>(chainCount) * sizeof(uint8_t),
                               &scriptMem));
    XgHandle* fontArray = static_cast<XgHandle*>(fontMem);
    for (int32_t i = 0; i < fontCount; ++i) {
        fontArray[i] = fonts[i];
    }
    uint32_t* offsetArray = static_cast<uint32_t*>(offsetMem);
    for (int32_t i = 0; i < chainCount; ++i) {
        offsetArray[i] = chainOffsets[i];
    }
    uint8_t* countArray = static_cast<uint8_t*>(countMem);
    for (int32_t i = 0; i < chainCount; ++i) {
        countArray[i] = chainCounts[i];
    }
    uint8_t* scriptArray = static_cast<uint8_t*>(scriptMem);
    for (int32_t i = 0; i < chainCount; ++i) {
        scriptArray[i] = chainScripts[i];
    }

    out->generation = db->generation;
    out->chainCount = static_cast<uint32_t>(chainCount);
    out->localeHash = localeHash;
    out->fontCount = static_cast<uint32_t>(fontCount);
    out->fonts = fontArray;
    out->chainOffsets = offsetArray;
    out->chainCounts = countArray;
    out->chainScripts = scriptArray;
    return XG_OK;
}

XgStatus XgFontDb_AskFamily(XgFontDb* db, const char* family, XgHandle* outFonts,
                             int32_t capacity, int32_t* outCount) {
    if (db == nullptr || family == nullptr || outFonts == nullptr || outCount == nullptr) {
        return XG_BAD_PARAM;
    }
    if (capacity < 0) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkAffinity(db));

    int32_t count = 0;
    XgHandle all[kMaxDbFaces + kMaxDbInjected];
    const int32_t allCount =
        collectFaces(db, all, static_cast<int32_t>(sizeof(all) / sizeof(all[0])));
    for (int32_t i = 0; i < allCount; ++i) {
        xgui::text::FaceView view;
        if (!xgui::text::describeFace(all[i], &view)) {
            continue;
        }
        if (!familyEquals(view.family, family)) {
            continue;
        }
        if (count < capacity) {
            outFonts[count] = all[i];
        }
        ++count;
    }
    if (count > capacity) {
        *outCount = count;  /* 容量不足：写入需求数，内容不可依赖 */
        return XG_OVERFLOW;
    }
    *outCount = count;
    return XG_OK;
}

XgStatus XgFontDb_AddSource(XgFontDb* db, const uint8_t* bytes, size_t size) {
    if (db == nullptr || bytes == nullptr) {
        return XG_BAD_PARAM;
    }
    if (size == 0u) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkAffinity(db));
    /* ⚠ **字节限额必须先于任何"按 size 读字节"的动作**（12 篇 §2.2）：
     *   紧跟着的一步是 `hashBytes(bytes, size)` ⇒ 它**逐字节读满 size** ⇒
     *   若限额闸门放在它之后，宿主传一个"声明 size 很大、实际缓冲很小"的
     *   指针 ⇒ **越界读 32 MiB**（12 篇 §3「不信任长度字段」）⇒ 限额形同虚设。
     *   ⇒ 闸门前置到**本函数的第一处字节读取之前**。
     *   ⚠ 闸门排在"注入源数量上限"**之前**：否则"同一份超限字节"会因库的
     *     满/不满而返回**不同的码**（TOO_LONG vs FONT_LIMIT）⇒ 违反
     *     01 篇 §6「同一类失败必须是同一个码」⇒ 参数域判据只依赖入参。 */
    if (size > XG_FONT_MAX_FILE_BYTES) {
        xgui::text::FontEngineError err;
        err.kind = XG_TEXT_ERROR_LIMIT_EXCEEDED;
        err.byteOffset = 0;
        xgui::text::recordOpenFailure(err);
        return XG_TEXT_FONT_LIMIT;
    }
    if (db->injectedCount >= kMaxDbInjected) {
        return XG_TEXT_TOO_LONG;  /* 注入源数量上限（不是解析限额） */
    }

    /* 先按内容哈希去重：同一份字节重复注入**不产生重复 face**。 */
    const uint32_t hash = xgui::text::hashBytes(bytes, size);
    for (int32_t i = 0; i < db->injectedCount; ++i) {
        if (db->injectedHashes[i] == hash) {
            return XG_OK;  /* 已注入 ⇒ 幂等 */
        }
    }

    xgui::text::FontEngineError err;
    XgHandle handle = XG_HANDLE_NULL;
    const XgStatus st = xgui::text::injectedFonts().open(bytes, size, &handle, &err);
    if (st != XG_OK) {
        /* 失败**不改库状态**（不写出参）；细节另辟通道。 */
        xgui::text::recordOpenFailure(err);
        return st;
    }
    db->injectedFaces[db->injectedCount] = handle;
    db->injectedHashes[db->injectedCount] = hash;
    /* 标记为「**由字体库持有**」⇒ 宿主不得单独 `XgFont_Close` 它
       （公共头承诺：由字体库管理的字体返回 `XG_UNSUPPORTED`）。 */
    xgui::text::injectedFonts().markDbOwned(handle);
    ++db->injectedCount;
    ++db->generation;  /* 代次递增 ⇒ 回退链缓存整体失效 */
    return XG_OK;
}

XgStatus XgFontDb_AddSourcePath(XgFontDb* db, const char* path) {
    if (db == nullptr || path == nullptr || path[0] == '\0') {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkAffinity(db));
    /* 能力位 `XG_FONT_CAP_PATH` 恒为 0 ⇒ 本路径**当前不可用**（MILD 级）。
       内核最小权限、不做文件系统 IO（01 篇 §8）：宿主读出字节后调用
       `XgFontDb_AddSource`。 */
    return XG_UNSUPPORTED;
}
