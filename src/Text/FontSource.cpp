/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FontSource.cpp
 *  模块:   text（L3 文本与字体） / fontsource（注入字体表与轮廓转换）
 *  职责:   宿主注入字体的解析与登记、跨字体实现的 face 视图、轮廓转 L2 路径
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **限额先于分配**：字节数上限在**拷贝字节之前**检查（12 篇 §2.2）——
 *      "先按声明尺寸分配再检查"已经是攻击成果。
 *
 *      **失败一律拒绝，不截断**：坏字节、坏表、坏字形都返回错误码 + 字节偏移，
 *      绝不"尽力而为地截断"（12 篇 §3「拒绝而非截断」）。
 *
 *      **轮廓转路径的坐标边界**：L2 路径用 SDF16.16 定点存储 ⇒ 坐标必须落在
 *      ±32767（字体单位）内；越界**报错**而不是钳位（钳位会产出"看似合法但
 *      内容错误"的字形）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、draw/path、text/font、
 *          text/internal/fontsource、text/internal/fontengine、
 *          text/internal/fontstore
 *  导出:   XgFont_AskCapabilities、XgFont_OpenMemory、XgFont_OpenPath、
 *          XgFont_Close、XgFont_AskOutline
 *  不变量: 注入表槽位 >= kInjectedSlotBase；登记后的字节区**不再改动**；
 *          失败时不写调用方的出参
 *  线程:   ctx-confined（注入表由创建线程独占访问）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 6 议题一：宿主注入字体源）
 *      2026-10-23  rev2  注释级订正：「内核不执行文件系统 IO」的出处由
 *                      「12 篇 §7」（实为「隐私」章）改为 **01 篇 §8**（最小权限）。
 *      2026-10-23  rev3  ① 「最近一次打开失败」的记录槽改为**线程局部**
 *                      （进程级单槽 ⇒ 别的线程后来的失败会**覆盖**本线程的
 *                      记录 ⇒ 公共面「当前线程最近一次失败」的承诺落空）；
 *                      ② 注入字体新增「**由字体库持有**」标记 ⇒ `XgFont_Close`
 *                      对 `XgFontDb_AddSource` 注入的字体返回 `XG_UNSUPPORTED`
 *                      （公共头已承诺；否则宿主单独关闭会让字体从库里静默消失）。
 *      2026-10-23  rev4  **槽位复用必须清掉「库持有」标记**（rev3 引入的回归）：
 *                      复用槽位时若不重置 `dbOwned`，复用出来的**宿主注入**
 *                      字体会被误判成"库持有"⇒ `XgFont_Close` 恒返回
 *                      `XG_UNSUPPORTED` ⇒ 该字体**谁都关不掉**（字体泄漏）。
 *      2026-10-25  rev5  **彩色字体查询需要 face 视图**：新增 `resolveFontAny`
 *                      （注入表优先、库表兜底的**统一解析入口**）⇒ 彩色查询
 *                      （`XgFont_AskColorSource` / `XgGlyph_AskColor*`）与既有
 *                      查询面共用同一条解析路径，不再各写一份。
 *============================================================================*/
#include "Text/Internal/FontSource.h"

#include <string.h>

#include <string>
#include <vector>

#include "XGUI/Core/Thread.h"
#include "XGUI/Text/Font.h"

namespace xgui {
namespace text {
namespace {

/// L2 路径定点（SDF16.16）可表示的最大坐标（字体单位）。
/// ⚠ 32768 × 65536 = 2^31 ⇒ 越界 ⇒ 溢出 ⇒ 必须**报错**而不是钳位。
constexpr int32_t kMaxOutlineCoord = 32767;

/// 填引擎错误记录（表名**内联**在记录里 ⇒ 拷贝后不悬垂）。
void fillEngineError(FontEngineError* out, uint32_t kind, int32_t byteOffset) {
    if (out == nullptr) {
        return;
    }
    out->kind = kind;
    out->byteOffset = byteOffset;
    out->codepoint = -1;
    out->unsupported = false;
    out->tableTag[0] = '\0';
}

/// 把引擎错误映射为公共错误码。
/// @param[in]  err 引擎错误记录。
/// @return XG_TEXT_FONT_LIMIT / XG_TEXT_FONT_UNSUPPORTED / XG_TEXT_FONT_PARSE。
XgStatus mapEngineError(const FontEngineError& err) {
    if (err.kind == XG_TEXT_ERROR_LIMIT_EXCEEDED) {
        return XG_TEXT_FONT_LIMIT;
    }
    if (err.unsupported) {
        return XG_TEXT_FONT_UNSUPPORTED;
    }
    return XG_TEXT_FONT_PARSE;
}

/// 轮廓点是否落在可表示范围内。
bool coordInRange(int32_t value) {
    return value >= -kMaxOutlineCoord && value <= kMaxOutlineCoord;
}

/// 两个轮廓点的中点（隐含的曲线上点；字体单位）。
OutlinePoint midpointOf(const OutlinePoint& a, const OutlinePoint& b) {
    OutlinePoint mid;
    mid.x = a.x + (b.x - a.x) / 2;
    mid.y = a.y + (b.y - a.y) / 2;
    mid.onCurve = true;
    return mid;
}

/// 把一条轮廓（TrueType 二次 B 样条）追加为路径子路径。
///
/// 说明：TrueType 轮廓里 `onCurve == false` 的点是**控制点**；两个控制点之间
/// 隐含一个曲线上点（中点）⇒ 转换时补出该中点（06 篇 §2.4 的复合字形展开
/// 已在引擎侧完成，这里只做"点列 ⇒ 路径段"）。
XgStatus appendContour(XgPath* path, const std::vector<OutlinePoint>& points,
                        uint32_t firstPoint, uint32_t pointCount) {
    if (pointCount == 0u) {
        return XG_OK;
    }
    std::vector<OutlinePoint> ring;
    ring.reserve(pointCount);
    for (uint32_t i = 0; i < pointCount; ++i) {
        ring.push_back(points[firstPoint + i]);
    }
    const uint32_t last = pointCount - 1u;

    /* 起点：优先取曲线上点；首尾都是控制点时取首尾中点（隐含起点）。 */
    uint32_t startIndex = 0u;
    uint32_t stepCount = last;
    OutlinePoint start;
    if (ring[0].onCurve) {
        startIndex = 0u;
        stepCount = last;
        start = ring[0];
    } else if (ring[last].onCurve) {
        startIndex = last;
        stepCount = last;
        start = ring[last];
    } else {
        startIndex = last;
        stepCount = pointCount;
        start = midpointOf(ring[last], ring[0]);
    }

    XgStatus st = XgPath_MoveTo(path, static_cast<float>(start.x),
                                 static_cast<float>(start.y));
    if (st != XG_OK) {
        return st;
    }

    bool haveOff = false;
    OutlinePoint off;
    for (uint32_t k = 1u; k <= stepCount; ++k) {
        const OutlinePoint& p = ring[(startIndex + k) % pointCount];
        if (p.onCurve) {
            if (haveOff) {
                st = XgPath_QuadTo(path, static_cast<float>(off.x), static_cast<float>(off.y),
                                   static_cast<float>(p.x), static_cast<float>(p.y));
                haveOff = false;
            } else {
                st = XgPath_LineTo(path, static_cast<float>(p.x), static_cast<float>(p.y));
            }
        } else {
            if (haveOff) {
                const OutlinePoint mid = midpointOf(off, p);
                st = XgPath_QuadTo(path, static_cast<float>(off.x), static_cast<float>(off.y),
                                   static_cast<float>(mid.x), static_cast<float>(mid.y));
            }
            off = p;
            haveOff = true;
        }
        if (st != XG_OK) {
            return st;
        }
    }

    /* 收尾：末尾若是控制点 ⇒ 二次曲线接回起点；否则由 Close 补隐式直线。 */
    if (haveOff) {
        st = XgPath_QuadTo(path, static_cast<float>(off.x), static_cast<float>(off.y),
                           static_cast<float>(start.x), static_cast<float>(start.y));
        if (st != XG_OK) {
            return st;
        }
    }
    return XgPath_Close(path);
}

}  // namespace

XgStatus InjectedFontTable::open(const uint8_t* bytes, size_t size, XgHandle* outHandle,
                                 FontEngineError* outErr) {
    if (bytes == nullptr || outHandle == nullptr) {
        fillEngineError(outErr, XG_TEXT_ERROR_BAD_HEADER, 0);
        return XG_BAD_PARAM;
    }
    if (size == 0u) {
        fillEngineError(outErr, XG_TEXT_ERROR_BAD_HEADER, 0);
        return XG_BAD_PARAM;
    }
    /* 限额**先于分配**（12 篇 §2.2）：超限字节根本不拷贝。 */
    if (size > XG_FONT_MAX_FILE_BYTES) {
        fillEngineError(outErr, XG_TEXT_ERROR_LIMIT_EXCEEDED, 0);
        return XG_TEXT_FONT_LIMIT;
    }

    /* 字节**拷贝持有**（宿主可立即释放）；deque ⇒ 地址稳定 ⇒ face 的借用有效。 */
    byteStore_.emplace_back(bytes, bytes + size);
    std::vector<uint8_t>& stored = byteStore_.back();

    TrueTypeFace probe;
    FontEngineError err;
    const XgStatus parsed = probe.open(stored.data(), stored.size(), &err);
    if (parsed != XG_OK) {
        byteStore_.pop_back();  /* 回滚：不留半写状态 */
        if (outErr != nullptr) {
            *outErr = err;  /* 表名内联在记录里 ⇒ 拷贝后不悬垂 */
        }
        return mapEngineError(err);
    }

    /* 槽位分配：优先复用已失效的槽位（世代号已递增 ⇒ 旧句柄必然失配）。
       ⚠ 复用时**必须写回 `fonts_[slot]`**（不是新元素）——否则句柄里的槽位号
       会指向那个**旧的失效条目**⇒ 新字体一出生就是"悬空"的。 */
    uint32_t slot = 0u;
    if (!freeSlots_.empty()) {
        slot = freeSlots_.back();
        freeSlots_.pop_back();
    } else {
        slot = static_cast<uint32_t>(fonts_.size());
        fonts_.emplace_back();
        gens_.push_back(1u);
    }
    InjectedFont& font = fonts_[slot];
    font.face = probe;  /* 拷贝：face 借用 stored 的字节（地址稳定） */
    font.owner = XgThread_Current();
    font.alive = true;
    /* ⚠ **槽位复用必须清掉「库持有」标记**：本槽位上一个字体可能是
     *   `XgFontDb_AddSource` 注入的（`dbOwned == true`）⇒ 若不重置，
     *   复用出来的**宿主注入**字体会被误判成"库持有"⇒ `XgFont_Close`
     *   返回 `XG_UNSUPPORTED` ⇒ **谁都关不掉它**（字体泄漏）。 */
    font.dbOwned = false;
    font.sourceHash = hashBytes(stored.data(), stored.size());
    font.gen = gens_[slot];
    font.handle = XgHandle_Make(kInjectedSlotBase + slot, font.gen, kFontPartition);
    *outHandle = font.handle;
    return XG_OK;
}

InjectedFont* InjectedFontTable::resolve(XgHandle handle) {
    if (XgHandle_IsNull(handle) || XgHandle_AskPartition(handle) != kFontPartition) {
        return nullptr;
    }
    const uint32_t slot = XgHandle_AskSlot(handle);
    if (slot < kInjectedSlotBase) {
        return nullptr;  /* 库内字体（槽位段在前段）⇒ 不是注入字体 */
    }
    const uint32_t index = slot - kInjectedSlotBase;
    if (index >= fonts_.size()) {
        return nullptr;
    }
    if (gens_[index] != XgHandle_AskGen(handle)) {
        return nullptr;  /* 世代号失配 ⇒ 旧句柄（ABA 防护） */
    }
    if (!fonts_[index].alive) {
        return nullptr;
    }
    return &fonts_[index];
}

void InjectedFontTable::invalidate(XgHandle handle) {
    InjectedFont* font = resolve(handle);
    if (font == nullptr) {
        return;
    }
    font->alive = false;
    const uint32_t index = XgHandle_AskSlot(handle) - kInjectedSlotBase;
    if (gens_[index] < 255u) {
        ++gens_[index];  /* 槽位复用时世代号递增 ⇒ 旧句柄必然失配 */
        freeSlots_.push_back(index);
    }
    /* 世代号耗尽的槽位不再复用（与 FontStore 同策略）：回绕会让旧句柄复活。 */
}

void InjectedFontTable::markDbOwned(XgHandle handle) {
    InjectedFont* font = resolve(handle);
    if (font == nullptr) {
        return;  /* 幂等：未命中就不做事 */
    }
    font->dbOwned = true;
}

InjectedFontTable& injectedFonts() {
    static InjectedFontTable table;  /* 函数内 static：按句柄索引的对象状态 */
    return table;
}

LastOpenError& lastOpenError() {
    /* ⚠ **必须是线程局部**：公共面承诺"记录的是**当前线程**最近一次失败的
     *   打开/注入尝试；本线程没有失败记录时 `kind` 为 `XG_TEXT_ERROR_NONE`"
     *   ⇒ 进程级单槽会让**别的线程后来的失败覆盖掉本线程的记录** ⇒ 本线程
     *   再查就得到"无失败记录" ⇒ 承诺落空（12 篇 §3「失败可定位」）。
     *   ⇒ 每线程一份（`LastOpenError` 是平凡可析构类型 ⇒ 无 TLS 析构期问题）。 */
    static thread_local LastOpenError slot;
    return slot;
}

void recordOpenFailure(const FontEngineError& err) {
    LastOpenError& slot = lastOpenError();
    slot.owner = XgThread_Current();
    slot.kind = err.kind;
    slot.byteOffset = err.byteOffset;
    slot.codepoint = err.codepoint;
    slot.tableTag[0] = '\0';
    for (int32_t i = 0; i < 4 && err.tableTag[i] != '\0'; ++i) {
        slot.tableTag[i] = err.tableTag[i];
    }
    slot.tableTag[4] = '\0';
}

XgStatus resolveFontAny(XgHandle font, InjectedFont** outInjected, FontFace** outFace) {
    if (outInjected != nullptr) {
        *outInjected = nullptr;
    }
    if (outFace != nullptr) {
        *outFace = nullptr;
    }
    InjectedFont* injected = injectedFonts().resolve(font);
    if (injected != nullptr) {
        if (XgThread_Current() != injected->owner) {
            return XG_WRONG_THREAD;  /* 字体对象绑定创建线程 */
        }
        if (outInjected != nullptr) {
            *outInjected = injected;
        }
        return XG_OK;
    }
    if (outFace == nullptr) {
        /* 调用方**只**关心注入字体 ⇒ 库内字体路径不产出 face，但仍要判
           悬空与线程亲和（否则一个已关闭的句柄会被当成"库内字体"）。 */
        FontFace* face = fontRegistry().resolve(font);
        if (face == nullptr) {
            return XG_STALE_HANDLE;
        }
        if (XgThread_Current() != face->owner) {
            return XG_WRONG_THREAD;
        }
        return XG_OK;
    }
    return resolveFontFace(font, outFace);
}

bool describeFace(XgHandle handle, FaceView* out) {
    if (out == nullptr) {
        return false;
    }
    InjectedFont* injected = injectedFonts().resolve(handle);
    if (injected != nullptr) {
        out->family = injected->face.familyName().c_str();
        out->style = (injected->face.italicAngle() != 0.0)
                         ? XG_FONT_STYLE_ITALIC
                         : XG_FONT_STYLE_NORMAL;
        out->weight = weightFromClass(injected->face.weightClass());
        out->stretch = XG_FONT_STRETCH_NORMAL;
        return true;
    }
    FontFace* face = fontRegistry().resolve(handle);
    if (face == nullptr) {
        return false;
    }
    out->family = face->family.c_str();
    out->style = face->style;
    out->weight = face->weight;
    out->stretch = face->stretch;
    return true;
}

XgFontWeight weightFromClass(uint32_t weightClass) {
    uint32_t value = weightClass;
    if (value < 100u) {
        value = 100u;
    }
    if (value > 900u) {
        value = 900u;
    }
    value = ((value + 50u) / 100u) * 100u;
    return static_cast<XgFontWeight>(value);
}

bool faceCoversCodepoint(XgHandle handle, uint32_t codepoint) {
    InjectedFont* injected = injectedFonts().resolve(handle);
    if (injected != nullptr) {
        uint32_t glyphId = 0u;
        return injected->face.glyphForCodepoint(codepoint, &glyphId);
    }
    FontFace* face = fontRegistry().resolve(handle);
    if (face == nullptr) {
        return false;
    }
    return findGlyph(face, codepoint) != nullptr;
}

XgStatus outlineToPath(TrueTypeFace* face, uint32_t glyphId, XgArena* arena, XgPath** out) {
    if (face == nullptr || arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    GlyphOutline outline;
    FontEngineError err;
    const XgStatus st = face->outlineOf(glyphId, &outline, &err);
    if (st != XG_OK) {
        if (st == XG_RANGE) {
            return XG_RANGE;
        }
        return (err.kind == XG_TEXT_ERROR_LIMIT_EXCEEDED) ? XG_TEXT_FONT_LIMIT
                                                          : XG_TEXT_FONT_PARSE;
    }

    /* 坐标范围**在建路径之前**查完 ⇒ 越界不留半成品路径。 */
    for (const OutlinePoint& p : outline.points) {
        if (!coordInRange(p.x) || !coordInRange(p.y)) {
            return XG_TEXT_FONT_LIMIT;
        }
    }

    XgPath* path = nullptr;
    XgStatus pst = XgPath_Create(arena, &path);
    if (pst != XG_OK) {
        return pst;
    }
    for (const OutlineContour& contour : outline.contours) {
        pst = appendContour(path, outline.points, contour.firstPoint, contour.pointCount);
        if (pst != XG_OK) {
            return pst;
        }
    }
    *out = path;
    return XG_OK;
}

}  // namespace text
}  // namespace xgui

/* ── 公共导出（Font.h） ─────────────────────────────────────────────────── */

XgStatus XgFont_AskCapabilities(uint32_t* outCaps) {
    if (outCaps == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 路径来源**不可用**：内核最小权限、不做文件系统 IO（01 篇 §8）。 */
    *outCaps = XG_FONT_CAP_MEMORY | XG_FONT_CAP_TRUETYPE | XG_FONT_CAP_OUTLINE |
               XG_FONT_CAP_DB_SOURCE;
    return XG_OK;
}

XgStatus XgFont_OpenMemory(const uint8_t* bytes, size_t size, XgFont* outFont) {
    if (outFont == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::FontEngineError err;
    XgHandle handle = XG_HANDLE_NULL;
    const XgStatus st = xgui::text::injectedFonts().open(bytes, size, &handle, &err);
    if (st != XG_OK) {
        /* 失败**不写出参** ⇒ 细节另辟通道（XgFont_AskLastOpenError）。 */
        xgui::text::recordOpenFailure(err);
        return st;
    }
    *outFont = handle;
    return XG_OK;
}

XgStatus XgFont_AskLastOpenError(XgTextErrorInfo* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::LastOpenError& slot = xgui::text::lastOpenError();
    if (slot.owner != XgThread_Current()) {
        /* 本线程没有失败记录（或记录属于别的线程）⇒ 无错误信息。 */
        out->kind = XG_TEXT_ERROR_NONE;
        out->byteOffset = -1;
        out->tableTag = nullptr;
        out->codepoint = -1;
        return XG_OK;
    }
    out->kind = slot.kind;
    out->byteOffset = slot.byteOffset;
    out->codepoint = slot.codepoint;
    out->tableTag = (slot.tableTag[0] != '\0') ? slot.tableTag : nullptr;
    return XG_OK;
}

XgStatus XgFont_OpenPath(const char* path, XgFont* outFont) {
    if (path == nullptr || path[0] == '\0' || outFont == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 能力位 `XG_FONT_CAP_PATH` 恒为 0 ⇒ 本路径**当前不可用**（MILD 级）。 */
    return XG_UNSUPPORTED;
}

XgStatus XgFont_Close(XgFont font) {
    if (XgHandle_IsNull(font)) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = xgui::text::injectedFonts().resolve(font);
    if (injected == nullptr) {
        /* 不是注入字体：或是字体库派生的（应由 XgFontDb_Close 释放），或是悬空。 */
        if (xgui::text::fontRegistry().resolve(font) != nullptr) {
            return XG_UNSUPPORTED;
        }
        return XG_STALE_HANDLE;
    }
    if (XgThread_Current() != injected->owner) {
        return XG_WRONG_THREAD;  /* 字体对象绑定创建线程 */
    }
    if (injected->dbOwned) {
        /* 该字体由**字体库**持有（`XgFontDb_AddSource` 注入）⇒ 应由
           `XgFontDb_Close` 释放；宿主单独关闭它会让字体**从库里静默消失**
           ⇒ 公共头已承诺这种情况返回 `XG_UNSUPPORTED`。 */
        return XG_UNSUPPORTED;
    }
    xgui::text::injectedFonts().invalidate(font);
    return XG_OK;
}

XgStatus XgFont_AskOutline(XgFont font, uint32_t glyphId, XgArena* arena, XgPath** out) {
    if (arena == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    xgui::text::InjectedFont* injected = xgui::text::injectedFonts().resolve(font);
    if (injected == nullptr) {
        /* 库内字体：位图字体没有轮廓数据（能力位 XG_FONT_CAP_OUTLINE 只对
           注入的 TrueType 字体成立）。 */
        if (xgui::text::fontRegistry().resolve(font) != nullptr) {
            return XG_TEXT_FONT_UNSUPPORTED;
        }
        return XG_STALE_HANDLE;
    }
    if (XgThread_Current() != injected->owner) {
        return XG_WRONG_THREAD;
    }
    return xgui::text::outlineToPath(&injected->face, glyphId, arena, out);
}
