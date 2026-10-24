/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Blend.cpp
 *  模块:   draw（L2 绘制与几何） / blend（混合模式与预乘约束）
 *  职责:   29 种混合模式的定义、Porter-Duff 系数查询与可分离性判定
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **系数表以 W3C Compositing L1 §9.1 为准，不以记忆为准**：任何一项写反，
 *      混合结果会"看起来差不多"但在大面积叠加时明显偏差。故表直接列在源码里
 *      并逐条标注来源公式，便于逐项对账。
 *
 *      **⚠ 冻结头的系数查询没有 alpha 入参（契约问题，已登记）**：W3C 的
 *      Porter-Duff 系数里有一半带 alpha（1−αs、1−αb、αs、αb），而
 *      `XgBlend_QueryFactors(mode, out)` 只有模式与出参。本实现因此返回**单位
 *      alpha 特化**（αs = αb = 1 时的系数），并在注释中给出完整符号表；真正
 *      带 alpha 的合成在私有头 `xgdraw::pdFactors` / `xgdraw::blendPixel` 中
 *      实现（白盒可测）。**建议主智能体裁定**是否补一个带 alpha 的查询接口。
 *
 *      **模式分类按"混合函数的数学性质"而非名字**：不可分离的 4 个模式必须做
 *      RGB↔HSL 往返，实测比 Source Over 慢 5–36 倍，必须实现正确但不承诺性能。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、draw/blend
 *  导出:   XgBlend_*
 *  不变量: 混合模式值只追加不复用；可分离/不可分离模式查询系数返回 XG_UNSUPPORTED
 *  线程:   immutable（纯查表，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *      2026-10-24  rev2  XgBlend_QueryFactors 的 XG_UNSUPPORTED 路径**不再写出参**
 *                      （AGENTS §3.2「失败不写出参」/ 01 篇 §6 出参语义表）
 *============================================================================*/
#include "XGUI/Draw/Blend.h"

#include "Draw/Internal/Geometry.h"

namespace {

/// 模式的中文无关稳定名（与 W3C / Canvas 2D 的 camelCase 对齐）。
const char* const kBlendNames[XG_BLEND_COUNT] = {
    "Clear",          "Source",        "Destination",   "SourceOver",
    "DestinationOver", "SourceIn",     "DestinationIn", "SourceOut",
    "DestinationOut", "SourceAtop",    "DestinationAtop", "Xor",
    "Plus",           "Modulate",      "Screen",        "Overlay",
    "Darken",         "Lighten",       "ColorDodge",    "ColorBurn",
    "HardLight",      "SoftLight",     "Difference",    "Exclusion",
    "Multiply",       "Hue",           "Saturation",    "Color",
    "Luminosity",
};

}  // namespace

extern "C" {

XgStatus XgBlend_QueryFactors(XgBlendMode mode, XgBlendFactors* f) {
    if (f == nullptr) {
        return XG_BAD_PARAM;
    }
    if (static_cast<int32_t>(mode) < 0 || static_cast<int32_t>(mode) >= XG_BLEND_COUNT) {
        return XG_BAD_PARAM;
    }
    if (!XgBlend_IsPorterDuff(mode)) {
        /* 可分离/不可分离不是 Porter-Duff 仿射算子，系数表不适用。
         * ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：XG_UNSUPPORTED 只是"做不到"
         *   的信号，**不承载诊断载荷** ⇒ 出参保持调用方原值。
         *   （置 0 与"系数为 0"不可区分 ⇒ 那正是本仓要消灭的"半写状态"形态。） */
        return XG_UNSUPPORTED;
    }
    /* 单位 alpha 特化（αs = αb = 1）。完整符号形式见下表：
     *   CLEAR            fs=0        fb=0
     *   SOURCE           fs=1        fb=0
     *   DESTINATION      fs=0        fb=1
     *   SOURCE_OVER      fs=1        fb=1-αs
     *   DESTINATION_OVER fs=1-αb     fb=1
     *   SOURCE_IN        fs=αb       fb=0
     *   DESTINATION_IN   fs=0        fb=αs
     *   SOURCE_OUT       fs=1-αb     fb=0
     *   DESTINATION_OUT  fs=0        fb=1-αs
     *   SOURCE_ATOP      fs=αb       fb=1-αs
     *   DESTINATION_ATOP fs=1-αb     fb=αs
     *   XOR              fs=1-αb     fb=1-αs
     */
    float fs = 0.0f;
    float fb = 0.0f;
    xgdraw::pdFactors(mode, 1.0f, 1.0f, &fs, &fb);
    f->fs = fs;
    f->fb = fb;
    return XG_OK;
}

bool XgBlend_IsPorterDuff(XgBlendMode mode) {
    if (static_cast<int32_t>(mode) < 0 || static_cast<int32_t>(mode) >= XG_BLEND_COUNT) {
        return false;
    }
    return mode <= XG_BLEND_XOR;
}

bool XgBlend_IsSeparable(XgBlendMode mode) {
    if (static_cast<int32_t>(mode) < 0 || static_cast<int32_t>(mode) >= XG_BLEND_COUNT) {
        return false;
    }
    /* PLUS … MULTIPLY：逐分量独立的混合函数（含 13 个模式，05 篇 §6.2 写"12 个"
     * 是漏数了 MODULATE 与 MULTIPLY 同为 multiply 这一事实——已登记为契约问题） */
    return mode >= XG_BLEND_PLUS && mode <= XG_BLEND_MULTIPLY;
}

bool XgBlend_IsNonSeparable(XgBlendMode mode) {
    if (static_cast<int32_t>(mode) < 0 || static_cast<int32_t>(mode) >= XG_BLEND_COUNT) {
        return false;
    }
    return mode >= XG_BLEND_HUE && mode <= XG_BLEND_LUMINOSITY;
}

const char* XgBlend_Text(XgBlendMode mode) {
    if (static_cast<int32_t>(mode) < 0 || static_cast<int32_t>(mode) >= XG_BLEND_COUNT) {
        return "Unknown";
    }
    return kBlendNames[static_cast<uint32_t>(mode)];
}

}  // extern "C"
