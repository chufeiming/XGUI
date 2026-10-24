/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FlexWrap.h
 *  模块:   layout（L6 布局） / internal（Flex 折行的行盒切分规则）
 *  职责:   Flex 换行（`XG_FLEX_WRAP_*`）的**行盒切分规则**（度量与布置共用一份）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **折行点只在"逻辑主轴"上判定**：行盒的切分以"距**逻辑起边**的距离"为口径
 *      （与 `placeFlex` 的 `d` 同一空间）⇒ 摆放阶段的镜像（08 篇 §8）只作用在
 *      **结果坐标**上 ⇒ 不会出现"折行点被翻两次"的**双镜像**。
 *
 *      **切分规则（贪心，与 CSS `flex-wrap` 同形）**：当前行放得下就放，放不下就
 *      换行；**行首项永远留在本行**（单项比容器还宽时允许它溢出，而不是死循环）。
 *      行的主轴内容尺寸 = Σ 子项基准尺寸 + 行内间隙；行的交叉轴尺寸 = 该行子项
 *      交叉尺寸的最大值。**度量阶段与布置阶段用同一份规则**（本文件）——但
 *      **规则共享只是必要条件，不是充分条件**：两阶段还必须收到**同一个可用
 *      主轴尺寸**（度量按调用方给的可用尺寸、布置按容器自身尺寸 ⇒ 两者不等时
 *      "有几行"仍会漂）⇒ 布置完成后容器按**自身尺寸**重新度量（同一约束 ⇒
 *      同一行盒切分）⇒ 容器自报的度量盒必然装得下实际内容。
 *
 *      ⚠ **本文件只定义"怎么切行"，不定义"RTL 下折在哪里"**：08 篇 §13.3.2 明写
 *      「RTL 下的折行点未定义」⇒ 折行**只在 LTR 生效**（由调用方判方向），RTL 的
 *      折行点**未闭合**（已登记为未闭合项，不在此处自行定义）。
 *------------------------------------------------------------------------------
 *  依赖:   无（纯算法：只用标准库容器与标量，不依赖任何公共头）
 *  导出:   FlexLine、flexBreakLines
 *  不变量: 行盒首尾相接、覆盖全部子项且不重叠；每个行盒的子项数 ≥ 1；
 *          行盒的主轴内容尺寸 ≥ 0、交叉轴尺寸 ≥ 0
 *  线程:   immutable（纯函数，无共享可变状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（L6：Flex 换行落地 —— 度量与布置共用一份折行规则）
 *      2026-10-24  rev2  **盒头订正**：「共用规则 ⇒ 不漂移」是**未兑现的保证**
 *                       （规则共享只是必要条件）⇒ 改为「共用规则 ＋ 两阶段同源
 *                       输入」的表述；**折行规则本身逐字节未变**。
 *============================================================================*/
#ifndef XGUI_LAYOUT_INTERNAL_FLEXWRAP_H
#define XGUI_LAYOUT_INTERNAL_FLEXWRAP_H

#include <stddef.h>

#include <vector>

namespace xgui {
namespace layout {

/// 一个行盒（折行后的一"行"/一"列"）。
struct FlexLine {
    size_t begin = 0u;   ///< 行首子项下标（在被摆放序列中的下标）
    size_t count = 0u;   ///< 行内子项数
    float  main  = 0.0f; ///< 行的主轴内容尺寸（Σ 子项基准尺寸 + 行内间隙）
    float  cross = 0.0f; ///< 行的交叉轴尺寸（行内子项交叉尺寸的最大值）
};

/// 按贪心规则把子项序列切成行盒（**Flex 折行的唯一规则来源**）。
///
/// @param[in]  baseMain 各子项的**主轴基准尺寸**（basis 或已度量尺寸）。
/// @param[in]  crossSize 各子项的**交叉轴尺寸**（用于定行的交叉尺寸）。
/// @param[in]  gap      主轴上相邻子项之间的间隙。
/// @param[in]  availMain 容器在主轴上的可用尺寸（≤ 0 ⇒ 视作"无界"⇒ 不折行）。
/// @param[out] out      行盒序列（覆盖写出）。
/// @note **行首项永远留在本行**：单项比容器还宽时它溢出，而不是把它推到下一行
///       再溢出（否则会出现"永远放不下"的空行）。
inline void flexBreakLines(const std::vector<float>& baseMain,
                           const std::vector<float>& crossSize,
                           float gap,
                           float availMain,
                           std::vector<FlexLine>& out) {
    out.clear();
    const size_t count = baseMain.size();
    if (count == 0u) {
        return;
    }
    FlexLine cur;
    cur.begin = 0u;
    for (size_t i = 0u; i < count; ++i) {
        const bool lineEmpty = (cur.count == 0u);
        const float need = lineEmpty ? baseMain[i] : (gap + baseMain[i]);
        const bool overflow = (!lineEmpty && availMain > 0.0f && (cur.main + need) > availMain);
        if (overflow) {
            out.push_back(cur);
            cur = FlexLine();
            cur.begin = i;
            cur.main = baseMain[i];
        } else {
            cur.main += need;
        }
        cur.count += 1u;
        if (i < crossSize.size() && crossSize[i] > cur.cross) {
            cur.cross = crossSize[i];
        }
    }
    out.push_back(cur);
}

}  // namespace layout
}  // namespace xgui

#endif /* XGUI_LAYOUT_INTERNAL_FLEXWRAP_H */
