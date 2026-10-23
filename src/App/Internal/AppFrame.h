/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppFrame.h
 *  模块:   app（L9 应用与扩展） / internal（层内帧循环契约）
 *  职责:   L9 应用帧循环的层内契约：帧图、帧步骤表（可注入）、帧统计与帧钩子
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **帧循环是「求解 → 回写 → 绘制」的生产调用方**（缺口 D-16 / D-13）：
 *      `XgLayout_Solve()` 的调用方此前**只有测试**，`XgWidgetCore_Arrange`
 *      （控件 bounds 的**唯一**写入者）在生产路径**零调用** ⇒ 公共面「样式 → 绘制」
 *      链**结构性不可达**。本头定义的帧循环把四步串成一条**生产路径**：
 *      ① `XgLayout_Arrange`（给容器可用空间）→ ② `XgLayout_Solve`（求几何）→
 *      ③ `XgWidget_SyncLayoutGeometry`（回写 bounds）→ ④ `XgWidget_PaintTree`（出像素）。
 *      ⚠ ② 与 ③ **必须成对**：只 ② 不 ③ ⇒ 几何算出来没人用；只 ③ 不 ② ⇒ 写进
 *      控件 bounds 的是上一次的旧几何。① 不是可选项：容器可用空间为 0 时，求解
 *      出的子项几何恒为 0 ⇒ 与"没求解"等价。
 *
 *      **步骤可注入 ⇒ 编排性质可独立验证**：帧循环只做**调用与编排**，**不复制**
 *      求解逻辑（求解器在 L6）。步骤表 `XgAppFrameOps` 允许注入替身 ⇒ 单元测试
 *      能断言"② 失败则 ③ 不执行""③ 失败则 ④ 不执行""失败码逐位上报"等**编排
 *      性质**，而不依赖 L7 的几何桥是否已落地。
 *
 *      **失效传播与重绘调度**：内容变化走 `XgI_AppFrame_Invalidate` ⇒ 它同时做
 *      两件事：调 `XgLayout_Invalidate`（沿父链向上标记脏）与置位帧图的 dirty
 *      标志。帧循环**只在 dirty 时**才真正跑四步 ⇒ 不脏的帧是**空转**（计一次
 *      skipped），避免事件空转时反复求解。
 *      **区分"内容脏"与"区域脏"**（07 篇 §3.3）：内容脏（内容/几何变了）⇒ 下一帧
 *      **重排 + 重绘**；区域脏（只画、几何没变）⇒ 下一帧**只重绘** ⇒ ②③ 必须
 *      成对 ⇒ 一并跳过 ⇒ 不为一次纯重绘重跑整棵布局求解。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect（仅本层可见）
 *  导出:   XgAppFrameOps、XgAppFrameGraph、XgAppFrameStats、XgI_AppFrameHook、
 *          XgI_AppFrame_*
 *  不变量: 帧步骤严格按 arrange→solve→sync→paint 顺序；任一步失败即**中止**
 *          （后续步骤不执行）并返回**该步的原始错误码**（不吞、不改写）；
 *          "只重绘"时 arrange/solve/sync **一律不执行**（②③ 成对）
 *  线程:   thread-affine（帧图归属应用实例的亲和线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（L9 应用帧循环的层内契约：帧图/步骤表/统计/帧钩子）
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_APPFRAME_H
#define XGUI_APP_INTERNAL_APPFRAME_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ⚠ **几何桥的弱引用**（`XgWidget_SyncLayoutGeometry`，批次 4 冻结的公共导出）：
 *
 *   它的实现由 L7 组员在途交付。在此之前它**可能没有链接期符号**——骨架期桩
 *   曾被编成独立归档，而该归档不被任何可执行文件链接（实测：pristine HEAD 的
 *   链接行里根本没有它）⇒ 对它做**强引用**会让 `src/App` 的生产调用方
 *   **链接失败**，从而打断全仓构建。
 *   ⇒ 故此处用**弱符号**引用：符号不存在时地址为 NULL，帧循环据此**如实**返回
 *   `XG_NOT_IMPLEMENTED`（"能力缺失"，MILD 级），**不吞、不伪成功**；符号存在
 *   （桩已并入层库，或真实实现已落地）时**自动绑定** ⇒ 切换**零改动**。
 *   ⚠ 弱声明必须**先于**公共头的普通声明 ⇒ 本头**不**包含 Widget.h，由实现
 *      文件在本头之后才包含公共头（见 AppFrame.cpp 的包含顺序）。 */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak)) XgStatus XgWidget_SyncLayoutGeometry(XgWidget container, XgLayout layout);
#endif

/**
 * 帧循环的步骤表（**可注入** ⇒ 编排顺序与错误传播可独立验证）。
 *
 * 说明：四个槽位都是**函数指针** ⇒ 单元测试可注入替身，从而在不依赖 L7 几何桥
 * 是否已落地的前提下，断言"某一步失败 ⇒ 后续步骤不执行"这类**编排性质**。
 * `arrange` 允许为 NULL（宿主已自行分配过可用空间时跳过）。
 */
typedef struct XgAppFrameOps {
    XgStatus (*arrange)(XgLayout layout, XgWidget container, const XgRectF* rect);
    XgStatus (*solve)(XgLayout layout, XgHandle container, int32_t* outUnsatisfied);
    XgStatus (*sync)(XgWidget container, XgLayout layout);
    XgStatus (*paint)(XgWidget root, void* cmdSink, const XgRectI* viewport);
} XgAppFrameOps;

/// 帧图（挂在应用实例槽位上；宿主可见的那部分状态）
typedef struct XgAppFrameGraph {
    XgWidget root;        ///< 控件树根（borrowed：句柄，不转移所有权）
    XgLayout layout;      ///< 布局器（borrowed：句柄，不转移所有权）
    void*    cmdSink;     ///< 绘制命令接收器（**borrowed**：随宿主失效）
    XgRectF  container;   ///< 容器可用空间（父坐标系）
    XgRectI  viewport;    ///< 视口（设备空间）
    bool     hasViewport; ///< 是否显式给了视口（false ⇒ 绘制用根控件自身几何）
    bool     attached;    ///< 是否已挂载帧图
    bool     dirty;       ///< 是否需要出帧（重绘或重排 + 重绘）
    bool     repaintOnly; ///< dirty 为真时是否**只重绘**（几何没变 ⇒ 不重排）
    uint64_t frames;      ///< 已完成的帧数
    uint64_t layoutPasses;///< 布局求解次数
    uint64_t syncPasses;  ///< 几何回写次数
    uint64_t paintPasses; ///< 绘制次数
    uint64_t skipped;     ///< 不脏而被跳过的帧数
    uint64_t errors;      ///< 帧步骤失败次数
    int32_t  lastUnsatisfied; ///< 最近一次求解的未满足软约束数
    XgStatus lastStatus;  ///< 最近一次帧步骤的返回码
} XgAppFrameGraph;

/// 帧统计（只读快照；失败时不写）
typedef struct XgAppFrameStats {
    uint64_t frames;
    uint64_t layoutPasses;
    uint64_t syncPasses;
    uint64_t paintPasses;
    uint64_t skipped;
    uint64_t errors;
    int32_t  lastUnsatisfied;
    XgStatus lastStatus;
} XgAppFrameStats;

/// 层内帧钩子（挂在事件循环上；空闲时出帧）
typedef XgStatus (*XgI_AppFrameHook)(XgHandle user);

/**
 * @brief 取生产用的真实步骤表（arrange→solve→sync→paint）。[INTERNAL]
 * @return 静态步骤表指针（**借用视图**：禁止释放）。
 * @note `sync` 槽位调 `XgWidget_SyncLayoutGeometry`（批次 4 冻结的公共导出）；
 *       该导出尚未落地时它恒返回 `XG_NOT_IMPLEMENTED` ⇒ 帧循环**如实上报**该码，
 *       **不吞、不改写**（"能力缺失"是 MILD 级，调用方据此跳过该路径）。
 */
const XgAppFrameOps* XgI_AppFrame_RealOps(void);

/**
 * @brief 层内：给应用实例挂载帧图。[INTERNAL]
 * @param[in] app       应用实例句柄。
 * @param[in] root      控件树根（不可空）。
 * @param[in] layout    布局器（不可空）。
 * @param[in] cmdSink   绘制命令接收器（**borrowed**：不可空）。
 * @param[in] container 容器可用空间（可空 ⇒ 用零矩形）。
 * @param[in] viewport  视口（可空 ⇒ 绘制时用根控件自身几何）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM     参数非法。
 * @retval XG_STALE_HANDLE  句柄悬空。
 * @retval XG_WRONG_THREAD  当前线程不是应用实例的亲和线程。
 * @note 挂载后帧图为 **dirty** ⇒ 第一帧必然出。
 */
XgStatus XgI_AppFrame_Attach(XgApplication app, XgWidget root, XgLayout layout, void* cmdSink,
                             const XgRectF* container, const XgRectI* viewport);

/**
 * @brief 层内：摘下应用实例的帧图。[INTERNAL]
 * @param[in] app 应用实例句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 当前线程不是应用实例的亲和线程。
 * @retval XG_NOT_FOUND   本实例没有挂载帧图。
 */
XgStatus XgI_AppFrame_Detach(XgApplication app);

/**
 * @brief 层内：内容变化 ⇒ 失效传播 + 置脏。[INTERNAL]
 * @param[in] app    应用实例句柄。
 * @param[in] widget 内容或几何发生变化的控件（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄或 widget 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 当前线程不是应用实例的亲和线程。
 * @retval XG_NOT_FOUND   本实例没有挂载帧图。
 * @note 失败时**不置脏**（失败不写出参的同族纪律：状态不半写）。
 * @note `XgLayout_Invalidate` 的返回码**原样上报**（例如父链成环 ⇒
 *       `XG_LAYOUT_DEPTH_LIMIT`）。
 * @note 这是"**内容脏**"⇒ 下一帧**重排 + 重绘**（07 篇 §3.3）。
 */
XgStatus XgI_AppFrame_Invalidate(XgApplication app, XgWidget widget);

/**
 * @brief 层内：整棵帧图置脏（内容变了但不知道改了谁）。[INTERNAL]
 * @param[in] app 应用实例句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_NOT_FOUND   本实例没有挂载帧图。
 * @note 同 `XgI_AppFrame_Invalidate`："**内容脏**"⇒ 重排 + 重绘。
 */
XgStatus XgI_AppFrame_InvalidateAll(XgApplication app);

/**
 * @brief 层内：只请求重绘（几何没变，不重排）。[INTERNAL]
 * @param[in] app 应用实例句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_NOT_FOUND 本实例没有挂载帧图。
 * @note 这是"**区域脏**"（07 篇 §3.3）⇒ 下一帧**只跑绘制**；arrange/solve/sync
 *       **一律不执行**（②③ 必须成对 ⇒ 一并跳过）。
 * @note 优先级：随后的 `Invalidate`（内容脏）会**覆盖**本请求 ⇒ 重排 + 重绘。
 */
XgStatus XgI_AppFrame_RequestPaint(XgApplication app);

/**
 * @brief 层内：跑**一帧**（求解 → 回写 → 绘制）。[INTERNAL]
 * @param[in]  app 应用实例句柄。
 * @param[in]  ops 步骤表（可空 ⇒ 用生产用的真实步骤表）。
 * @param[out] out  帧统计输出（可空；失败时**不写**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    app 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 当前线程不是应用实例的亲和线程。
 * @retval XG_NOT_FOUND   本实例没有挂载帧图。
 * @note **失败即中止**：某一步失败 ⇒ 后续步骤**不执行**，并返回**该步的原始
 *       错误码**（逐位相等，不改写、不吞掉）⇒ 调用方可据此判断是哪一环坏了。
 * @note 不脏时**空转**：返回 XG_OK 且四步**一步都不执行**（计入 skipped）。
 * @note "只重绘"时（`XgI_AppFrame_RequestPaint`）arrange/solve/sync **不执行**
 *       ⇒ 只跑绘制（几何没变，不重排）。
 */
XgStatus XgI_AppFrame_Step(XgApplication app, const XgAppFrameOps* ops, XgAppFrameStats* out);

/**
 * @brief 层内：取帧统计。[INTERNAL]
 * @param[in]  app 应用实例句柄。
 * @param[out] out 统计输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 当前线程不是应用实例的亲和线程。
 */
XgStatus XgI_AppFrame_AskStats(XgApplication app, XgAppFrameStats* out);

/**
 * @brief 层内：事件循环空闲时挂载的帧钩子。[INTERNAL]
 * @param[in] user 应用实例句柄（`XgHandle` 值）。
 * @return XgStatus 成功返回 XG_OK；未挂载帧图返回 XG_NOT_FOUND。
 * @note 帧失败**不改**事件循环的返回码（循环的公共契约只认 XG_OK / XG_TIMEOUT /
 *       XG_WRONG_THREAD）⇒ 失败事实记在帧统计的 `lastStatus` / `errors` 里，
 *       **不静默**。
 */
XgStatus XgI_AppFrame_Hook(XgHandle user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_APPFRAME_H */
