/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   BuiltinFont.h
 *  模块:   text（L3 文本与字体） / internal（内部数据模型）
 *  职责:   内建兜底位图字体的字形点阵与 XGBF1 字节构建器
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么需要内建字体**：字体字节由宿主提供（内核不做文件系统 IO），
 *      但**冻结的 FontDb.h 没有宿主注入字体的公共入口**（`XgFontDb_Open`
 *      无参数）。若内核不自带字体，则零配置下 `XgFontDb_Match` 只能返回
 *      `XG_TEXT_NO_FONT` ⇒ 13 个控件的默认绘制永远没有字。故本层自带一份
 *      **自研、无第三方二进制、许可干净**的 5×7 位图字体作为兜底。
 *      **内建字体的覆盖范围**：ASCII U+0020..U+007E（95 个可打印字符）
 *      + `.notdef`（豆腐框）+ 一个 "fi" 连字字形。**不覆盖 CJK/阿拉伯/
 *      希伯来等**——那些脚本需要宿主提供字体源（回退链会下探）。
 *
 *      **度量设计**：设计网格 5×7（点阵单位 125 字体单位，em = 1000）：
 *        · 单元格 = 6 列 = 750 单位（5 列墨迹 + 1 列间隔）⇒ 推进量 0.75 em
 *        · ascent = 875 单位（7 行），descent = 125 单位（1 行）
 *        · 墨迹盒 = 625 × 875 单位（left = 0，top = +875）
 *
 *      **点阵约定**：每字形 7 行，每行一个字节，**bit4 = 最左列**
 *      （bit0 = 最右列），与常见 5×7 点阵一致。
 *------------------------------------------------------------------------------
 *  依赖:   core/status
 *  导出:   xgui::text::buildBuiltinFontBlob（内部）
 *  不变量: 输出的字节流符合 XGBF1 格式（见 FontStore.h 文件头）
 *  线程:   immutable（点阵表为常量；构建器无共享状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L3 文本层真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_TEXT_INTERNAL_BUILTINFONT_H
#define XGUI_TEXT_INTERNAL_BUILTINFONT_H

#include <stdint.h>

#include <vector>

#include "XGUI/Core/Status.h"

namespace xgui {
namespace text {

/// 内建字体的家族名（UTF-8）。
constexpr const char* kBuiltinFamily = "XGUI Builtin";

/// 构建内建字体的 XGBF1 字节流。
/// @param[out] out 字节流（追加写入）。
/// @return XG_OK 成功；XG_OOM 内存不足。
XgStatus buildBuiltinFontBlob(std::vector<uint8_t>* out);

}  // namespace text
}  // namespace xgui

#endif /* XGUI_TEXT_INTERNAL_BUILTINFONT_H */
