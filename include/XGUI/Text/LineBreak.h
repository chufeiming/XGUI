/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   LineBreak.h
 *  模块:   text（L3 文本与字体） / linebreak（行断与最优断行）
 *  职责:   UAX #14 断点识别与 Knuth-Plass 最优断行的契约，含行盒输出
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断点来自规则，组合来自优化**：UAX #14 只给"哪里能断、断点多强"，
 *      不给"这一段该断在哪"；后者是 Knuth-Plass 的动态规划。两者必须分层：
 *      规则层是数据（可按语言替换），优化层是算法（可换策略）。
 *
 *      **断行永远有结果**：一段文本总要排成若干行，故本层在最优解失败时
 *      **降级为贪心断行**而不是返回失败；只有候选数触顶才返回
 *      `XG_TEXT_LAYOUT_LIMIT`（12 篇 T3「断行不收敛」是 DoS 面）。
 *
 *      **行盒是文本层给布局层的产物**：ascent/descent/leading/baseline 四个量
 *      由本层按"最大 ascent 对齐"聚合，08 篇的 Measure 协议直接取它作为
 *      baseline 输出——布局层因此不需要知道字体的存在。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、text/bidi、text/font
 *  导出:   XgLineBreakStrength、XgLineBox、XgLineBreakParams、XgTextMeasureFn、
 *          XgLineBreak_Split、XgLineBreak_AskBreakStrength
 *  不变量: 相邻行的 logicalBegin 严格递增且首尾覆盖输入区间；
 *          行盒 ascent >= 0 且 descent >= 0；baseline == ascent
 *  线程:   immutable（纯计算；度量回调由调用方提供）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L3 文本与字体）
 *============================================================================*/
#ifndef XGUI_TEXT_LINEBREAK_H
#define XGUI_TEXT_LINEBREAK_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Text/BiDi.h"
#include "XGUI/Text/Font.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ───────────────────────────────────────────────────────────────────────────
 * 断行限额（收敛保护；12 篇 T3）
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_TEXT_MAX_BREAK_RELAXATIONS 8      ///< 松弛度递进轮数上限
#define XG_TEXT_MAX_BREAK_ITERATIONS  200000  ///< 单段断行候选组合数上限
#define XG_TEXT_MAX_LINES             4096    ///< 单次断行输出行数上限

/// 断点强度 [STABLE]
/// 说明：CJK 禁则通过"把某类断点降为 FORBIDDEN"实现，不另写规则表
typedef enum XgLineBreakStrength {
    XG_BREAK_FORBIDDEN = 0,  ///< 禁止断
    XG_BREAK_WEAK      = 1,  ///< 极弱断点（空格之后）
    XG_BREAK_NORMAL    = 2,  ///< 普通断点（西文词边界）
    XG_BREAK_STRONG    = 3   ///< 强断点（硬换行、段末）
} XgLineBreakStrength;

/// 行盒（文本层交给布局层的度量产物）[STABLE]
typedef struct XgLineBox {
    float    ascent;      ///< 基线以上最大高度（逻辑像素）
    float    descent;     ///< 基线以下最大深度（正值）
    float    leading;     ///< 行间附加间距
    float    baseline;    ///< 基线在行盒内的 y 偏移（== ascent）
    float    width;       ///< 行宽（逻辑像素）
    float    minX;        ///< 行盒原点 x
    float    minY;        ///< 行盒原点 y
    float    maxX;        ///< 行盒右下 x
    float    maxY;        ///< 行盒右下 y
    int32_t  logicalBegin;///< 行首逻辑偏移
    int32_t  logicalEnd;  ///< 行尾逻辑偏移
    int32_t  runCount;    ///< 本行包含的字形 run 数
    uint8_t  direction;   ///< XgTextDirection（行级主方向）
    uint8_t  _pad[3];
} XgLineBox;

/// 片段宽度测量回调（由调用方提供：断行模块不持有字体）
/// 语义：返回该逻辑区间按当前字体度量后的宽度
typedef int32_t (*XgTextMeasureFn)(void* user, int32_t logicalBegin, int32_t logicalEnd,
                                    float* outWidth);

/// 断行参数 [STABLE]
typedef struct XgLineBreakParams {
    int32_t          structSize;  ///< **必须** = sizeof(XgLineBreakParams)
    int32_t          maxWidth;    ///< 行宽上限（逻辑像素，> 0）
    int32_t          minWidth;    ///< 行宽下限（逻辑像素，<= maxWidth）
    XgTextMeasureFn  measure;     ///< 宽度测量回调（不可空）
    void*            measureUser; ///< 测量回调的用户上下文
    uint8_t          direction;   ///< XgTextDirection（行级主方向）
    uint8_t          _pad[3];
} XgLineBreakParams;

/**
 * @brief 断行：按 UAX #14 找断点并按最优组合选行（两段式）。[STABLE]
 * @param[in]  para     段落级方向分析结果（不可空）。
 * @param[in]  params   断行参数（不可空；`structSize` 必须正确）。
 * @param[in]  arena    行盒数组的分配域（不可空）。
 * @param[out] outLines 行盒数组（失败时不写）。
 * @param[in]  capacity 行盒数组容量（元素个数）。
 * @param[out] outCount 实际行数（失败时不写；容量不足时写入需求数）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM para/params/arena/outLines/outCount 为空。
 * @retval XG_TEXT_LAYOUT_LIMIT 候选组合数触顶且贪心兜底亦无法完成（防 DoS）。
 * @retval XG_OOM               Arena 配额不足。
 * @note 宽度单位为逻辑像素；行的 logicalBegin/logicalEnd 覆盖输入区间且首尾相接。
 * @warning 输出数组为 **arena-scoped**，Arena 释放后即失效。
 * @see XgLineBreak_AskBreakStrength
 */
XgStatus XgLineBreak_Split(const XgBidiPara* para, const XgLineBreakParams* params,
                            XgArena* arena, XgLineBox* outLines, int32_t capacity,
                            int32_t* outCount);

/**
 * @brief 逐字符查询断点强度（禁则调试与自检用）。[STABLE]
 * @param[in]  text       文本 UTF-8（不可空）。
 * @param[in]  bytes      字节数（> 0）。
 * @param[out] outStrength 每字节一个强度值（不可空；长度须 >= bytes）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM text/outStrength 为空，或 bytes <= 0。
 * @retval XG_TEXT_ENCODING 文本不是合法 UTF-8。
 * @note 输出按**字节**给出：多字节字符的各字节取同一强度值。
 * @see XgLineBreakStrength
 */
XgStatus XgLineBreak_AskBreakStrength(const char* text, int32_t bytes,
                                       uint8_t* outStrength);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_TEXT_LINEBREAK_H */
