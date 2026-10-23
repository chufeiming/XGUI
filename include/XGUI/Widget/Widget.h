/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Widget.h
 *  模块:   widget（L7 控件与样式） / widget（控件对象模型、生命周期与绘制契约）
 *  职责:   控件种类、生命周期状态、绘制契约与控件树的公开接口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **控件、绘制项、视图三类对象职责分离**（09 篇 §2.1）：`XgWidget` 是
 *      **交互与语义的载体**（可交互、可聚焦、进入 a11y 树）；`XgItem` 是
 *      **纯绘制节点**（无交互、无焦点、默认不进 a11y 树）；`XgView` 是
 *      **虚拟化数据视图**。分离的意义在于：GTK4 里画一条分隔线也必须造一个
 *      `GtkWidget`，它自动进入无障碍树、自动参与焦点遍历——**纯装饰被迫承担
 *      交互语义**。本引擎用 `XgItem` 明确表达"这只是一块像素"，让 a11y
 *      门禁的判定面从"全部绘制节点"缩到"交互节点"，**门禁成本降一个量级**。
 *
 *      **生命周期是显式的状态机**（09 篇 §2.4）：CREATED → ATTACHED →
 *      MEASURED → ARRANGED → RENDERED，销毁走 DEFERRED_DELETE → DESTROYED。
 *      状态存在的意义不是好看，而是让**每种状态的不变量可被断言**。
 *
 *      **删除是两段式的**（09 篇 §2.5）：**立即摘除**（从父链/焦点链/指针
 *      捕获/a11y 树摘除，用户看不到已删控件）+ **延迟释放**（在派发栈为空
 *      且不在绘制回调内的安全点真正释放）。Qt 的 `deleteLater` 全程延迟，
 *      删除后控件仍参与布局与绘制，表现为"点删除但按钮还闪一下"。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/class、draw/rect、layout/layout、
 *          widget/style、widget/a11y（仅允许向下依赖）
 *  导出:   XgWidgetKind、XgWidgetState、XgPaintCtx、XgWidgetPaintFn、
 *          XgWidgetMeasureFn、XgWidgetArrangeFn、XgWidgetHitFn、XgWidgetHooks、
 *          XgWidgetStats、XgWidget_*
 *  不变量: 控件至多一个父；父链无环（深度 <= XG_WIDGET_TREE_DEPTH_MAX）；
 *          DEFERRED_DELETE 态的控件已不在焦点链/指针捕获/a11y 树中
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *      2026-10-20  rev2  追加 XgWidget_PumpDeferredDeletes / XgWidget_Shutdown
 *                       （清偿 09 篇 §12.1 E2-1 ②④：延迟删除的安全点释放与
 *                       退出清扫原本只有层内入口，宿主无从触发 ⇒ 事实上的泄漏）
 *      2026-10-22  rev3  **批次 2 公共面冻结**（09 篇 §3.1.2）：
 *                      · B2-1 **契约澄清**（**注释级，零 ABI 破坏**）：
 *                        `XgPaintCtx.clip` 标注为**树空间**矩形；`XgWidgetPaintFn`
 *                        标注「回调在**控件自己的局部原点**作画」＋「不得自行平移」。
 *                      · B2-3 **追加** `XgPaintTreeOpts` ＋ `XgWidget_PaintTreeEx`
 *                        （带设备缩放的绘制入口 ⇒ 兑现 `XgPaintCtx.scale` 的公共面
 *                        承诺，缺口 D-08）；**不改任何既有签名**。
 *      2026-10-23  rev4  **批次 4 公共面冻结**（09 篇 §3.1.3）：
 *                      · B2-6 **追加** `XgWidget_SyncLayoutGeometry`（缺口 D-13/D-16）：
 *                        L6 算出的几何到 L7 控件 bounds 之间**缺一座桥** ⇒
 *                        `XgWidgetCore_Arrange`（bounds 的**唯一**写入者）在生产
 *                        路径上**零调用** ⇒ 控件 bounds 恒 0×0 ⇒ 默认绘制器在
 *                        "bounds 为零"处直接返回 ⇒ 公共面「样式 → 绘制」链
 *                        **结构性不可达**。本导出是那条链上唯一缺的一段。
 *                        **只新增一个导出，不改任何既有签名**。
 *      2026-10-23  rev5  **批次 6 公共面冻结**（18 篇 §2.3.4 议题四）：
 *                      · **追加** `XgWidget_SetBounds`（写控件分配矩形 ⇒ 根容器尺寸
 *                        的**公共来源**；所有权边界：**宿主写根、布局写子** ⇒ 受布局
 *                        管辖的子项会被下一次求解覆盖）；**不改任何既有签名**。
 *============================================================================*/
#ifndef XGUI_WIDGET_WIDGET_H
#define XGUI_WIDGET_WIDGET_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Class.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Style.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 控件树遍历最大深度（显式栈容量上限）[STABLE]
#define XG_WIDGET_TREE_DEPTH_MAX 1000

/// 控件种类（枚举值即 ABI，只追加不复用）[STABLE]
///
/// **这是 XGUI 的"常用组件库"清单**——对标 `QWidget` 家族与 `GtkWidget` 家族。
/// 分类如下（数值只追加，语义分组靠注释维护）：
///
/// | 类别 | 控件 |
/// |---|---|
/// | 基础 | LABEL BUTTON TOGGLE EDIT TEXT SLIDER PROGRESS IMAGE |
/// | 容器 | PANEL SCROLL STACK TABS SPLITTER |
/// | 选择 | COMBO LIST TREE TABLE VIEW |
/// | 导航外壳 | MENU TOOLBAR STATUSBAR TOOLTIP POPUP |
///
/// ⚠ **新增控件必须同时补三处**：本枚举、09 篇的控件清单表、14 篇的覆盖矩阵。
/// 漏补的后果是"控件存在但没有验收标准"——它会在覆盖矩阵里永远停在未开始。
typedef enum XgWidgetKind {
    XG_WIDGET_KIND_NONE   = 0,  ///< 未指定（不是任何 XgClass 的值）
    XG_WIDGET_KIND_CUSTOM = 1,  ///< 上层自定义控件
    /* ── 基础控件（2–12） ── */
    XG_WIDGET_KIND_LABEL  = 2,  ///< 文本标签
    XG_WIDGET_KIND_BUTTON = 3,  ///< 按钮
    XG_WIDGET_KIND_EDIT   = 4,  ///< 多行文本编辑
    XG_WIDGET_KIND_IMAGE  = 5,  ///< 静态图像
    XG_WIDGET_KIND_PANEL  = 6,  ///< 容器：只做布局，不产生交互事件
    XG_WIDGET_KIND_SCROLL = 7,  ///< 滚动容器
    XG_WIDGET_KIND_SLIDER = 8,  ///< 滑块
    XG_WIDGET_KIND_TOGGLE = 9,  ///< 开关/复选/单选
    XG_WIDGET_KIND_TEXT   = 10, ///< 单行文本输入
    XG_WIDGET_KIND_VIEW   = 11, ///< 虚拟化数据视图
    XG_WIDGET_KIND_IMMUTABLE = 12, ///< 种类不可更改（锁定后的控件）
    /* ── 容器（13–17） ── */
    XG_WIDGET_KIND_STACK    = 13, ///< 堆叠容器（一次只显示一个子项）
    XG_WIDGET_KIND_TABS     = 14, ///< 标签页容器
    XG_WIDGET_KIND_SPLITTER = 15, ///< 分割器（可拖动分隔条）
    /* ── 选择（16–20） ── */
    XG_WIDGET_KIND_COMBO    = 16, ///< 下拉组合框（可选 + 可编辑）
    XG_WIDGET_KIND_LIST     = 17, ///< 列表（单/多选）
    XG_WIDGET_KIND_TREE     = 18, ///< 树视图（层级，可展开折叠）
    XG_WIDGET_KIND_TABLE    = 19, ///< 表格（行列，支持排序）
    /* ── 导航与外壳（21–26） ── */
    XG_WIDGET_KIND_MENU      = 22, ///< 菜单（可独立弹出或挂在菜单栏下）
    XG_WIDGET_KIND_TOOLBAR   = 23, ///< 工具栏
    XG_WIDGET_KIND_STATUSBAR = 24, ///< 状态栏
    XG_WIDGET_KIND_TOOLTIP   = 25, ///< 工具提示
    XG_WIDGET_KIND_POPUP     = 26, ///< 弹出层（无边框临时窗口）
    /* ── 其它（27+） ── */
    XG_WIDGET_KIND_PROGRESS  = 27, ///< 进度条
    XG_WIDGET_KIND_SEPARATOR = 28, ///< 分隔线
    XG_WIDGET_KIND_KIND_COUNT = 29 ///< 控件种类总数（只追加）
} XgWidgetKind;

/// 控件生命周期状态（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgWidgetState {
    XG_WIDGET_STATE_CREATED         = 0,  ///< 已创建未挂载：无父、无尺寸、未参与任何遍历
    XG_WIDGET_STATE_ATTACHED        = 1,  ///< 已挂载：在树上，参与布局/命中/焦点链/a11y 树
    XG_WIDGET_STATE_MEASURED        = 2,  ///< 已测量：产出 min/natural 尺寸
    XG_WIDGET_STATE_ARRANGED        = 3,  ///< 已分配几何：bounds 有效且非负
    XG_WIDGET_STATE_RENDERED        = 4,  ///< 已向渲染层提交过绘制内容
    XG_WIDGET_STATE_DEFERRED_DELETE = 5,  ///< 已摘除待释放：已离开焦点链/捕获/a11y 树
    XG_WIDGET_STATE_DESTROYED       = 6   ///< 终态：槽位已释放
} XgWidgetState;

/// 绘制上下文（绘制回调的只读视图 + 追加能力）[STABLE]
typedef struct XgPaintCtx {
    int32_t        structSize;  ///< 结构大小（向前兼容守卫）
    void*          cmdSink;     ///< L4 绘制命令接收器（不透明句柄；类型由 07 篇收敛）
    const XgRectF* clip;        ///< 当前裁剪矩形（**树空间**；逻辑像素；借用视图）
    const XgStyleTable* style;  ///< 本控件编译后的样式属性表（借用视图；**仅在本次绘制回调内有效**，样式变更或控件解绑后即失效 ⇒ 不得跨帧持有）
    float          scale;       ///< 设备缩放（分数缩放时非整数）
    float          deviceScale; ///< 设备像素缩放（供像素对齐用）
} XgPaintCtx;

/**
 * @brief 控件绘制回调类型。[STABLE]
 * @param[in]  w    被绘制的控件句柄。
 * @param[out] ctx  绘制上下文（只读视图 + 追加能力）。
 * @param[in]  user 注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WIDGET_STATE_MUTATED 绘制回调内尝试修改状态（修改未生效）。
 * @note 回调在渲染层的绘制阶段被调用；它**不得**修改控件状态。
 * @note ⚠ **坐标空间（批次 2 公共面冻结 B2-1 澄清，09 篇 §3.1.2）**：
 *       **回调在「控件自己的局部原点」作画** —— 即回调提交的几何以**本控件的
 *       局部坐标**表达（控件盒的左上角为原点），**不是**画布原点、也不是树空间
 *       绝对坐标。引擎在**录制期**把非零偏移控件的几何按「父累计偏移 ＋ 自身
 *       bounds 原点」**平移**到树空间（`src/Widget/Internal/PaintSpace.h`）。
 *       ⇒ 宿主自定义 painter **不得**自己再做平移（否则**双重平移且编译器不报错**）。
 * @note ⚠ `ctx->clip` 与本条**同空间**：它是**树空间**矩形（树空间 = 控件树所在的
 *       窗口空间；已含平移）⇒ 裁剪与几何**不同空间**，控件**不能**直接拿
 *       `ctx->clip` 与自己提交的局部几何求交。
 * @see XgWidget_SetPaintHandler()
 */
typedef XgStatus (*XgWidgetPaintFn)(XgWidget w, XgPaintCtx* ctx, void* user);

/**
 * @brief 控件测量回调类型。[STABLE]
 * @param[in]  w            被测量的控件句柄。
 * @param[in]  availWidth   可用宽度（逻辑像素；负值表示无界）。
 * @param[in]  availHeight  可用高度（逻辑像素；负值表示无界）。
 * @param[in]  mode         度量模式（首选 / 最小）。
 * @param[out] out          度量结果（失败时不写）。
 * @param[in]  user         注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 回调在布局的 Measure 阶段被调用；它**不得**修改控件状态。
 * @see XgWidget_SetHooks()
 */
typedef XgStatus (*XgWidgetMeasureFn)(XgWidget w, float availWidth, float availHeight,
                                       XgMeasureMode mode, XgMeasureResult* out,
                                       void* user);

/**
 * @brief 控件布置回调类型。[STABLE]
 * @param[in] w    被布置的控件句柄。
 * @param[in] rect 最终矩形（父坐标系）。
 * @param[in] user 注册时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM rect 为空。
 * @note 回调在布局的 Arrange 阶段被调用；它**不得**修改控件状态。
 * @see XgWidget_SetHooks()
 */
typedef XgStatus (*XgWidgetArrangeFn)(XgWidget w, const XgRectF* rect, void* user);

/**
 * @brief 控件命中测试回调类型。[STABLE]
 * @param[in]  w    被命中的控件句柄。
 * @param[in]  x    命中点 X（控件局部坐标，逻辑像素）。
 * @param[in]  y    命中点 Y（控件局部坐标，逻辑像素）。
 * @param[in]  user 注册时传入的用户数据。
 * @return true 表示命中。
 * @note 未注册命中回调时使用矩形命中（边界按闭区间处理）。
 * @see XgWidget_SetHooks()
 */
typedef bool (*XgWidgetHitFn)(XgWidget w, float x, float y, void* user);

/// 控件钩子表（子类化扩展点；字段只追加）[STABLE]
typedef struct XgWidgetHooks {
    int32_t           structSize;   ///< 结构大小（向前兼容守卫）
    XgWidgetPaintFn   paint;        ///< 绘制回调（可空 ⇒ 用 kind 默认实现）
    XgWidgetMeasureFn measure;      ///< 测量回调（可空 ⇒ 用 kind 默认实现）
    XgWidgetArrangeFn arrange;      ///< 布置回调（可空 ⇒ 用 kind 默认实现）
    XgWidgetHitFn     hitTest;      ///< 命中回调（可空 ⇒ 用矩形命中）
    XgA11yDescribeFn  a11yDescribe; ///< 无障碍描述回调（可空 ⇒ 用 kind 默认角色）
} XgWidgetHooks;

/// 控件统计（可观测性）[STABLE]
typedef struct XgWidgetStats {
    int64_t createdCount;    ///< 累计创建控件数
    int64_t destroyedCount;  ///< 累计销毁控件数
    int64_t pendingDelete;   ///< 当前待释放（DEFERRED_DELETE）控件数
    int64_t paintedCount;    ///< 累计绘制回调调用次数
    int64_t mutatedCount;    ///< 累计"绘制期内状态修改被拒"次数
    int64_t maxTreeDepth;    ///< 观测到的最大控件树深度
} XgWidgetStats;

/**
 * @brief 创建一个控件。[STABLE]
 * @param[in]  kind   控件种类。
 * @param[in]  parent 父控件句柄（XG_HANDLE_NULL 表示先创建为游离控件）。
 * @param[out] out    新建控件句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   out 为空或 kind 非法。
 * @retval XG_OOM         内存不足或超出 Arena 配额。
 * @retval XG_STALE_HANDLE 父句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 父控件不属于当前线程。
 * @note 新建控件处于 CREATED 态；挂载后进入 ATTACHED 态。
 * @see XgWidget_SetParent()
 */
XgStatus XgWidget_Create(XgWidgetKind kind, XgHandle parent, XgWidget* out);

/**
 * @brief 请求销毁控件（两段式删除的"摘除"段）。[STABLE]
 * @param[in] w 控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 幂等：重复调用返回 XG_OK。立即从父链/焦点链/指针捕获/a11y 树摘除；
 *       真正的槽位释放在安全点（派发栈为空且不在绘制回调内）进行。
 * @see XgWidget_DestroyNow()
 */
XgStatus XgWidget_RequestDestroy(XgWidget w);

/**
 * @brief 立即销毁控件（逃生口；通常不应使用）。[STABLE]
 * @param[in] w 控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_WIDGET_BUSY  控件正在被使用（处于派发栈或绘制回调内）。
 * @note 仅供崩溃恢复等明确场景使用；正常路径请用 XgWidget_RequestDestroy()。
 * @see XgWidget_RequestDestroy()
 */
XgStatus XgWidget_DestroyNow(XgWidget w);

/**
 * @brief 查询控件的生命周期状态。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 状态（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgWidgetState
 */
XgStatus XgWidget_AskState(XgWidget w, XgWidgetState* out);

/**
 * @brief 设置控件的父控件（挂载或摘除）。[STABLE]
 * @param[in] w      控件句柄。
 * @param[in] parent 新的父控件句柄（XG_HANDLE_NULL 表示摘除为游离状态）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 parent 与 w 构成环。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_IN_USE       控件处于 DEFERRED_DELETE 态，不可重新挂载。
 * @note 换父时旧父与新父各自触发子树级失效与重排。
 * @see XgWidget_AskParent()
 */
XgStatus XgWidget_SetParent(XgWidget w, XgHandle parent);

/**
 * @brief 查询控件的父控件。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 父控件句柄（游离时为 XG_HANDLE_NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgWidget_SetParent()
 */
XgStatus XgWidget_AskParent(XgWidget w, XgHandle* out);

/**
 * @brief 列出控件的直接子节点。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] buf 接收子节点句柄的缓冲区（可空，仅查询数量）。
 * @param[in]  cap 缓冲区容量（元素个数）。
 * @param[out] count 子节点数量。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 count 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_OVERFLOW    容量不足（**已写入需求数**；buf 内容不可依赖）。
 * @note 两段式查询：buf 传 NULL 且 cap 传 0 可只取数量。
 * @see XgWidget_SetParent()
 */
XgStatus XgWidget_AskChildren(XgWidget w, XgHandle* buf, int32_t cap, int32_t* count);

/**
 * @brief 查询控件种类。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 种类（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgWidgetKind
 */
XgStatus XgWidget_AskKind(XgWidget w, XgWidgetKind* out);

/**
 * @brief 设置控件种类（仅 CREATED 态可改）。[STABLE]
 * @param[in] w    控件句柄。
 * @param[in] kind 新的种类。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 kind 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_WIDGET_KIND_LOCKED 控件已挂载，种类已锁定。
 * @note 改种类会改变默认 a11y 角色与默认绘制实现。
 * @see XgWidget_AskKind()
 */
XgStatus XgWidget_SetKind(XgWidget w, XgWidgetKind kind);

/**
 * @brief 查询控件的分配矩形。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 分配矩形（父坐标系；未分配时为空矩形）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 矩形单位为 widget 单位（逻辑像素），不是设备像素。
 * @see XgWidget_QueueRelayout()
 */
XgStatus XgWidget_AskBounds(XgWidget w, XgRectF* out);

/**
 * @brief 设置控件的分配矩形（写入口；`XgWidget_AskBounds` 的对偶）。[STABLE]
 * @param[in] w    控件句柄。
 * @param[in] rect 目标分配矩形（**父坐标系**；与 `XgLayout_Arrange` 对齐）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    w 无效，或 rect 为空，或 rect 的宽/高为负，或 rect 含 NaN/Inf。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_IN_USE       控件处于 DEFERRED_DELETE 态（已摘除待释放）。
 * @note **为什么需要它**（批次 6 公共面冻结；18 篇 §2.3.4 议题四）：
 *       公共面此前**没有任何写控件分配矩形的入口** ⇒ 根容器自身的尺寸**没有公共
 *       来源**（宿主无法把窗口尺寸交给根控件）；而 `XgLayout_AskGeometry` 对
 *       **容器自身**恒返回 `XG_NOT_FOUND`（它只查子项）⇒ 布局眼中的容器自身矩形
 *       拿不到 ⇒ `XgWidget_SyncLayoutGeometry` 的"布局绑定在容器自己身上"这一支
 *       只能拿容器**已有**的 bounds 原点当基准。本导出补的就是那个缺口。
 * @note ⚠ **所有权边界（宿主拥有根容器矩形，布局拥有子树几何）**：
 *       ① 本导出是**宿主写矩形**的入口；布局是**子树几何**的来源 ⇒ 对**根容器**
 *          与**自由摆放（不参与布局）的控件**，本导出是权威写入口；
 *       ② 对**受布局管理器管辖的子项**，本导出**不报错**，但其值会被**下一次布局
 *          求解结果覆盖**（布局优先）——"宿主写根、布局写子"的分工由本契约表达，
 *          **不靠文档提醒**（18 篇 §2.3.4 反向风险条）。
 * @note 失败时**不改变**控件现有分配矩形（失败不写出参的同族纪律）。
 * @note 成功后经 `XgWidget_AskBounds` 读回的值与传入值**逐位相等**。
 * @note 设置后**复用**既有失效通路：几何类失效走 `XgWidget_QueueRelayout`、
 *       外观类失效走 `XgWidget_QueueRepaint`（不另造一套传播）。
 * @see XgWidget_AskBounds()
 * @see XgWidget_SyncLayoutGeometry()
 */
XgStatus XgWidget_SetBounds(XgWidget w, const XgRectF* rect);

/**
 * @brief 请求重排（几何类失效）。[STABLE]
 * @param[in] w 控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 触发该控件到根的路径上的子树级失效；下一帧的布局阶段统一求解。
 * @see XgWidget_QueueRepaint()
 */
XgStatus XgWidget_QueueRelayout(XgWidget w);

/**
 * @brief 请求重绘（外观类失效）。[STABLE]
 * @param[in] w 控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 只影响绘制，不触发重排——几何与外观是**两条正交的失效通路**。
 * @see XgWidget_QueueRelayout()
 */
XgStatus XgWidget_QueueRepaint(XgWidget w);

/**
 * @brief 注册控件的绘制回调（自定义绘制扩展点 E3）。[STABLE]
 * @param[in] w    控件句柄。
 * @param[in] fn   绘制回调（可空 ⇒ 清除回调，恢复 kind 默认实现）。
 * @param[in] user 用户数据（回调时原样回传）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 绘制回调内**禁止**修改控件状态（返回 XG_WIDGET_STATE_MUTATED）——否则会产生半更新画面。
 * @see XgWidget_SetHooks()
 */
XgStatus XgWidget_SetPaintHandler(XgWidget w, XgWidgetPaintFn fn, void* user);

/**
 * @brief 把控件树画进一个**绘制命令接收器**。[STABLE]
 * @param[in] root     控件树的根（子树自它向下遍历）。
 * @param[in] cmdSink  绘制命令接收器（**不透明**；与 `XgPaintCtx.cmdSink` 同一约定，
 *                     由 L4 的 `XgPaintSink*` 传入）。
 * @param[in] viewport 视口矩形（设备空间；可空 ⇒ 用根控件自身几何）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    root 无效或 cmdSink 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **这是"控件树 → 像素"的唯一公共入口**：26 篇 §1 要求"界面进黄金快照"，
 *       而此前该能力只存在于层内（`src/Widget/Internal/WidgetCore.h`）⇒ 示例层
 *       无法产出像素级快照（E5 批次的 6 项验收因此只能"部分通过"）。
 *       ⇒ 本导出把该能力提到公共面，且**不新增任何类型**（沿用 `cmdSink` 的
 *       不透明约定，避免 L7 公共面依赖 L4 的具体类型）。
 * @warning 绘制期**禁止修改控件状态**（回调内修改返回 `XG_WIDGET_STATE_MUTATED`）。
 * @see XgWidget_SetPaintHandler()
 */
XgStatus XgWidget_PaintTree(XgWidget root, void* cmdSink, const XgRectI* viewport);

/// 「控件树 → 像素」绘制入口的**可选参数**（向前兼容守卫）。[STABLE]
///
/// @note `structSize` **必须**等于 `sizeof(XgPaintTreeOpts)`；不等于即
///       `XG_BAD_PARAM`（**版本守卫**：宁可拒绝，不猜）。
typedef struct XgPaintTreeOpts {
    int32_t structSize;   ///< 结构大小（必须 = sizeof(XgPaintTreeOpts)）
    float   scale;        ///< 设备缩放（<= 0 视为 1.0）
    float   deviceScale;  ///< 设备像素缩放（<= 0 视为 scale）
} XgPaintTreeOpts;

/**
 * @brief 「控件树 → 像素」绘制入口的**带缩放**变体。[STABLE]
 * @param[in] root     控件树的根（子树自它向下遍历）。
 * @param[in] cmdSink  绘制命令接收器（**不透明**；与 `XgPaintCtx.cmdSink` 同一约定）。
 * @param[in] viewport 视口矩形（设备空间；可空 ⇒ 用根控件自身几何）。
 * @param[in] opts     可选参数（**可空** ⇒ 等价于 `XgWidget_PaintTree`，缩放恒为 1.0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    root 无效或 cmdSink 为空，或 opts->structSize 不等于
 *                         `sizeof(XgPaintTreeOpts)`（**版本守卫**：宁可拒绝，不猜）。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **为什么需要它**（批次 2 公共面冻结 B2-3，09 篇 §3.1.2；缺口 D-08）：
 *       `XgPaintCtx.scale` 承诺"设备缩放（**分数缩放时非整数**）"，而
 *       `XgWidget_PaintTree` 把缩放**写死 1.0f** ⇒ 公共面承诺**无实现兑现**；
 *       公共面虽有 `XgHiDpi_AskScaleFactor`，但**没有**把缩放送进绘制的入口
 *       ⇒ 宿主拿到缩放因子也无处可用。
 * @note `opts->scale <= 0` 视为 **1.0**；`opts->deviceScale <= 0` 视为 `opts->scale`。
 * @note 本导出**不改变**任何既有行为：`opts == nullptr` 时与 `XgWidget_PaintTree`
 *       **逐条一致**（含平移、裁剪链归一与绘制期禁重入）。
 * @see XgWidget_PaintTree()
 */
XgStatus XgWidget_PaintTreeEx(XgWidget root, void* cmdSink, const XgRectI* viewport,
                               const XgPaintTreeOpts* opts);

/**
 * @brief 把布局求解出的几何**回写**到控件树的分配矩形。[STABLE]
 * @param[in] container 控件树的根容器（不可空）。
 * @param[in] layout    布局器句柄（不可空；须已对其求解过）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    container/layout 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note **为什么需要它**（批次 4 公共面冻结 B2-6；缺口 D-13/D-16）：
 *       `XgWidgetCore_Arrange`（控件 bounds 的**唯一**写入者）在生产路径上
 *       **零调用** ⇒ 布局层算出的几何**永远进不了控件 bounds** ⇒ 控件 bounds
 *       恒 0×0 ⇒ 各 kind 的默认绘制器在"bounds 为零"处**直接返回** ⇒ 公共面
 *       「样式 → 绘制」链**结构性不可达**。本导出是那条链上**唯一缺的一段**。
 * @note **用法**（应用帧循环，三步缺一不可）：
 *       ① `XgLayout_Solve(layout, container, &unsatisfied)` 求出几何；
 *       ② **本函数**把几何写进控件 bounds；
 *       ③ `XgWidget_PaintTree(root, sink, viewport)` 出像素。
 *       ⚠ 只 ① 不 ② ⇒ 几何算出来没人用；只 ② 不 ① ⇒ 写进去的是上一次的旧
 *       几何 ⇒ **两步必须成对**。
 * @note 本函数**只写 bounds**：**不**触发重排、**不**触发重绘、**不**做失效
 *       传播；调用方负责按需调用 `XgLayout_Invalidate` 与重绘调度。
 * @see XgLayout_Solve()
 * @see XgLayout_AskGeometry()
 * @see XgWidget_PaintTree()
 */
XgStatus XgWidget_SyncLayoutGeometry(XgWidget container, XgLayout layout);

/**
 * @brief 请求/撤销某控件的键盘焦点。[STABLE]
 * @param[in] w     控件句柄。
 * @param[in] focus true 请求焦点，false 撤销焦点。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    w 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 焦点**至多一个**（同一窗口内）⇒ 授予新焦点会撤销旧焦点。
 * @note 被禁用（`XG_STATE_DISABLED`）的控件**不可获焦**。
 * @see XgWidget_AskFocusOrder()
 */
XgStatus XgWidget_SetFocus(XgWidget w, bool focus);

/**
 * @brief 取某控件子树内**可获焦控件**的 **Tab 顺序**。[STABLE]
 * @param[in]  root  子树根。
 * @param[out] out   控件数组（由**调用方**提供；长度至少 cap）。
 * @param[in]  cap   数组容量（> 0）。
 * @param[out] count 实际写入 out 的个数（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM root 无效或 out 为空或 cap <= 0。
 * @note **两段式查询**：`out == NULL && cap == 0` ⇒ 只把**需求个数**写入 count，
 *       返回 XG_OK（与本仓其它"buf/cap/len"族 API 同形）。
 * @note 顺序是**文档序**（父先于子、兄弟按创建/挂载序），**不依赖注册顺序**
 *       —— 这正是无障碍要求的"朗读序 == Tab 序"的前提（09 篇 §7.1）。
 * @note "可获焦" = 未被禁用（`XG_STATE_DISABLED` 未置）且**非装饰**
 *       （a11y 侧标了 decorative 的控件不进入 Tab 序）。
 * @see XgWidget_SetFocus()
 */
XgStatus XgWidget_AskFocusOrder(XgWidget root, XgWidget* out, int32_t cap, int32_t* count);

/**
 * @brief 注册控件的钩子表（子类化扩展点 E4）。[STABLE]
 * @param[in] w     控件句柄。
 * @param[in] hooks 钩子表（可空 ⇒ 清除全部钩子）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 hooks 的 structSize 与本头不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_WIDGET_HOOK_CONFLICT 该控件已注册钩子表。
 * @note 钩子表以**函数指针表**替代 C++ 虚表：ABI 稳定，代价是失去编译期分派。
 * @see XgWidget_SetPaintHandler()
 */
XgStatus XgWidget_SetHooks(XgWidget w, const XgWidgetHooks* hooks);

/**
 * @brief 取控件种类的默认样式属性值（优先级 0，兜底）。[STABLE]
 * @param[in]  kind 控件种类。
 * @param[in]  prop 属性标识。
 * @param[out] out  默认值（该种类无此默认属性时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_NOT_FOUND 该种类无此属性的默认值。
 * @note 优先级链：应用(100) > 用户(90) > 主题(80) > 控件默认(0)。
 * @note 本接口放在本头而非 Style.h，因为**参数类型是 `XgWidgetKind`**——
 *       而 `XgWidgetKind` 由本头定义（Style.h 若反向包含本头会成环）。
 * @see XgStyleTable_Get()
 */
XgStatus XgStyle_AskDefault(XgWidgetKind kind, XgStylePropId prop, XgStyleValue* out);

/**
 * @brief 查询控件统计。[STABLE]
 * @param[out] out 统计快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 纯查询，无副作用；用于 13 篇基准与诊断。
 * @see XgWidgetStats
 */
XgStatus XgWidget_AskStats(XgWidgetStats* out);

/**
 * @brief 推进延迟删除的安全点释放。[STABLE]
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WIDGET_BUSY 当前处于绘制/派发期（此时不得释放子树）。
 * @note **宿主必须在安全点调用**：把处于 DEFERRED_DELETE 的控件真正释放。
 *       建议位置：事件循环每轮末尾、绘制之前。
 * @warning **不调用 ⇒ 控件一直不释放**（`RequestDestroy` 只负责"摘除"，
 *          释放发生在安全点）⇒ 长期运行的宿主会持续增长。
 * @see XgWidget_RequestDestroy()
 */
XgStatus XgWidget_PumpDeferredDeletes(void);

/**
 * @brief 关闭控件层并释放其全部内部资源。[STABLE]
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WIDGET_BUSY 当前处于绘制/派发期。
 * @note 宿主退出前调用一次：释放控件层注册表与仍存活的控件树。
 *       语义对齐 Core 的 `XgStore_Shutdown`。
 * @warning **调用后所有控件句柄一律失效**，不得再使用。
 */
XgStatus XgWidget_Shutdown(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_WIDGET_H */
