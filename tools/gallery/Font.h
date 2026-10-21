/*==============================================================================
 *  XGUI — 控件画廊验收器（gallery）
 *------------------------------------------------------------------------------
 *  文件:   Font.h
 *  模块:   tools/devtools（引擎配套工具） / gallery（标注点阵）
 *  职责:   画廊标注用的 5x7 ASCII 点阵字模与文本写画
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么自带点阵字模**：L3 文本层尚未落地（`src/Text` 不存在）⇒ 引擎
 *      画不出任何字形 ⇒ 而画廊的验收要求之一是"每个格子旁写出控件名 · 状态
 *      名，让人能对照读"。⇒ 本台自带一张 5x7 ASCII 点阵，**只用于标注**。
 *
 *      **它不是第二套文本引擎**：本文件不排版、不度量、不做断行/双向/字形缓存，
 *      只有一个"字符 → 5 列点阵"的查表和一次贴图。引擎的文本能力落地后，标注
 *      应改走引擎，本文件随之退场。
 *
 *      **点阵是列主序**：每个字符 5 字节，每字节的 bit0..bit6 是该列自上而下
 *      的 7 个像素（bit0 = 最上一行）。
 *------------------------------------------------------------------------------
 *  依赖:   无（纯点阵表 + 像素写入）
 *  导出:   gallery::MeasureText、gallery::DrawText
 *  不变量: 字模表只读；画布写入不越界
 *  线程:   ctx-confined（调用方独占画布）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版
 *============================================================================*/
#ifndef XGUI_TOOLS_GALLERY_FONT_H
#define XGUI_TOOLS_GALLERY_FONT_H

#include <cstdint>

namespace gallery {

/// 文本像素宽度（5x7 点阵，列间留 1 像素）。
///
/// @param[in] text  ASCII 文本（NUL 结尾）。
/// @param[in] scale 整数缩放（>= 1）。
/// @return 文本占宽（像素）。
int32_t MeasureText(const char* text, int32_t scale);

/// 在直通 alpha 的 RGBA 画布上写一行 ASCII 文本（原地覆盖）。
///
/// @param[in,out] rgba  画布像素（行优先，行距 = width*4）。
/// @param[in]     width 画布宽（像素）。
/// @param[in]     height 画布高（像素）。
/// @param[in]     x     左上角 X。
/// @param[in]     y     左上角 Y。
/// @param[in]     text  ASCII 文本（NUL 结尾）。
/// @param[in]     r/g/b 文字颜色（直通 alpha）。
/// @param[in]     scale 整数缩放（>= 1）。
/// @note 字体里没有的字符**跳过并照常前进**（不画问号，避免误读为内容）。
void DrawText(uint8_t* rgba, int32_t width, int32_t height, int32_t x, int32_t y,
              const char* text, uint8_t r, uint8_t g, uint8_t b, int32_t scale);

}  // namespace gallery

#endif /* XGUI_TOOLS_GALLERY_FONT_H */
