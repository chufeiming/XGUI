/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   BiDi.h
 *  模块:   text（L3 文本与字体） / bidi（双向算法）
 *  职责:   UAX #9 双向分析的段落级契约：基方向、方向 run 序列与字符级镜像查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **BiDi 是段落级、不是字符级**：UAX #9 明确规定重排算法**以整段为单位**
 *      （底本 §4.1 已引原文）。因此本层的入口是"整段进、run 序列出"，
 *      排版管线据此再切分行与属性 run（06 篇 §1.1）。
 *
 *      **本层只产出方向，不产出镜像字形**：字符级镜像（括号、引号等
 *      `mirrored` 字符在 RTL 段内的替换）由**渲染期**按 run 的方向决定；
 *      文本内容、复制结果、无障碍朗读**一律用原字符**（06 篇 §6.3）。
 *      排除了它，布局层就永远不需要"左右镜像"的概念（08 篇 §8）。
 *
 *      **逻辑序是唯一存储序**：逆序（visual → logical）没有标准算法，ICU 官方
 *      文档明确它"只是近似"且"往返会丢数据"（底本 §4.1）。故本层只提供
 *      logical → visual 的单向映射，调用方永远持有逻辑偏移。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem
 *  导出:   XgTextDirection、XgBidiRun、XgBidiPara、XgBidiParams、
 *          XgBidiMirrorEntry、XgBidi_Analyze、XgBidi_AskMirror
 *  不变量: run 的 logicalBegin < logicalEnd 且严格递增；run 的 level 奇偶决定方向；
 *          镜像查询不修改任何状态
 *  线程:   immutable（纯计算，参数与输出均由调用方提供）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L3 文本与字体）
 *============================================================================*/
#ifndef XGUI_TEXT_BIDI_H
#define XGUI_TEXT_BIDI_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 文本方向 [STABLE]
/// 说明：**逻辑方向**，不是"屏幕左/右"。布局层只用逻辑边（08 篇 §8）
typedef enum XgTextDirection {
    XG_TEXT_DIR_LTR = 0,  ///< 从左到右
    XG_TEXT_DIR_RTL = 1   ///< 从右到左
} XgTextDirection;

/// 方向 run（同一嵌入层级的连续片段）[STABLE]
typedef struct XgBidiRun {
    int32_t logicalBegin; ///< 段内逻辑起始偏移（UTF-8 字节）
    int32_t logicalEnd;   ///< 段内逻辑结束偏移（UTF-8 字节）
    uint8_t level;        ///< UAX #9 嵌入层（0 = LTR，1 = RTL，>=2 为嵌套层）
} XgBidiRun;

/// 段落级双向分析结果 [STABLE]
typedef struct XgBidiPara {
    uint8_t           paraLevel; ///< 段落基方向层级
    int32_t           runCount;  ///< run 数量
    const XgBidiRun*  runs;      ///< arena-scoped：run 数组（随 Arena 整体释放）
} XgBidiPara;

/// 双向分析参数 [STABLE]
typedef struct XgBidiParams {
    int32_t structSize;   ///< **必须** = sizeof(XgBidiParams)（向前兼容守卫）
    int32_t explicitLevel;///< 显式基方向层级；-1 = 由内容推断（P2/P3 规则）
    uint8_t  baseDirection;///< 观测到的基方向（供诊断，不参与分析）
    uint8_t  _pad[3];
} XgBidiParams;

/// 镜像映射表项 [STABLE]
typedef struct XgBidiMirrorEntry {
    uint32_t codepoint; ///< 原字符码点
    uint32_t mirrored;  ///< 镜像后的码点
} XgBidiMirrorEntry;

/**
 * @brief 段落级双向分析（UAX #9）。[STABLE]
 * @param[in]  text   段落文本（UTF-8，不可空）。
 * @param[in]  bytes  字节长度（> 0）。
 * @param[in]  params 分析参数（不可空；`structSize` 必须正确）。
 * @param[out] out    分析结果（失败时不写）。
 * @param[in]  arena  run 数组的分配域（不可空；run 数组为 arena-scoped）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM text/params/out/arena 为空，或 bytes <= 0。
 * @retval XG_TEXT_ENCODING 文本不是合法 UTF-8（含截断的多字节序列）。
 * @retval XG_OOM           Arena 配额不足。
 * @note 显式控制符未闭合时按"忽略该控制符"处理并继续分析，不整体失败。
 * @warning 输出中的 `runs` 为 **arena-scoped**：Arena 释放后即失效，禁止跨作用域持有。
 * @see XgBidi_AskMirror
 */
XgStatus XgBidi_Analyze(const char* text, int32_t bytes, const XgBidiParams* params,
                         XgBidiPara* out, XgArena* arena);

/**
 * @brief 查询字符的镜像码点。[STABLE]
 * @param[in]  codepoint   字符码点。
 * @param[out] outMirrored 镜像码点（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM outMirrored 为空。
 * @retval XG_NOT_FOUND   该字符无镜像映射（应按原字符渲染）。
 * @note 镜像只影响**渲染用的字形选择**，不改文本内容（06 篇 §6.3）。
 * @see XgBidiMirrorEntry
 */
XgStatus XgBidi_AskMirror(uint32_t codepoint, uint32_t* outMirrored);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_TEXT_BIDI_H */
