/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Layout.h
 *  模块:   layout（L6 布局） / layout（两阶段协议、布局对象与脏标记）
 *  职责:   Measure/Arrange 两阶段协议的公开入口、布局对象与子树级失效接口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Measure 与 Arrange 拆成两阶段，是本引擎最关键的结构性决定**
 *      （08 篇 §2）：Measure 回答"在给定可用空间下我想要多大"，Arrange 回答
 *      "拿到最终矩形后把子树摆进去"。GTK4 的 `size_allocate()` 把两件事合在
 *      一起，导致**测量结果无法缓存**——每次分配都要重算。拆开后，Measure
 *      可按 (控件句柄, 可用宽, 可用高, 模式, 度量版本号) 缓存（08 篇 §6.1），
 *      改一个叶子的文本只需重测该叶子到根的路径。
 *
 *      **失效是子树级的，不做细粒度部分重测**（08 篇 §6.2）：细粒度部分重测
 *      （如"只重算这一个子行的宽度"）在 CSS Grid 里是真实优化，但复杂度极高。
 *      本引擎采用**正确的粗粒度**——在典型 UI 规模下足够，且实现简单 ⇒ 更少
 *      bug。若性能实测表明它成为瓶颈（13 篇 `bench_layout` 套件），再引入
 *      细粒度失效。**先测量再优化**是 13 篇 §6 的纪律。
 *
 *      **深度上限是硬约束**（08 篇 §9）：布局树深度由用户数据决定，递归遍历
 *      会爆栈。求解与遍历一律显式栈，超限返回 `XG_LAYOUT_DEPTH_LIMIT`，
 *      **不静默截断**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect（仅允许向下依赖）
 *  导出:   XgMeasureMode、XgMeasureResult、XgLayoutStats、XgLayoutTrace、
 *          XgLayoutDirection、XgLayout_*、XG_LAYOUT_DEPTH_MAX
 *  不变量: 同一控件的 Measure 缓存键含度量版本号，版本号递增即缓存失效；
 *          XgLayout_Invalidate 只影响该控件到根的路径，不影响兄弟子树
 *  线程:   thread-affine（布局对象绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *      2026-10-20  rev2  追加 XgLayout_AskGeometry（L6→L7 的几何回读口；
 *                       没有它 L6 算出的矩形只能看文本 ⇒ L6/L7 无法闭环）
 *                       并补 XgLayout_Invalidate 的深度限额说明
 *      2026-10-21  rev3  订正 XgLayout_AskGeometry 的子项措辞：原写"须在该布局的
 *                       约束图里"**不准确**——Flex/Grid 的子项由布局管理器登记
 *                       （SetItem / Attach），不在约束图里 ⇒ 按该措辞实现会让
 *                       AskGeometry 对 Flex/Grid 永远返回 XG_NOT_FOUND。
 *                       （**零 ABI 改动**的注释订正同样要留版本记录）
 *      2026-10-22  rev4  追加 XgLayoutTrace 与 XgLayout_AskTrace（**单次求解**的
 *                       传播轨迹读回口；XgLayoutStats 只是**跨求解的累计量**，回答不了
 *                       "这一次求解传播了几步"⇒ 08 篇 §3.4 的可解释性缺一个读回口）
 *      2026-10-23  rev5  **批次 5 公共面冻结 B5-2/B5-3**：追加 `XgLayoutDirection`
 *                       ＋ `XgLayout_SetDirection`/`AskDirection`（逻辑方向 ⇒ RTL
 *                       镜像的公共入口，08 篇 §8）与 `XgLayout_SetAbsolute`/
 *                       `AskAbsolute`/`ClearAbsolute`（绝对定位的公共入口）。
 *                       **纯追加**，不改任何既有签名 ⇒ ABI 只增不减。
 *      2026-10-23  rev6  **注释级订正**（零 ABI 改动）：`XgLayout_SetAbsolute` 的
 *                       `@note` 补明"**矩形是物理坐标、不随布局方向（RTL）翻转**；
 *                       逻辑方向只作用于流式与锚定"——08 篇 §13.3.2 的边界裁定。
 *============================================================================*/
#ifndef XGUI_LAYOUT_LAYOUT_H
#define XGUI_LAYOUT_LAYOUT_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 布局树最大深度（显式栈容量上限；超出即拒绝求解）[STABLE]
#define XG_LAYOUT_DEPTH_MAX 1000

/// 度量模式（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgMeasureMode {
    XG_MEASURE_PREFERRED = 0,  ///< 首选尺寸（默认）
    XG_MEASURE_MINIMUM   = 1   ///< 最小尺寸（不可再压缩的下界）
} XgMeasureMode;

/// 度量结果（Measure 的输出）[STABLE]
typedef struct XgMeasureResult {
    float width;    ///< 宽度（逻辑像素；widget 单位）
    float height;   ///< 高度（逻辑像素；widget 单位）
    float baseline; ///< 基线（相对内容顶边；-1 表示无基线）
} XgMeasureResult;

/// 布局器统计（可观测性）[STABLE]
typedef struct XgLayoutStats {
    int64_t measureCount;   ///< 累计 Measure 调用次数
    int64_t arrangeCount;   ///< 累计 Arrange 调用次数
    int64_t cacheHitCount;  ///< Measure 缓存命中次数
    int64_t solveCount;     ///< 累计约束求解次数
    int64_t invalidatedCount;///< 累计失效标记次数
    int64_t unsatisfiedCount;///< 求解后仍未满足的软约束数
} XgLayoutStats;

/**
 * 单次求解的传播轨迹统计（可解释性；08 篇 §3.4）。[STABLE]
 *
 * @note **语义严格对应实现**：求解器是"拓扑排序 + 传播 + 自由度填充"（08 篇 §3.4），
 *   传播分**两段**（硬约束传播 / 软约束传播），**各是一趟**（实现里**没有**多轮迭代）
 *   ⇒ 判据里的"迭代次数"对应 `variableCount`（参与求解的变量数），
 *   "传播步数"对应 `propagationSteps`（传播中被确定的变量数）。
 */
typedef struct XgLayoutTrace {
    int32_t variableCount;     ///< 参与本次求解的变量数（拓扑序节点数 × 2 轴）
    int32_t propagationSteps;  ///< 传播中被确定的变量数（硬+软两段合计）
    int32_t droppedSoftCount;  ///< 被放弃的软约束数（= 未满足数）
} XgLayoutTrace;

/**
 * @brief 测量控件在给定可用空间下的期望尺寸。[STABLE]
 * @param[in]  layout     布局对象句柄。
 * @param[in]  widget     被测量的控件句柄。
 * @param[in]  availWidth 可用宽度（逻辑像素；负值表示无界）。
 * @param[in]  availHeight 可用高度（逻辑像素；负值表示无界）。
 * @param[in]  mode       度量模式（首选 / 最小）。
 * @param[out] out        度量结果（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM     out 为空，或 widget/layout 无效。
 * @retval XG_STALE_HANDLE   句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD   对象不属于当前线程。
 * @retval XG_LAYOUT_DEPTH_LIMIT 布局树深度超出限额。
 * @note 结果按 (控件, 可用宽高, 模式, 度量版本号) 缓存（08 篇 §6.1）。
 * @warning 调用方不得在测量过程中修改被测控件的度量相关属性。
 * @see XgLayout_Arrange()
 */
XgStatus XgLayout_Measure(XgLayout layout, XgHandle widget,
                          float availWidth, float availHeight,
                          XgMeasureMode mode, XgMeasureResult* out);

/**
 * @brief 把控件子树布置到给定的最终矩形。[STABLE]
 * @param[in] layout 布局对象句柄。
 * @param[in] widget 被布置的控件句柄。
 * @param[in] rect   最终矩形（用户坐标；尺寸恒非负）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget/layout 无效或 rect 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_LAYOUT_CYCLE 约束图存在环。
 * @retval XG_LAYOUT_INFEASIBLE 硬约束互斥，无法满足。
 * @note Arrange **不缓存**（08 篇 §6.3）但**无分配**——只写子控件的矩形字段。
 * @warning 矩形使用**父坐标系**（即"容器自身矩形所在的那个空间"：子项矩形 ＝
 *          容器矩形原点 ＋ 相对偏移）⇒ 与控件层的分配矩形**同空间**；
 *          跨坐标系换算由调用方负责。
 * @see XgLayout_Measure()
 */
XgStatus XgLayout_Arrange(XgLayout layout, XgHandle widget, const XgRectF* rect);

/**
 * @brief 标记控件及其到根的路径为脏（子树级失效）。[STABLE]
 * @param[in] layout 布局对象句柄。
 * @param[in] widget 内容或几何发生变化的控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   widget/layout 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 失效**沿父链向上传播**（08 篇 §6.2）：祖先的尺寸可能依赖该控件。
 * @warning 本接口**不触发立即求解**；求解在下一帧的布局阶段统一进行。
 * @note 父链**成环**时传播会超出深度限额 ⇒ 返回 `XG_LAYOUT_DEPTH_LIMIT`
 *       （**不静默截断**——截断会让上层以为失效已传播到位）。
 * @see XgLayout_Solve()
 */
XgStatus XgLayout_Invalidate(XgLayout layout, XgHandle widget);

/**
 * @brief 求解指定容器的约束子图并布置其子节点。[STABLE]
 * @param[in]  layout   布局对象句柄。
 * @param[in]  container 容器控件句柄。
 * @param[out] outUnsatisfied 未满足的软约束数量（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   container/layout 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_LAYOUT_CYCLE 约束图存在环（诊断中给出环上的控件路径）。
 * @retval XG_LAYOUT_INFEASIBLE 硬约束互斥。
 * @note 求解算法为"拓扑排序 + 传播 + 自由度填充"（08 篇 §3.4），**非通用 LP**——
 *       传播法给出**具体哪个约束被放弃**，可解释性是可诊断性的前提。
 * @see XgLayout_Invalidate()
 */
XgStatus XgLayout_Solve(XgLayout layout, XgHandle container, int32_t* outUnsatisfied);

/**
 * @brief 取布局器统计信息。[STABLE]
 * @param[out] out 统计快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 纯查询，无副作用；用于 13 篇基准与诊断。
 * @see XgLayoutStats
 */
XgStatus XgLayout_AskStats(XgLayout layout, XgLayoutStats* out);

/**
 * @brief 取**最近一次求解**的传播轨迹统计。[STABLE]
 * @param[in]  layout 布局对象句柄。
 * @param[out] out    轨迹统计（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   out 为空，或 layout 无效。
 * @retval XG_STALE_HANDLE 布局对象悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 从未求解过时**返回全 0**（不是错误）；每次 `XgLayout_Solve()` 开始时**清零重计**。
 * @note **失败路径的口径**（2026-10-22 负责人裁定，零 ABI 改动）：求解失败
 *       （`XG_LAYOUT_CYCLE` / `XG_LAYOUT_INFEASIBLE`）时，**已发生的部分保留**——
 *       `variableCount` = 已建图的规模、`propagationSteps` = 中断前已完成的步数、
 *       `droppedSoftCount` = 0 ⇒ **不是全 0**；失败事实以 `XgLayout_Solve()` 的
 *       返回码为准，轨迹**不代替**错误码。选此口径的理由：残缺轨迹对**可解释性**
 *       （08 篇 §3.4「哪个约束没满足、为什么」）有诊断价值，抹成全 0 会丢掉它。
 * @see XgLayout_Solve()
 */
XgStatus XgLayout_AskTrace(XgLayout layout, XgLayoutTrace* out);

/**
 * @brief 导出布局树与约束图的可读转储（调试用）。[STABLE]
 * @param[in]  layout   布局对象句柄。
 * @param[in]  container 容器控件句柄。
 * @param[out] buf      接收转储文本的缓冲区（可空，仅查询长度）。
 * @param[in]  cap      缓冲区容量（字节）。
 * @param[out] outBytes 所需字节数（不含结尾 NUL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM layout/container 无效。
 * @retval XG_OVERFLOW  容量不足（**已写入需求数**；buffer 内容不可依赖）。
 * @note 转储为 UTF-8 文本，用于排障与自动化差分测试。
 * @see XgLayout_Solve()
 */
XgStatus XgLayout_Dump(XgLayout layout, XgHandle container,
                        char* buf, int32_t cap, int32_t* outBytes);

/**
 * @brief 读回某子控件被布置后的矩形。[STABLE]
 * @param[in]  layout 布局对象句柄。
 * @param[in]  child  子控件句柄（须是**该布局管辖的子项**：由布局管理器登记
 *                 的子项〔Flex 的 SetItem / Grid 的 Attach〕，或绑定容器的
 *                 **约束图**里登记的子项〔Stack 只有这一来源〕）。
 * @param[out] out    矩形（失败时**不写**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    layout/out 无效。
 * @retval XG_STALE_HANDLE 布局对象悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   child 不在该布局的约束图里，或**尚未被布置**。
 * @note 坐标系与 `XgLayout_Arrange()` 一致 ⇒ 读回值与 Arrange 写入的**逐位相同**
 *       （不是"近似相同"：上层据此摆放子控件，必须精确）。
 * @warning 本接口是 L6 与 L7 之间**唯一**的几何回读口——没有它，L6 算出的矩形
 *          只能从 `XgLayout_Dump()` 的文本里看 ⇒ L6/L7 无法闭环。
 */
XgStatus XgLayout_AskGeometry(XgLayout layout, XgHandle child, XgRectF* out);

/// 布局逻辑方向（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgLayoutDirection {
    XG_LAYOUT_DIRECTION_LTR = 0,  ///< 从左到右：START=左，END=右
    XG_LAYOUT_DIRECTION_RTL = 1   ///< 从右到左：START=右，END=左
} XgLayoutDirection;

/**
 * @brief 设置布局的逻辑方向。[STABLE]
 * @param[in] layout 布局对象句柄。
 * @param[in] dir    逻辑方向。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    layout 无效，或 dir 不是合法枚举值。
 * @retval XG_STALE_HANDLE 布局对象悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **方向只改变"逻辑边"的解释，不改变任何既有数据**（08 篇 §8）：约束图里
 *       的边写的是 `START`/`END`（**逻辑边**）而不是 `LEFT`/`RIGHT` ⇒ 方向翻转时
 *       **约束本身不用重写**，只有求解时"起止"的物理含义翻转。
 * @note 方向只影响**水平轴**；垂直轴的 START=上、END=下恒定。
 * @note 方向**不是**"把所有东西镜像"：数值、图标、时间、路径**不镜像**（那是内容
 *       不是布局）；字符级镜像由文本层（BiDi）处理 ⇒ 两层都做就是双重镜像。
 * @note 设置方向**不立即求解**；求解由 `XgLayout_Solve()` 统一触发。
 * @see XgLayout_AskDirection()
 * @see XgLayout_Solve()
 */
XgStatus XgLayout_SetDirection(XgLayout layout, XgLayoutDirection dir);

/**
 * @brief 查询布局的逻辑方向。[STABLE]
 * @param[in]  layout 布局对象句柄。
 * @param[out] out    逻辑方向（失败时**不写**；从未设置过时为 LTR）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    layout/out 无效。
 * @retval XG_STALE_HANDLE 布局对象悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgLayout_SetDirection()
 */
XgStatus XgLayout_AskDirection(XgLayout layout, XgLayoutDirection* out);

/**
 * @brief 把某个子节点设为**绝对定位**（不参与流式排列）。[STABLE]
 * @param[in] layout 布局对象句柄。
 * @param[in] child  子节点控件句柄。
 * @param[in] rect   目标矩形（父坐标系；不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    layout/child/rect 无效（rect 为空，或宽高为负）。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **绝对定位的子项不参与流式排列**（不占位、不被 gap/track 影响），但**仍然
 *       是该布局的子项**（可被 `XgLayout_AskGeometry` 读回、可被绘制、可被遍历）。
 * @note 坐标系与 `XgLayout_AskGeometry()` 一致 ⇒ **父容器的坐标系**。
 * @note ⚠ **矩形是物理坐标**：它是宿主给的**绝对位置**，**不随布局方向（RTL）翻转**
 *       —— 逻辑方向只作用于**流式排列与锚定**。若随方向翻转，同一份矩形在
 *       LTR / RTL 下会指向**不同位置** ⇒ 破坏宿主的心智模型
 *       （08 篇 §13.3.2 的边界裁定）。
 * @note 绝对定位**优先于**流式排列与锚定属性：三者同时存在时以本接口为准。
 * @note 追加/修改属性**不立即求解**；求解由 `XgLayout_Solve()` 统一触发。
 * @see XgLayout_ClearAbsolute()
 * @see XgLayout_AskAbsolute()
 */
XgStatus XgLayout_SetAbsolute(XgLayout layout, XgHandle child, const XgRectF* rect);

/**
 * @brief 查询某个子节点的绝对定位矩形。[STABLE]
 * @param[in]  layout 布局对象句柄。
 * @param[in]  child  子节点控件句柄。
 * @param[out] out    矩形（失败时**不写**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    layout/child/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   该子节点**不是**绝对定位（未设置过，或已被清除）。
 * @see XgLayout_SetAbsolute()
 */
XgStatus XgLayout_AskAbsolute(XgLayout layout, XgHandle child, XgRectF* out);

/**
 * @brief 清除某个子节点的绝对定位（使其回到流式排列）。[STABLE]
 * @param[in] layout 布局对象句柄。
 * @param[in] child  子节点控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    layout/child 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   该子节点本来就不是绝对定位。
 * @see XgLayout_SetAbsolute()
 */
XgStatus XgLayout_ClearAbsolute(XgLayout layout, XgHandle child);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_LAYOUT_LAYOUT_H */
