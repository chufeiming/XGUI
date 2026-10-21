/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TextFixtures.h
 *  模块:   tests（单元测试） / text（文本层公共夹具）
 *  职责:   L3 文本层单元测试的共用夹具：字体库、字体描述与度量回调
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **度量回调按 UAX #14 的"非字符边界 ⇒ 报错"契约实现**：断行模块用回调
 *      的成败判定候选断点（06 篇 §13.4 第 6 条）⇒ 夹具必须真的校验边界，
 *      否则断行会在字符中间断开。
 *
 *      **夹具不共享可变状态**：每个用例自己开/关字体库 ⇒ 用例之间互不影响
 *      （可并行、可重排）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）
 *  导出:   xguitest 的文本夹具
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *============================================================================*/
#ifndef XGUI_TESTS_UNIT_TEXT_TEXTFIXTURES_H
#define XGUI_TESTS_UNIT_TEXT_TEXTFIXTURES_H

#include <stdint.h>
#include <string.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"
#include "XGUI/Text/FontDb.h"

namespace xguitest {

/// 内建字体的家族名（与 BuiltinFont.h 一致）。
inline const char* builtinFamily() {
    return "XGUI Builtin";
}

/// 造一个字体描述（family 可为 nullptr = 无偏好）。
inline XgFontDesc makeDesc(const char* family, float sizePx) {
    XgFontDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.family = family;
    desc.style = XG_FONT_STYLE_NORMAL;
    desc.weight = XG_FONT_WEIGHT_NORMAL;
    desc.stretch = XG_FONT_STRETCH_NORMAL;
    desc.sizePx = sizePx;
    desc.featureBits = 0u;
    desc.variationHash = 0u;
    return desc;
}

/// 度量回调的上下文。
struct MeasureCtx {
    const char* text;
    int32_t bytes;
    float perChar;  ///< 每字节宽度
};

/// 该字节偏移是否为字符边界（0 或某个字符的起始字节）。
inline bool isCharBoundary(const char* text, int32_t bytes, int32_t offset) {
    if (offset == 0) {
        return true;
    }
    if (offset < 0 || offset > bytes) {
        return false;
    }
    const uint8_t b = static_cast<uint8_t>(text[offset]);
    return (b & 0xC0u) != 0x80u;  /* 续字节 ⇒ 不是边界 */
}

/// 断行用的度量回调：非字符边界 ⇒ 返回非 0（错误）。
inline int32_t measureFn(void* user, int32_t logicalBegin, int32_t logicalEnd,
                         float* outWidth) {
    MeasureCtx* ctx = static_cast<MeasureCtx*>(user);
    if (ctx == nullptr || outWidth == nullptr) {
        return 1;
    }
    if (logicalBegin < 0 || logicalEnd > ctx->bytes || logicalBegin >= logicalEnd) {
        return 1;
    }
    if (!isCharBoundary(ctx->text, ctx->bytes, logicalBegin) ||
        !isCharBoundary(ctx->text, ctx->bytes, logicalEnd)) {
        return 1;  /* 不是合法断点 */
    }
    *outWidth = static_cast<float>(logicalEnd - logicalBegin) * ctx->perChar;
    return 0;
}

}  // namespace xguitest

#endif /* XGUI_TESTS_UNIT_TEXT_TEXTFIXTURES_H */
