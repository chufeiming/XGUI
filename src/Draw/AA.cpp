/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AA.cpp
 *  模块:   draw（L2 绘制与几何） / aa（抗锯齿档位与覆盖率量化）
 *  职责:   几何/文本抗锯齿档位、子扫描线权重表与覆盖率钳位
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **权重表由"不变式"反推而非抄二手表述**：05 篇 §7.2 引用的 maxValue 公式
 *      与"四行累计 = 256"不自洽（该篇已把它登记为 Q5，并要求以不变式反推）。
 *      本实现取**等差递减**的权重（公差 8/256 = 1/32）：①严格递减，满足公共头
 *      "逐行递减以实现错位补偿"的要求；②总和恒为 256，满足 INV-AA-1；
 *      ③相邻行权重差恰为 1/32，与 4× 超采样下相邻子扫描线在错位栅格中的相位差
 *      同量级，水平边不会比斜线粗。
 *
 *      **⚠ 权重表与 INV-AA-2 的冲突（契约问题，已登记）**：05 篇 §7.2 的 INV-AA-2
 *      要求"水平边落在像素中间时覆盖率为 0 或 255"，但水平边落在像素正中时其
 *      几何覆盖率就是 50%（=128），这是数学事实；而"前缀和恰为 128"与"权重
 *      严格递减"在数学上互斥（可证：严格递减要求 w0>w1>w2>w3 且 w0+w1=128，
 *      推出 w0=w2、w1=w3，与严格递减矛盾）。故本实现以公共头的两条明文不变式
 *      （和为 256、逐行递减）为准，INV-AA-2 的表述需主智能体裁定。
 *
 *      **覆盖率累加必须钳到 255**：256 在 8 bit 下会回绕成 0，纯覆盖像素的
 *      alpha 变成 0 ⇒ 出现可见空洞（05 篇 §6.4 INV-3）。钳位公式与 tiny-skia 的
 *      `catch_overflow` 同构：`a - (a >> 8)`。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、draw/aa
 *  导出:   XgAA_*、XgAlpha_*
 *  不变量: 子扫描线权重之和恒为 256；XgAlpha_CatchOverflow(256) == 255
 *  线程:   immutable（纯查表，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L2 绘制与几何真实实现）
 *============================================================================*/
#include "XGUI/Draw/AA.h"

namespace {

/**
 * 子扫描线权重表（4 条 Y 子扫描线）。
 *
 * 逐行递减、总和 256；相邻行差 8（1/32），实现错位补偿（05 篇 §7.2 INV-AA-1）。
 */
const uint8_t kSubsampleWeights[XG_AA_SUBSAMPLE_COUNT] = {76, 68, 60, 52};

}  // namespace

extern "C" {

XgStatus XgAA_QuerySubsampleWeights(uint8_t* weights) {
    if (weights == nullptr) {
        return XG_BAD_PARAM;
    }
    for (uint32_t i = 0; i < XG_AA_SUBSAMPLE_COUNT; ++i) {
        weights[i] = kSubsampleWeights[i];
    }
    return XG_OK;
}

uint8_t XgAlpha_CatchOverflow(uint16_t a) {
    if (a > 256u) {
        return 255u;
    }
    /* 与 tiny-skia 的 catch_overflow 同构：256 → 255，255 → 255 */
    return static_cast<uint8_t>(a - (a >> 8));
}

uint8_t XgAlpha_Compose(uint8_t src, uint8_t dst) {
    /* 源在目标之上的覆盖率合成：αo = αs + αb·(1−αs) */
    const uint32_t inv = 255u - static_cast<uint32_t>(src);
    const uint32_t contrib = (static_cast<uint32_t>(dst) * inv + 127u) / 255u;
    const uint32_t sum = static_cast<uint32_t>(src) + contrib;
    if (sum > 255u) {
        return 255u;
    }
    return static_cast<uint8_t>(sum);
}

}  // extern "C"
