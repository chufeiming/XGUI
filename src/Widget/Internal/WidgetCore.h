/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   WidgetCore.h
 *  模块:   widget（L7 控件与样式） / internal（控件内核节点模型与层内核对接口）
 *  职责:   L7 节点模型（对象表、父子链、生命周期）与供兄弟层调用的内核入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L7 自持对象表，而不是复用 L0 的对象表**：09 篇 §2.3 设想父子树挂在
 *      L0 对象表的槽位上，但 L0 的 Store 是 **Core 私有头**（`Core/Internal/
 *      Store.h`），而门禁 G4（depscan）明文规定"Internal 私有头只在本层内可见"
 *      ——L7 无法引用它；L0 也没有公开的"创建对象"入口（公共头里没有
 *      `XgObject_Create`）。故 L7 维护**自己的槽位表**，句柄位布局仍遵循
 *      `XgHandle_Make`（partition|slot|gen），世代号语义与 L0 一致。
 *      **分区号取 1 而非 0**：L0 对象表的分区号是 0。若 L7 也用 0，则"控件句柄"
 *      与"字体/图像句柄"在同一分区内共享槽位号空间——某个上层把控件句柄传给
 *      `XgObject_Class()` 时，可能**静默解析到另一个对象**（同槽号、同世代号）。
 *      取独立分区号 1 后，任何跨层误用都会被分区检查拦下（XG_WRONG_PARTITION），
 *      而不是"安静地指向了别的东西"。
 *      **退役态（`XgWNode.retired`）**：作用域退出要求"句柄**立刻**悬空"，而 L7 的
 *      删除是两段式（立即摘除 + 泵里释放）⇒ 泵运行前句柄**仍解析成功** ⇒ 宿主
 *      "嵌套结束后重新校验"（10 篇 §4.2 / F-17）会误判为有效。⇒ 退役态把
 *      "可见性"与"内存"拆开：句柄解析**立即**返回 `XG_STALE_HANDLE`，而节点内存
 *      仍走**既有延迟释放路径**（泵/回收时机不变）⇒ 既能立刻判失效，又不引入
 *      "悬空即释放"的早崩风险。退役是**句柄层面的**失效标记，不是公共枚举值
 *      （公共面冻结 ⇒ 不新增 `XgWidgetState` 取值）。
 *
 *      **节点用侵入式双向子链，不用子指针数组**：09 篇 §2.3 的规则 2 要求
 *      "遍历 O(n) 且无额外分配"。父节点的 firstChild/lastChild 与子节点的
 *      prevSibling/nextSibling 构成双向链，摘除是 O(1) 的指针改写——父链与
 *      子链**永远一致**（摘除时两侧同时改），这是父子树不变式的实现基础。
 *
 *      **本头是层内私有头**：公共头与库目标永远看不到它（L17 §1）。兄弟模块
 *      （a11y / interaction / style / view）**不需要**包含它——它们用公开 API
 *      （`XgWidget_AskChildren` / `AskKind` / `AskState`）即可遍历控件树，
 *      各自维护自己的旁表；本头只暴露"内核入口"给 L6（布局）与 L4（渲染）
 *      这类**必须写回几何或驱动绘制**的调用方。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、draw/rect、layout/layout、
 *          widget/widget、widget/item（仅允许向下或同层依赖）
 *  导出:   XgWNode、XgWidgetCore_*（层内核对接口；非公共 ABI）
 *  不变量: 每个活节点恰有一个槽位；句柄的 (slot, gen) 与槽位表一致；
 *          父节点的子链与子节点的 parent 指针**双向一致**；
 *          DEFERRED_DELETE 态节点已不在任何父链上；
 *          **退役态节点的句柄解析恒为 `XG_STALE_HANDLE`**（内存延后释放）
 *  线程:   节点内容由**创建线程独占**（thread-affine）；槽位表本身加锁保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 控件与样式真实实现：节点模型与内核入口）
 *      2026-10-23  rev2  节点增 `styleTable`（**借用视图**：本控件编译后的样式
 *                      属性表）⇒ 兑现 `XgPaintCtx.style` 的公共面承诺（缺口 D-09）；
 *                      寿命与控件同寿，`entries` 指向样式引擎的编译产物 ⇒
 *                      **样式变更或控件解绑后即失效**，宿主不得跨帧持有。
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev4  **新增「退役态」**（`XgWNode.retired`）：句柄立刻悬空 +
 *                      内存延后释放；新增 `XgWidgetCore_RetireNode` 与
 *                      `XgWidgetCore_ScopeDestroy`（作用域销毁原语）
 *============================================================================*/
#ifndef XGUI_WIDGET_INTERNAL_WIDGETCORE_H
#define XGUI_WIDGET_INTERNAL_WIDGETCORE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/Item.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// L7 自持对象表的分区号（与 L0 对象表的分区号 0 隔离，见文件头说明）
#define XG_WIDGET_PARTITION 1u

/// 控件节点（控件与绘制项共用同一种节点；用 isItem 区分语义）
typedef struct XgWNode {
    XgHandle       handle;        ///< 本节点句柄
    XgWidgetKind   kind;          ///< 控件种类
    XgWidgetState  state;         ///< 生命周期状态
    uint8_t        gen;           ///< 世代号（1..255）
    uint32_t       slot;          ///< 槽位号
    int32_t        depth;         ///< 树层级（自身成树时为 1；挂到父下为父层级 + 1）
    bool           isItem;        ///< true = 纯绘制项（无交互语义）
    XgThreadId     affinity;      ///< 亲和线程（创建线程）
    XgWNode*       parent;        ///< 父节点（NULL = 游离）
    XgWNode*       firstChild;    ///< 子链头
    XgWNode*       lastChild;     ///< 子链尾
    XgWNode*       prevSibling;   ///< 前兄
    XgWNode*       nextSibling;   ///< 后兄
    XgRectF        bounds;        ///< 分配矩形（父坐标系）
    XgStyleTable   styleTable;    ///< 本控件编译后的样式属性表（**借用视图**；绘制期填充）
    XgWidgetPaintFn paintFn;      ///< 绘制回调（可空 ⇒ 用钩子表或无内容）
    void*          paintUser;     ///< 绘制回调用户数据
    XgWidgetHooks  hooks;         ///< 钩子表（E4 子类化扩展点）
    bool           hasHooks;      ///< 是否已注册钩子表
    bool           dirtyRelayout; ///< 几何失效标记
    bool           dirtyRepaint;  ///< 外观失效标记
    bool           pendingCounted;///< 是否已计入待释放计数（避免重复计数）
    bool           retired;        ///< 退役态：句柄**立刻悬空**（解析 ⇒ XG_STALE_HANDLE）；
                                   ///< 内存仍走延迟释放路径（见文件头"退役态"段）
} XgWNode;

/**
 * 句柄 → 节点解析（校验分区、槽位与世代号）。
 * @param[in]  h   句柄。
 * @param[out] out 节点指针（失败时不写）。
 * @return XG_OK 成功；XG_BAD_PARAM 句柄为空；XG_STALE_HANDLE 悬空；
 *         XG_WRONG_PARTITION 分区不符。
 */
XgStatus XgWidgetCore_Lookup(XgHandle h, XgWNode** out);

/**
 * 分配一个新节点（CREATED 态；游离）。
 * @param[in]  kind  控件种类。
 * @param[in]  isItem true = 绘制项。
 * @param[out] out    节点指针（失败时不写）。
 * @return XG_OK 成功；XG_OOM 内存不足。
 */
XgStatus XgWidgetCore_CreateNode(XgWidgetKind kind, bool isItem, XgWNode** out);

/**
 * 释放单个节点（**不递归**；子树释放由调用方显式遍历完成）。
 * @param[in] node 节点。
 * @note 槽位进入空闲栈，世代号在下次分配时递增。
 */
void XgWidgetCore_FreeNode(XgWNode* node);

/**
 * @brief 退役一棵子树：句柄**立刻悬空** + 立即摘链 + 内存**延迟释放**。[INTERNAL]
 * @param[in] node 节点（不得为空）。
 * @return XG_OK 成功；已退役 ⇒ 幂等返回 XG_OK（不重复入队）。
 * @retval XG_BAD_PARAM node 为空。
 * @note **与 `XgWidget_RequestDestroy` 的唯一差别**：摘除段照旧（离开父链、状态转
 *       DEFERRED_DELETE），但句柄**立刻**解析为 `XG_STALE_HANDLE` ⇒ 宿主
 *       "嵌套结束后重新校验"（10 篇 §4.2 / F-17）能立刻发现对象已失效。
 * @note **内存仍由既有泵路径回收**（`XgWidgetCore_PumpDeferredDeletes`）⇒ 泵/回收
 *       时机不变，且不引入"悬空即释放"的早崩风险。
 * @note 退役**幂等**：重复调用不重复计数、不重复入队。
 */
XgStatus XgWidgetCore_RetireNode(XgWNode* node);

/**
 * @brief 作用域退出时的 L7 销毁原语（"退役"语义）。[INTERNAL]
 * @param[in] h    对象句柄。
 * @param[in] user 登记时传入的上下文（**可能已失效** ⇒ 一律不得解引用）。
 * @note 行为：按**句柄**解析 ⇒ 命中则退役该节点；未命中 ⇒ **什么都不做**
 *       （容忍"对象已经不在了"，这是引擎对销毁回调的规定）。
 */
void XgWidgetCore_ScopeDestroy(XgHandle h, void* user);

/**
 * 挂到父节点（追加到子链尾；更新 depth 与父链）。
 * @param[in] node   子节点。
 * @param[in] parent 父节点。
 * @return XG_OK 成功；XG_LAYOUT_DEPTH_LIMIT 挂载后层级超限。
 */
XgStatus XgWidgetCore_Attach(XgWNode* node, XgWNode* parent);

/**
 * 从父链摘除（父的子链与本节点的 parent 指针**同时**更新）。
 * @param[in] node 节点。
 */
void XgWidgetCore_Detach(XgWNode* node);

/**
 * 驱动子树绘制（显式栈遍历；禁递归）。
 * @param[in]  root 根节点句柄。
 * @param[out] ctx  绘制上下文（cmdSink/scale 透传；clip 为入口裁剪）。
 * @return XG_OK 成功；XG_BAD_PARAM ctx 为空；XG_STALE_HANDLE 根句柄悬空；
 *         XG_WRONG_THREAD 根节点不属于当前线程。
 * @note 每个节点的 ctx->clip = 父裁剪 ∩ 本节点 bounds，**树空间**（树空间 =
 *       控件树所在的窗口空间；控件提交的几何在**录制期**已被平移到树空间 ⇒
 *       裁剪与几何**同空间**）；**面板开启子项裁剪时**，其子项的 ctx->clip
 *       进一步收窄为"父裁剪 ∩ 面板内容区"（内容区先换算到树空间）
 *       （`XgPanel_AskClipChildren()` / `XgPanel_AskContentRect()`；只影响绘制，
 *       分配矩形不变）。
 * @note **树的空间合成（rev5）**：节点在树空间中的原点 = 父累计偏移 + 自身
 *       bounds 原点；控件提交的命令在**录制期**按该原点平移（见
 *       `Widget/Internal/PaintSpace.h`）⇒ 子控件不再画在画布原点。
 * @note **绘制期禁止重入**：同一线程上嵌套的第二次遍历返回 `XG_WIDGET_BUSY`
 *       （遍历栈与平移暂存资源都是**线程局部**的复用缓冲 ⇒ 嵌套会互相踩）。
 */
XgStatus XgWidgetCore_PaintTree(XgWidget root, XgPaintCtx* ctx);

/**
 * 度量（调用钩子表的 measure 回调；无回调时返回零尺寸）。
 * @param[in]  w          控件句柄。
 * @param[in]  availWidth  可用宽度（负值 = 无界）。
 * @param[in]  availHeight 可用高度（负值 = 无界）。
 * @param[in]  mode       度量模式。
 * @param[out] out        度量结果（失败时不写）。
 * @return XG_OK 成功。
 */
XgStatus XgWidgetCore_Measure(XgWidget w, float availWidth, float availHeight,
                               XgMeasureMode mode, XgMeasureResult* out);

/**
 * 布置（调用钩子表的 arrange 回调；无回调时直接写入 bounds）。
 * @param[in] w    控件句柄。
 * @param[in] rect 最终矩形（父坐标系）。
 * @return XG_OK 成功。
 */
XgStatus XgWidgetCore_Arrange(XgWidget w, const XgRectF* rect);

/**
 * 安全点：释放待释放（DEFERRED_DELETE）子树。
 * @return XG_OK 成功；XG_WIDGET_BUSY 当前处于绘制回调或派发栈内（不可释放）。
 * @note 这是"立即摘除 + 延迟释放"两段式删除的**释放段**入口。
 */
XgStatus XgWidgetCore_PumpDeferredDeletes(void);

/**
 * 关闭 L7：释放全部节点（含待释放队列里的）。
 * @return XG_OK 成功；XG_WIDGET_BUSY 当前处于绘制回调或派发栈内。
 * @note 对齐 L0 的 `XgStore_Shutdown`：**进程退出时必须清扫**，否则每个 GUI
 *       进程都会在退出时留下一批"永不释放"的控件节点（消毒器会报泄漏）。
 *       公共头暂无对应导出（契约缺口，见交付报告）。
 */
XgStatus XgWidgetCore_Shutdown(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_INTERNAL_WIDGETCORE_H */
