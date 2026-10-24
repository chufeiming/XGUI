/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TextLayout.h
 *  模块:   text（L3 文本与字体） / textlayout（段落排版与行盒）
 *  职责:   段落级排版契约：行盒、字形 run、逻辑偏移与视觉位置的互转、宽度测量
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **排版是不可变快照**：一次排版产出的行盒与字形 run 在下次排版前不变，
 *      08 篇的 Measure 缓存以"度量版本号"为键正是建立在这一前提上
 *      （06 篇 §8.2）。因此排版器内部持有 arena 快照，跨帧复用同一份结果。
 *
 *      **偏移单位只有一种**：内部一律用 UTF-8 字节偏移；UTF-16 只出现在与
 *      Windows/macOS 平台 API 的边界（03 篇的 IME 载荷用字节偏移，Windows
 *      平台的 `WCHAR*` 转换由平台层负责）。混用两种单位是 IME 侧最常见的
 *      "光标跳位"根因（底本 §5.5）。
 *      换行符在进入排版前归一：`CRLF` 与裸 `CR` 一律折成 `LF`，否则
 *      Windows 文本在 Linux 上会多出一倍行。归一后文本长度会变，故本层
 *      暴露的偏移都是归一后的偏移（06 篇 §8.1）。
 *
 *      **光标位置必须带亲和性**：双向文本中同一逻辑偏移可能对应两个视觉位置，
 *      没有亲和性就无法确定光标落点（底本 §9.3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、text/font、text/fontdb、
 *          text/bidi、text/shaping、text/linebreak
 *  导出:   XgAffinity、XgTextPosition、XgTextMetrics、XgTextLayoutParams、
 *          XgTextLayoutResult、XgTextLayout、XgTextSink、XgString、
 *          XgTextLayout_Create/Close/Layout/AskLine/AskRun/IndexToPosition/
 *          PositionToIndex/Measure、XgText_AppendRun/AskMetricVersion/Validate/
 *          AskStretchScale、XgString_Assign/Copy/AskLength
 *  不变量: 行盒的 logicalBegin 严格递增；返回的 run 数与结果中的 runCount 一致；
 *          位置反查返回的偏移落在文本范围内且位于字素簇边界
 *  线程:   thread-affine（排版器绑定创建线程；结果快照为 immutable 数据）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L3 文本与字体）
 *      2026-10-23  rev2  「说明」4→3 段：合并「偏移单位只有一种」与「换行符在进入排版前归一」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *      2026-10-24  rev3  `XgText_Validate` 出参语义补档（E2 诊断载荷档；订正与 @retval
 *                      自相矛盾的旧措辞；注释级，不改签名）
 *============================================================================*/
#ifndef XGUI_TEXT_TEXTLAYOUT_H
#define XGUI_TEXT_TEXTLAYOUT_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Text/BiDi.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/FontDb.h"
#include "XGUI/Text/LineBreak.h"
#include "XGUI/Text/Shaping.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ───────────────────────────────────────────────────────────────────────────
 * 排版限额（防 DoS；检查在分配之前）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_TEXT_MAX_LAYOUT_BYTES 1048576 ///< 单次排版输入字节上限（1 MiB）
#define XG_TEXT_MAX_LAYOUT_RUNS  4096    ///< 单次排版输出字形 run 数上限

/// 位置亲和性 [STABLE]
/// 说明：双向文本中同一逻辑偏移可能有两个视觉位置
typedef enum XgAffinity {
    XG_AFFINITY_UPSTREAM   = 0,  ///< 偏向上游（视觉上前）
    XG_AFFINITY_DOWNSTREAM = 1   ///< 偏向下游（视觉上后）
} XgAffinity;

/// 文本位置 [STABLE]
typedef struct XgTextPosition {
    int32_t offset;   ///< 逻辑偏移（UTF-8 字节）
    uint8_t affinity; ///< XgAffinity
    uint8_t _pad[3];
} XgTextPosition;

/// 文本度量（供控件的 Measure 使用）[STABLE]
typedef struct XgTextMetrics {
    float   width;    ///< 首选宽度（逻辑像素）
    float   ascent;   ///< 最大 ascent
    float   descent;  ///< 最大 descent
    float   leading;  ///< 行间附加间距
    float   baseline; ///< 基线偏移（== ascent）
    int32_t lineCount;///< 行数（> 0）
    int32_t glyphCount;///< 字形总数
} XgTextMetrics;

/// 排版参数 [STABLE]
typedef struct XgTextLayoutParams {
    int32_t              structSize;   ///< **必须** = sizeof(XgTextLayoutParams)
    int32_t              featureCount; ///< 用户特性条数（<= XG_TEXT_MAX_FEATURES）
    const XgTextFeature* features;     ///< 用户特性数组（可空）
    const XgFontDesc*    font;         ///< 字体描述（不可空；sizePx 必填）
    const char*          language;     ///< BCP 47 语言标签（可空）
    float                maxWidth;     ///< 行宽上限（逻辑像素，> 0）
    float                stretchScale; ///< 横向拉伸系数（1.0 = 不拉伸）
    uint8_t              direction;    ///< XgTextDirection（0xFF = 由内容推断）
    uint8_t              clusterLevel; ///< XgClusterLevel
    uint8_t              normalize;    ///< 非 0 = 先做 Unicode 归一化
    uint8_t              normalizeNewlines; ///< 非 0 = CRLF/CR 折成 LF
    uint32_t             _pad;         ///< 保留（必须为 0）
} XgTextLayoutParams;

/// 排版结果摘要 [STABLE]
typedef struct XgTextLayoutResult {
    int32_t lineCount;   ///< 行数
    int32_t runCount;    ///< 字形 run 数
    int32_t glyphCount;  ///< 字形总数
    int32_t textBytes;   ///< 归一化后的文本字节数
    float   width;       ///< 最宽行的宽度
    float   ascent;      ///< 全段最大 ascent
    float   descent;     ///< 全段最大 descent
} XgTextLayoutResult;

/// 排版器（不透明类型）：持有字体库引用、arena 快照与度量版本号
typedef struct XgTextLayout XgTextLayout;

/// 文本输出汇（绘制侧提供的接收端）
/// 说明：回调返回 0 表示成功，非 0 视为错误码（值域同 XgStatus）
typedef struct XgTextSink {
    void*   user;       ///< 用户上下文
    int32_t (*appendRun)(void* user, const XgGlyphRun* run, float x, float y, uint32_t rgba);
} XgTextSink;

/// UTF-8 字符串视图（不可变）[STABLE]
/// 说明：`bytes` 为 **borrowed**，生命周期由持有者决定
typedef struct XgString {
    const char* bytes; ///< UTF-8 字节（NUL 结尾；空串为 ""，永不为 NULL）
    int32_t     length;///< 字节长度（不含 NUL）
} XgString;

/**
 * @brief 创建排版器。[STABLE]
 * @param[in]  db   字体库（不可空；排版器持有其引用，字体库不得先于排版器关闭）。
 * @param[out] out  排版器（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM db 或 out 为空。
 * @retval XG_OOM       无法分配控制结构。
 * @warning 排版器绑定创建线程；跨线程访问返回 `XG_WRONG_THREAD`。
 * @see XgTextLayout_Close
 */
XgStatus XgTextLayout_Create(XgFontDb* db, XgTextLayout** out);

/**
 * @brief 销毁排版器并释放其快照。[STABLE]
 * @param[in] layout 排版器；NULL 时无操作。
 * @note 销毁后此前取得的行盒/run 引用全部失效。
 * @see XgTextLayout_Create
 */
void XgTextLayout_Close(XgTextLayout* layout);

/**
 * @brief 排版一段文本（BiDi → 断行 → 分段 → 整形）。[STABLE]
 * @param[in]  layout 排版器（不可空）。
 * @param[in]  text   文本 UTF-8（不可空）。
 * @param[in]  bytes  字节数（> 0）。
 * @param[in]  params 排版参数（不可空；`structSize` 必须正确）。
 * @param[out] out    结果摘要（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM layout/text/params/out 为空，或 bytes <= 0。
 * @retval XG_TEXT_ENCODING 文本不是合法 UTF-8。
 * @retval XG_TEXT_TOO_LONG 文本字节数超过 `XG_TEXT_MAX_LAYOUT_BYTES`。
 * @retval XG_TEXT_NO_FONT  无任何字体可用且回退链耗尽。
 * @retval XG_TEXT_LAYOUT_LIMIT 断行不收敛（触顶后仍无法完成）。
 * @note 排版成功后可用 XgTextLayout_AskLine / AskRun 取结果。
 * @see XgTextLayout_AskLine
 */
XgStatus XgTextLayout_Layout(XgTextLayout* layout, const char* text, int32_t bytes,
                              const XgTextLayoutParams* params, XgTextLayoutResult* out);

/**
 * @brief 取第 N 行的行盒。[STABLE]
 * @param[in]  layout    排版器（不可空）。
 * @param[in]  lineIndex 行下标（0 起）。
 * @param[out] out       行盒（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM layout/out 为空。
 * @retval XG_RANGE        lineIndex 越界（尚未排版或行数不足）。
 * @note 行盒是 08 篇 Measure 协议的 baseline 来源。
 * @see XgLineBox
 */
XgStatus XgTextLayout_AskLine(XgTextLayout* layout, int32_t lineIndex, XgLineBox* out);

/**
 * @brief 取第 N 个字形 run。[STABLE]
 * @param[in]  layout   排版器（不可空）。
 * @param[in]  runIndex run 下标（0 起）。
 * @param[out] out      字形 run（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM layout/out 为空。
 * @retval XG_RANGE        runIndex 越界。
 * @note run 内的数组为 **arena-scoped**，下次排版后即失效。
 * @see XgGlyphRun
 */
XgStatus XgTextLayout_AskRun(XgTextLayout* layout, int32_t runIndex, XgGlyphRun* out);

/**
 * @brief 逻辑偏移 → 视觉位置。[STABLE]
 * @param[in]  layout     排版器（不可空）。
 * @param[in]  byteOffset 逻辑偏移（UTF-8 字节）。
 * @param[out] out        文本位置（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM layout/out 为空。
 * @retval XG_RANGE        偏移超出文本范围。
 * @note 视觉坐标取行原点（minX/minY）对应的行内位置。
 * @see XgTextLayout_PositionToIndex
 */
XgStatus XgTextLayout_IndexToPosition(XgTextLayout* layout, int32_t byteOffset,
                                       XgTextPosition* out);

/**
 * @brief 视觉位置 → 逻辑偏移（命中测试）。[STABLE]
 * @param[in]  layout 排版器（不可空）。
 * @param[in]  x      视觉 x（逻辑像素，相对排版原点）。
 * @param[in]  y      视觉 y（逻辑像素，相对排版原点）。
 * @param[out] out    文本位置（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM layout/out 为空。
 * @note 返回的偏移**必定落在字素簇边界**上；落在簇内部时按视觉更近的一侧裁决。
 * @see XgTextLayout_IndexToPosition
 */
XgStatus XgTextLayout_PositionToIndex(XgTextLayout* layout, float x, float y,
                                       XgTextPosition* out);

/**
 * @brief 测量一段文本的首选宽度与行数（控件 Measure 用）。[STABLE]
 * @param[in]  layout   排版器（不可空）。
 * @param[in]  text     文本 UTF-8（不可空）。
 * @param[in]  bytes    字节数（> 0）。
 * @param[in]  desc     字体描述（不可空；sizePx 必填）。
 * @param[in]  maxWidth 约束宽度（逻辑像素，> 0；0 = 不限，按单行测量）。
 * @param[out] out      度量输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM layout/text/desc/out 为空，或 bytes <= 0。
 * @retval XG_TEXT_ENCODING 文本不是合法 UTF-8。
 * @retval XG_TEXT_NO_FONT  无任何字体可用且回退链耗尽。
 * @note 本调用**不改变**排版器当前的排版快照（测量是独立作用域）。
 * @see XgTextMetrics
 */
XgStatus XgTextLayout_Measure(XgTextLayout* layout, const char* text, int32_t bytes,
                               const XgFontDesc* desc, float maxWidth, XgTextMetrics* out);

/**
 * @brief 把字形 run 提交给绘制汇。[STABLE]
 * @param[in] sink 输出汇（不可空；其回调不可空）。
 * @param[in] run  字形 run（不可空；其数组为 arena-scoped）。
 * @param[in] x    绘制原点 x（逻辑像素）。
 * @param[in] y    绘制原点 y（逻辑像素，基线）。
 * @param[in] rgba 颜色（0xAARRGGBB）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM sink/run 为空，或 sink 的回调为空。
 * @note 回调返回非 0 时，本函数原样返回该值。
 * @see XgTextSink
 */
XgStatus XgText_AppendRun(XgTextSink* sink, const XgGlyphRun* run, float x, float y,
                           uint32_t rgba);

/**
 * @brief 取文本层度量版本号。[STABLE]
 * @param[out] out 版本号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 版本号在字体集、特性集或度量表变化时递增；它是 08 篇 Measure 缓存键
 *       的组成之一——上层据此让布局缓存自动失效。
 * @see XgTextLayout_Layout
 */
XgStatus XgText_AskMetricVersion(uint64_t* out);

/**
 * @brief 校验 UTF-8 文本。[STABLE]
 * @param[in]  text           字节（不可空）。
 * @param[in]  length         字节数（>= 0；0 视为空串，恒合法）。
 * @param[out] outErrorOffset 首个非法序列的字节偏移（**合法时写 -1**；文本非法时写
 *                             该偏移；**参数非法时（`XG_BAD_PARAM`）不写**）。
 * @return XgStatus 成功返回 XG_OK（文本合法）。
 * @retval XG_BAD_PARAM text 或 outErrorOffset 为空。
 * @retval XG_TEXT_ENCODING 文本非法（偏移写入 *outErrorOffset）。
 * @note 只校验、不修复：**不做"尽力替换"**，非法即失败（12 篇 §3）。
 * @see XG_TEXT_ENCODING
 */
XgStatus XgText_Validate(const char* text, int32_t length, int32_t* outErrorOffset);

/**
 * @brief 查询把拉丁文本拉伸到目标 em 宽所需的系数。[STABLE]
 * @param[in]  font          字体句柄（不可空）。
 * @param[in]  targetEmSizePx 目标 em 宽（逻辑像素，> 0）。
 * @param[out] outScale      拉伸系数（失败时不写；1.0 = 无需拉伸）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM font/outScale 为空，或 targetEmSizePx <= 0。
 * @note 系数被**夹紧在 1.00–1.12**：超过 12% 的横向拉伸在多数字体上会破坏
 *       字形比例（21 篇 §3.2）。
 * @see XgTextLayoutParams
 */
XgStatus XgText_AskStretchScale(XgFont font, float targetEmSizePx, float* outScale);

/**
 * @brief 字符串视图赋值（不复制）。[STABLE]
 * @param[out] dst    目标视图（不可空）。
 * @param[in]  bytes  字节（可空；为空时写入空串视图）。
 * @param[in]  length 字节数（>= 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM dst 为空，或 length < 0。
 * @note 视图为 **borrowed**：`bytes` 的生命周期由调用方负责，调用方释放后视图失效。
 * @see XgString_Copy
 */
XgStatus XgString_Assign(XgString* dst, const char* bytes, int32_t length);

/**
 * @brief 复制字符串到 Arena（arena-scoped）。[STABLE]
 * @param[in]  arena 目标 Arena（不可空）。
 * @param[in]  bytes 字节（可空；为空时得到空串视图）。
 * @param[in]  length 字节数（>= 0）。
 * @param[out] out   复制结果（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/out 为空，或 length < 0。
 * @retval XG_OOM          Arena 配额不足。
 * @warning 结果为 **arena-scoped**，Arena 释放后即失效。
 * @see XgString_Assign
 */
XgStatus XgString_Copy(XgArena* arena, const char* bytes, int32_t length, XgString* out);

/**
 * @brief 取字符串视图的字节长度。[STABLE]
 * @param[in]  s   字符串视图（不可空）。
 * @param[out] out 字节长度（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM s 或 out 为空。
 */
XgStatus XgString_AskLength(const XgString* s, int32_t* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_TEXT_TEXTLAYOUT_H */
