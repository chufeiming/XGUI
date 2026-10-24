/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Widget.cpp
 *  模块:   widget（L7 控件与样式） / widget（控件对象模型、生命周期与绘制契约）
 *  职责:   控件的创建/销毁/挂载/查询/失效标记，以及绘制与度量的层内核对入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **删除是两段式的，两段语义不对称**：摘除段（RequestDestroy）立即生效——
 *      控件从父链消失、状态转为 DEFERRED_DELETE，句柄**仍可查询**；释放段（安全
 *      点）才真正归还槽位 ⇒ "用户看不到已删控件"与"派发栈里持有的句柄不会瞬间
 *      悬空"同时成立（09 篇 §2.5；Qt 的 `deleteLater` 全程延迟 ⇒ 控件仍参与布局
 *      与绘制，那正是"点了删除但按钮还闪一下"的来源）。父子树不变式由"两侧同改"
 *      保证：挂载与摘除只做指针改写，父链与子链在**同一个函数**里一起更新。
 *      **第三态「退役」（`XgWNode.retired`）**：作用域退出要的是"句柄**立刻**悬
 *      空"，可上面这条两段式路径在泵运行前句柄**仍解析成功** ⇒ 宿主"嵌套结束
 *      后重新校验"（10 篇 §4.2 / F-17）会误判为有效。⇒ 退役态把"可见性"与
 *      "内存"拆开：句柄解析**立即**返回 `XG_STALE_HANDLE`（摘除段照旧），而节点
 *      内存仍由**既有泵路径**回收（时机不变）⇒ 既能立刻判失效，又不早崩。
 *      **生产接线（进程装载时）**：L7 的作用域登记通道在**静态初始化**时绑到**公共面
 *      真引擎** ⇒ 作用域内创建的控件**真的**被登记 ⇒ 作用域退出 ⇒ 控件句柄立刻悬空
 *      （内存走既有延迟释放路径）⇒ "作用域退出即失效"在 L7 上**已兑现**（销毁原语的
 *      注入位仍未使用 ⇒ 走层内自带的退役原语，语义等价于"退役"）。
 *
 *      **绘制期状态冻结**：绘制回调内调用任何修改型 API 一律返回
 *      XG_WIDGET_STATE_MUTATED 且修改不生效（09 篇 §3.3）——中途改状态会得到
 *      "这一帧画新的、下一帧又变"的半更新画面，且 L4 正用该控件样式算裁剪。
 *      控件树深度由用户数据决定 ⇒ 全部树遍历（子树标记/子树释放/绘制派发/深度测
 *      量）走**显式栈**（上限 XG_WIDGET_TREE_DEPTH_MAX = 1000）；重绘/重排标记
 *      只改布尔位与祖先链指针 ⇒ 热路径零分配。
 *
 *      **裁剪与几何都落在核心**：子项裁剪 = "父裁剪 ∩ 面板内容区"（核心读公共
 *      的 `XgPanel_AskClipChildren()` 与 `XgPanel_AskContentRect()`），嵌套逐层求
 *      交 ⇒ 内层无法"放开"祖先的裁剪；绘制期几何按**树空间**折算、两条裁剪链归
 *      一为一条（09 篇 §3.1.1）。**只影响绘制**：分配矩形一个字节都不改。命令
 *      流的 `clipId` 通道尚无裁剪表 ⇒ 像素级裁剪暂走层通道（07 篇 §14.1 ②）。
 *------------------------------------------------------------------------------
 *  依赖:   widget/internal/widgetcore、widget/internal/interactionstate、
 *          core/mem、core/thread、core/status、core/handle、draw/rect、
 *          layout/layout、render/damage、render/paintsink、widget/widget、
 *          widget/panel、widget/style、widget/a11y、widget/interaction
 *  导出:   XgWidget_*、XgStyle_AskDefault（Widget.h 的 22 个导出）
 *  不变量: ① 活节点恰有一个槽位，句柄 (slot, gen) 与槽位表一致；
 *          ② 父链与子链双向一致（摘除时两侧同改）；
 *          ③ DEFERRED_DELETE 节点不在任何父链上；**非退役**的此类节点句柄仍可解析
 *             （退役态 ⇒ 恒为 `XG_STALE_HANDLE`）；
 *          ④ 节点内容只由创建线程写（thread-affine）；
 *          ⑤ 裁剪**只影响绘制**：节点的分配矩形永不被裁剪改写；
 *          ⑥ `PUSH_LAYER`/`POP_LAYER` 严格配对
 *          ⑦ 创建/销毁计数**每建必配对计一次**（内部创建路径与公共创建路径同口径）
 *  线程:   节点内容 thread-affine（跨线程访问返回 XG_WRONG_THREAD）；
 *          槽位表本身加锁（进程级共享）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 控件与样式真实实现：Widget.h 全部导出）
 *      2026-10-22  rev2  补三条公共导出：XgWidget_PaintTree / _SetFocus / _AskFocusOrder
 *      2026-10-22  rev3  **槽位表去墓碑化**（L7 残余泄漏归零）：开放寻址哈希表，退役即摘除
 *                      ⇒ 表规模由"并发存活控件数"封顶；句柄/回收/查找语义逐条不变（ABA 防护强度不变）
 *      2026-10-22  rev4  **Panel 子项裁剪真正生效**：子项裁剪 = "父裁剪 ∩ 内容区" ⇒ 越界子项的**像素**被裁掉；布局几何不变
 *      2026-10-22  rev5  **树的空间合成接入绘制**（E8 批次 1）：录制期平移几何 + 裁剪链归一为**一条树空间链**；
 *                      绘制期禁重入（`XG_WIDGET_BUSY`）；详见 09 篇 §3.1.1
 *      2026-10-22  rev6  **批次 2 公共面冻结 B2-3**：新增 `XgWidget_PaintTreeEx`（带缩放入口 ⇒ 兑现 D-08）；
 *                      `XgWidget_PaintTree` 委托之
 *      2026-10-23  rev7  **批次 4 公共面冻结 B2-6**：新增 `XgWidget_SyncLayoutGeometry`（布局几何 → 控件分配矩形的**真实实现** ⇒
 *                      兑现 D-13/D-16；同时兑现 D-09（`XgPaintCtx.style` 不再恒传 NULL ⇒ 绘制期拿得到本控件编译后的样式属性表（借用视图））。
 *      2026-10-23  rev8  **坐标换算补一层**：容器被该布局管辖时，容器自身的分配矩形要减去**父控件在布局空间里的原点**
 *                      （差一层 ⇒ 不再双重计入父子偏移）
 *      2026-10-23  rev9  **批次 6 公共面冻结**（18 篇 §2.3.4 议题四）：新增 `XgWidget_SetBounds`（宿主写根容器矩形 ⇒ 根尺寸有公共来源；
 *                      负宽/NaN/Inf 拒收且不改 bounds；读回逐位相等；失效传播复用 `XgWidget_QueueRelayout`/`XgWidget_QueueRepaint`）
 *      2026-10-24  rev10 **L7「退役态」**（批次 8-B）：句柄**立刻悬空** + 内存延后释放
 *                      ——新增 `XgWidgetCore_RetireNode` / `XgWidgetCore_ScopeDestroy`；
 *                      解析路径新增"退役 ⇒ XG_STALE_HANDLE"，释放路径（泵）改用
 *                      **允许命中退役节点**的内部解析 ⇒ 既立刻判失效，又不泄漏
 *      2026-10-24  rev11  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *      2026-10-24  rev12 **作用域公共面接线收口**（批次 8-D）：① 生产接线 —— 静态
 *                      初始化把 L7 的登记通道绑到公共面真引擎（L7 控件真的参与作用域
 *                      失效）；② **记账口径对齐**（P2-3）—— 创建计数移到
 *                      `XgWidgetCore_CreateNode`、销毁计数移到 `XgWidgetCore_FreeNode`
 *                      ⇒ 每建必配对计一次（内部创建路径与公共创建路径同口径）。
 *      2026-10-24  rev13 失败契约（E0 通则）：`XgWidgetCore_CreateNode` 的哨兵写
 *                      下沉到成功路径 —— 分配失败与槽位登记失败两条出口不再写
 *                      出参（内部头 `WidgetCore.h` 早已明写「失败时不写」）。
 *============================================================================*/
#include "Widget/Internal/A11yCore.h"
#include "Widget/Internal/Controls/ResetRegistry.h"
#include "Widget/Internal/DefaultPaint.h"
#include "Widget/Internal/InteractionState.h"
#include "Widget/Internal/PaintSpace.h"
#include "Widget/Internal/StyleEngine.h"
#include "Widget/Internal/WidgetCore.h"
#include "Widget/Internal/WidgetScope.h"

#include <string.h>

#include <atomic>
#include <cmath>
#include <mutex>
#include <vector>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Layout/LayoutMgr.h"
#include "XGUI/Layout/Scroll.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Panel.h"

namespace {

/* ── 生产接线：L7 的作用域登记通道 ────────────────────────────────────────── */

/**
 * 生产接线器（**静态初始化**）：进程装载时把 L7 的登记通道绑到**公共面真引擎**。
 *
 * ⚠ **为什么落在"进程装载"而不是"每次创建时"**：
 *   - 公共面已冻结 ⇒ L7 **没有**独立的初始化导出（不得新增 `XgWidget_Init`）⇒
 *     "启动路径"只能是本 TU 的静态初始化（一次性完成）。
 *   - ★ **创建路径不得重新绑定**：登记通道是**可解绑**的（用例为隔离 L7 的通道行为
 *     会显式解绑）⇒ 若创建路径每次都重新绑定，"解绑态"就不可观察 ⇒ 既有判据
 *     "未绑定 ⇒ 作用域退出不影响控件"会被生产路径悄悄破坏 ⇒ 生产接线必须**一次性**。
 *   - 静态初始化只写一次接线位 ⇒ 与 `WidgetScope.h` 的"接线位进程级（写入一次后
 *     只读）"不变量一致。
 *
 * @note 接线生效后：作用域内创建的控件会被登记 ⇒ 作用域退出 ⇒ 控件**句柄立刻悬空**
 *       （内存走既有延迟释放路径）⇒ 这就是"L7 真正参与作用域失效"的兑现。
 */
struct ScopeProductionBinder {
    ScopeProductionBinder() {
        XgI_WidgetScope_BindProductionScope();
    }
};

[[maybe_unused]] const ScopeProductionBinder gScopeProductionBinder{};

/* ── 进程级 L7 对象表 ────────────────────────────────────────────────────── */

/**
 * 槽位表单元（开放寻址哈希表的一格）。
 *
 * ⚠ **为什么槽位表是哈希表而不是稠密数组**（rev3 泄漏定位结论）：
 *   稠密数组的**下标即槽位号** ⇒ "世代号饱和而退役"的槽位（索引**永不复用**，
 *   09 篇的 ABA 纪律）会在数组里留下**永久墓碑** ⇒ 槽位表随对象生命周期
 *   **单调增长**：实测每 255 轮（每轮建 64 个控件）多 65 个墓碑 ⇒ 16 小时长跑
 *   约 4300 万个墓碑 ⇒ RSS 斜率约 900 KiB/min ⇒ 长跑判据
 *   `LONG_RUN_RSS_FLAT` 判红（实测 863~1055 KiB/min，阈值 5）。
 *   ⇒ 改为**开放寻址哈希表**：只登记"活着的 + 可复用的"槽位；**退役的槽位
 *   当场摘除** ⇒ 表规模由"并发存活的控件数"封顶 ⇒ RSS 曲线平坦。
 *
 * ⚠ **语义逐条不变**（与稠密数组版本等价）：
 *   ① 槽位号的分配序列（0,1,2,… 单调递增；退役者的编号**永不复用**）；
 *   ② 回收顺序（free-list **LIFO**，与 L0 对象表同构）；
 *   ③ 退役规则（世代号 > 255 ⇒ 该槽位永久退役 ⇒ 索引不复用）；
 *   ④ **句柄值逐位相同**（槽位号 + 世代号的分配序列完全一致）；
 *   ⑤ 查找与失效判定（活 ⇒ 命中；空闲/退役/从未存在 ⇒ `XG_STALE_HANDLE`；
 *      世代号不符 ⇒ `XG_STALE_HANDLE`）。
 */
/// 空单元（探测链在此终止 ⇒ 查找必然收敛）。
constexpr uint32_t kSlotEmpty = 0xFFFFFFFFu;
/// 未命中（槽位表里没有这个槽位号）。
constexpr uint32_t kSlotMiss = 0xFFFFFFFEu;
/// 槽位表初始容量（恒为 2 的幂；探测用掩码 ⇒ 必须是 2 的幂）。
constexpr uint32_t kSlotCellsInit = 16u;

struct SlotCell {
    uint32_t slot = kSlotEmpty;  ///< 槽位号（键）；kSlotEmpty = 空单元（探测链终点）
    XgWNode* node = nullptr;     ///< 活节点（空单元 ⇒ nullptr）
    uint16_t nextGen = 0u;       ///< 该槽位**下一次**分配时用的世代号（1..255；> 255 ⇒ 退役）
};

struct WidgetTable {
    /// 控件节点是 XgMem 分配的 ⇒ 进程退出时必须逐个释放（否则 ASan 报泄漏）。
    /// ⚠ 静态析构期间不能再走任何"加锁 + 取表"的路径（表正在析构）⇒ 这里
    ///   直接操作成员。
    ~WidgetTable() {
        for (SlotCell& cell : cells) {
            if (cell.node != nullptr) {
                cell.node->~XgWNode();
                XgMem_Free(cell.node);
            }
        }
        cells.clear();
        freeSlots.clear();
        pending.clear();
    }
    std::mutex            mutex;          ///< 保护槽位表与待释放队列
    std::vector<SlotCell> cells;           ///< 开放寻址槽位表（容量恒为 2 的幂）
    uint32_t              cellMask = kSlotCellsInit - 1u; ///< 容量 - 1（探测掩码）
    uint32_t              cellUsed = 0;    ///< 已登记槽位数（活 + 可复用空闲）
    std::vector<uint32_t> freeSlots;       ///< 可复用槽位栈（LIFO）
    uint32_t              nextSlotId = 0;  ///< 下一个新槽位号（单调；退役后不复用）
    std::vector<XgHandle> pending;         ///< 待释放队列（子树根的句柄）

    WidgetTable() : cells(kSlotCellsInit) {}
};

WidgetTable& widgetTable() {
    static WidgetTable table;
    return table;
}

/// 槽位号 → 散列（乘法散列；表容量恒为 2 的幂 ⇒ 用掩码取模）。
inline uint32_t slotHash(uint32_t slot) {
    return slot * 2654435761u;
}

/// 查槽位格（返回下标；未命中 ⇒ kSlotMiss）。
///
/// @param[in] cells 槽位表（容量恒为 2 的幂）。
/// @param[in] mask  容量 - 1。
/// @param[in] slot  槽位号。
/// @return 格下标；未命中 ⇒ kSlotMiss。
uint32_t slotCellFind(const std::vector<SlotCell>& cells, uint32_t mask, uint32_t slot) {
    uint32_t index = slotHash(slot) & mask;
    for (uint32_t step = 0; step < mask + 1u; ++step) {
        const SlotCell& cell = cells[index];
        if (cell.slot == kSlotEmpty) {
            return kSlotMiss;  /* 探测链终止 ⇒ 槽位不存在 */
        }
        if (cell.slot == slot) {
            return index;
        }
        index = (index + 1u) & mask;
    }
    return kSlotMiss;
}

/// 重建槽位表（清空重排；仅在扩容时调用）。调用方须已持锁。
///
/// @param[in,out] table    槽位表。
/// @param[in]     capacity 新容量（恒为 2 的幂且 > 0）。
void slotTableRebuild(WidgetTable& table, uint32_t capacity) {
    std::vector<SlotCell> fresh(capacity);
    const uint32_t mask = capacity - 1u;
    for (const SlotCell& cell : table.cells) {
        if (cell.slot == kSlotEmpty) {
            continue;
        }
        uint32_t index = slotHash(cell.slot) & mask;
        while (fresh[index].slot != kSlotEmpty) {
            index = (index + 1u) & mask;
        }
        fresh[index] = cell;
    }
    table.cells.swap(fresh);
    table.cellMask = mask;
}

/// 登记一个新槽位（返回格下标；已登记则原地复用）。调用方须已持锁。
///
/// @param[in,out] table 槽位表。
/// @param[in]     slot  槽位号。
/// @return 格下标。
uint32_t slotTableInsert(WidgetTable& table, uint32_t slot) {
    /* 负载超过 3/4 ⇒ 扩容（表内恒有空位 ⇒ 查找必收敛）。 */
    if ((static_cast<size_t>(table.cellUsed) + 1u) * 4u >= table.cells.size() * 3u) {
        slotTableRebuild(table, static_cast<uint32_t>(table.cells.size() * 2u));
    }
    for (uint32_t attempt = 0; attempt < 2u; ++attempt) {
        uint32_t index = slotHash(slot) & table.cellMask;
        for (uint32_t step = 0; step < table.cellMask + 1u; ++step) {
            SlotCell& cell = table.cells[index];
            if (cell.slot == kSlotEmpty) {
                cell.slot = slot;
                cell.node = nullptr;
                cell.nextGen = 1u;
                ++table.cellUsed;
                return index;
            }
            if (cell.slot == slot) {
                return index;  /* 已登记（复用） */
            }
            index = (index + 1u) & table.cellMask;
        }
        /* 表满（理论不可达：负载因子 < 3/4 保证表内恒有空位）⇒ 扩容后重试一次。 */
        slotTableRebuild(table, static_cast<uint32_t>(table.cells.size() * 2u));
    }
    return kSlotMiss;
}

/// 摘除一个槽位（退役：世代号饱和 ⇒ 索引永不复用 ⇒ 从表里移除）。调用方须已持锁。
///
/// ⚠ **后移删除（backward shift）而不是墓碑**：墓碑会让"已退役槽位"的占位
///   **永久累积**（表规模随退役次数单调增长 ⇒ 又变回泄漏）⇒ 改用后移删除：
///   把探测链上"探测起点不在空洞之后"的元素依次前移 ⇒ **不产生墓碑** ⇒
///   表规模只随"并发存活的槽位数"增长（稳态 ⇒ 不增长 ⇒ RSS 曲线平坦）。
///
/// @param[in,out] table 槽位表。
/// @param[in]     slot  槽位号。
void slotTableErase(WidgetTable& table, uint32_t slot) {
    const uint32_t index = slotCellFind(table.cells, table.cellMask, slot);
    if (index == kSlotMiss) {
        return;
    }
    uint32_t hole = index;
    uint32_t j = index;
    for (uint32_t step = 0; step <= table.cellMask; ++step) {
        j = (j + 1u) & table.cellMask;
        if (table.cells[j].slot == kSlotEmpty) {
            break;  /* 探测链到头 */
        }
        const uint32_t home = slotHash(table.cells[j].slot) & table.cellMask;
        /* home 是否落在开区间 (hole, j]（循环序）⇒ 落在则该元素的探测链跨过空洞
         * ⇒ 不能前移（否则它的查找会在空洞处提前终止）。 */
        const bool inRange = (hole <= j) ? ((hole < home) && (home <= j))
                                         : ((hole < home) || (home <= j));
        if (inRange) {
            continue;
        }
        table.cells[hole] = table.cells[j];
        table.cells[j].slot = kSlotEmpty;
        table.cells[j].node = nullptr;
        table.cells[j].nextGen = 0u;
        hole = j;
    }
    table.cells[hole].slot = kSlotEmpty;
    table.cells[hole].node = nullptr;
    table.cells[hole].nextGen = 0u;
    --table.cellUsed;
}

/* ── 统计计数（原子：查询是任意线程可读的） ──────────────────────────────── */
std::atomic<int64_t> gCreated{0};
std::atomic<int64_t> gDestroyed{0};
std::atomic<int64_t> gPending{0};
std::atomic<int64_t> gPainted{0};
std::atomic<int64_t> gMutated{0};
std::atomic<int64_t> gMaxDepth{0};

/// 绘制回调深度（> 0 ⇒ 处于绘制期，修改型 API 必须拒绝）
std::atomic<int32_t> gPaintDepth{0};
/// 内部派发深度（> 0 ⇒ 处于派发栈内，立即释放必须拒绝）
std::atomic<int32_t> gDispatchDepth{0};

constexpr uint16_t kMaxGen = 255u;

/// 绘制帧（节点 + 该节点在**树空间**中的位置与裁剪）
///
/// ⚠ **裁剪链只有一条，且在树空间**（rev5 归一）：此前有"几何链"与"设备链"
///   两条，两条各自在不同空间里求交 ⇒ 面板的子项裁剪在两条链上正好差一个
///   面板的绝对偏移（**像素数对、位置错**；09 篇 §3.1.1 场景 B）。现在：
///   · `clip` = **树空间**裁剪（逻辑像素；树空间 = 控件树所在的窗口空间）；
///   · `originX/originY` = 本节点**局部原点**在树空间中的位置（= 父累计偏移
///     + 自身 bounds 原点）⇒ 子控件提交的命令按它平移（录制期平移）。
struct PaintFrame {
    XgWNode* node;        ///< 节点帧的节点；裁剪结束帧为 nullptr
    XgRectF  clip;        ///< 树空间裁剪（逻辑像素）
    float    originX;     ///< 本节点局部原点在树空间中的 X（逻辑像素）
    float    originY;     ///< 本节点局部原点在树空间中的 Y（逻辑像素）
    bool     endClip;     ///< true ⇒ 裁剪结束标记帧（与 PUSH_LAYER 配对）
};

/// 线程局部复用栈：避免遍历热路径反复分配（首次使用后不再增长）
thread_local std::vector<XgWNode*>  gWalkStack;
thread_local std::vector<int32_t>    gDepthStack;
thread_local std::vector<PaintFrame> gPaintStack;

/// 焦点环专用的两个缓冲（**不与 gWalkStack 混用**——避免嵌套调用互相踩）
thread_local std::vector<XgWNode*>  gFocusStack;
thread_local std::vector<XgWidget>  gFocusOrder;

/// 几何回写帧（待回写的节点 + 父节点在**布局空间**里的原点 + 深度）。
///
/// ⚠ **布局空间**（"布局空间"是本文件对 L6 输出坐标系的称呼）：
///   L6 把子项矩形表达在**容器自身矩形所在的空间**（实测：容器矩形在
///   (30,40) 时，子项矩形回读为 (30,40)+偏移）⇒ 即"容器的**父**空间"；
///   而控件层的 `bounds` 是**父坐标系**（父的子坐标系）⇒ 两者的原点差一个
///   **容器的原点**。回写时必须减掉它，否则父子偏移会被**重复计入**。
struct SyncFrame {
    XgWidget widget;        ///< 待回写的节点
    float    parentOffsetX; ///< 父节点在布局空间里的 X 原点
    float    parentOffsetY; ///< 父节点在布局空间里的 Y 原点
    int32_t  depth;         ///< 深度（1 = 容器的直接子项）
};

/// 绘制遍历深度（**线程局部**；> 0 ⇒ 本线程正在遍历控件树 ⇒ 禁止重入）。
///
/// ⚠ **为什么必须禁止重入**：`gPaintStack`（遍历栈）与本批次新增的平移暂存
///   接收器 / 资源 Arena（`PaintSpace.h`）都是**线程局部**的复用缓冲 ⇒ 同一
///   线程上嵌套的第二次遍历会**清空外层**的遍历栈（外层只画一半）与暂存内容
///   （命令重复/丢失）。既有"焦点环专用缓冲"（见上）也是同一问题的既有解法。
///   ⇒ 与既有"绘制期禁改状态"同一口径：**明确拒绝**，不静默产出半张图。
thread_local int32_t gTreePaintDepth = 0;

/// 记录最大树深度（CAS 循环：并发下不倒退）
void noteDepth(int32_t depth) {
    int64_t peak = gMaxDepth.load(std::memory_order_relaxed);
    while (depth > peak &&
           !gMaxDepth.compare_exchange_weak(peak, static_cast<int64_t>(depth),
                                            std::memory_order_relaxed)) {
        /* 循环直到写入成功或被更大的值抢先 */
    }
}

/* ── 样式默认值构造子 ────────────────────────────────────────────────────── */
XgStyleValue styleColor(float r, float g, float b, float a) {
    XgStyleValue value = {};
    value.type = XG_STYLE_VALUE_COLOR;
    value.color.r = r;
    value.color.g = g;
    value.color.b = b;
    value.color.a = a;
    return value;
}

XgStyleValue styleLength(float length) {
    XgStyleValue value = {};
    value.type = XG_STYLE_VALUE_LENGTH;
    value.length = length;
    return value;
}

XgStyleValue styleNumber(float number) {
    XgStyleValue value = {};
    value.type = XG_STYLE_VALUE_NUMBER;
    value.length = number;
    return value;
}

XgStyleValue styleEnum(int32_t keyword) {
    XgStyleValue value = {};
    value.type = XG_STYLE_VALUE_ENUM;
    value.enumValue = keyword;
    return value;
}

/**
 * 控件种类是否合法。
 *
 * 枚举里 **21 是空号**（控件清单从 MENU = 22 起跳），故合法性不能写成
 * "0 < kind < KIND_COUNT"——那会把 21 当成合法种类放进去。
 */
bool kindIsValid(XgWidgetKind kind) {
    switch (kind) {
        case XG_WIDGET_KIND_CUSTOM:
        case XG_WIDGET_KIND_LABEL:
        case XG_WIDGET_KIND_BUTTON:
        case XG_WIDGET_KIND_EDIT:
        case XG_WIDGET_KIND_IMAGE:
        case XG_WIDGET_KIND_PANEL:
        case XG_WIDGET_KIND_SCROLL:
        case XG_WIDGET_KIND_SLIDER:
        case XG_WIDGET_KIND_TOGGLE:
        case XG_WIDGET_KIND_TEXT:
        case XG_WIDGET_KIND_VIEW:
        case XG_WIDGET_KIND_IMMUTABLE:
        case XG_WIDGET_KIND_STACK:
        case XG_WIDGET_KIND_TABS:
        case XG_WIDGET_KIND_SPLITTER:
        case XG_WIDGET_KIND_COMBO:
        case XG_WIDGET_KIND_LIST:
        case XG_WIDGET_KIND_TREE:
        case XG_WIDGET_KIND_TABLE:
        case XG_WIDGET_KIND_MENU:
        case XG_WIDGET_KIND_TOOLBAR:
        case XG_WIDGET_KIND_STATUSBAR:
        case XG_WIDGET_KIND_TOOLTIP:
        case XG_WIDGET_KIND_POPUP:
        case XG_WIDGET_KIND_PROGRESS:
        case XG_WIDGET_KIND_SEPARATOR:
            return true;
        default:
            return false;
    }
}

/* ── 内部解析与状态辅助 ──────────────────────────────────────────────────── */
XgStatus coreAffinity(const XgWNode* node) {
    if (node->affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    return XG_OK;
}

/**
 * 内部解析（校验分区、槽位与世代号）。
 *
 * @param[in]  handle      句柄。
 * @param[in]  allowRetired true ⇒ **允许**命中"已退役"节点（释放路径专用）。
 * @param[out] out         节点指针（失败时不写）。
 * @return XG_OK 成功；XG_BAD_PARAM 句柄为空；XG_STALE_HANDLE 悬空；
 *         XG_WRONG_PARTITION 分区不符。
 *
 * ⚠ **为什么要有 allowRetired**：退役态让**句柄**立刻悬空（这是对外契约），
 *   但**内存**仍走延迟释放路径 ⇒ 释放段（泵）必须还能找到那个节点，否则节点
 *   永远不会被回收 ⇒ 泄漏。⇒ 对外解析一律 allowRetired=false（退役即
 *   `XG_STALE_HANDLE`），只有释放段用 true。
 */
XgStatus coreLookupInternal(XgHandle handle, bool allowRetired, XgWNode** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (XgHandle_IsNull(handle)) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_AskPartition(handle) != XG_WIDGET_PARTITION) {
        return XG_WRONG_PARTITION;
    }
    WidgetTable& table = widgetTable();
    std::lock_guard<std::mutex> lock(table.mutex);
    const uint32_t slot = XgHandle_AskSlot(handle);
    const uint32_t index = slotCellFind(table.cells, table.cellMask, slot);
    if (index == kSlotMiss) {
        return XG_STALE_HANDLE;  /* 槽位从未存在，或已退役摘除 */
    }
    XgWNode* node = table.cells[index].node;
    if (node == nullptr) {
        return XG_STALE_HANDLE;  /* 槽位空闲（已回收待复用） */
    }
    if (node->gen != XgHandle_AskGen(handle)) {
        return XG_STALE_HANDLE;
    }
    if (!allowRetired && node->retired) {
        return XG_STALE_HANDLE;  /* 已退役 ⇒ 句柄立刻悬空（内存延后释放） */
    }
    *out = node;
    return XG_OK;
}

/// 解析句柄并校验线程亲和（wantItem = true 时拒绝绘制项）
XgStatus coreResolve(XgHandle handle, bool wantWidget, XgWNode** out) {
    XgWNode* node = nullptr;
    XgStatus st = XgWidgetCore_Lookup(handle, &node);
    if (st != XG_OK) {
        return st;
    }
    if (wantWidget && node->isItem) {
        return XG_BAD_PARAM;
    }
    st = coreAffinity(node);
    if (st != XG_OK) {
        return st;
    }
    *out = node;
    return XG_OK;
}

/// 是否处于绘制回调内（修改型 API 必须拒绝）
bool corePaintActive() {
    return gPaintDepth.load(std::memory_order_relaxed) > 0;
}

/// 是否处于派发栈/绘制回调内（立即释放必须拒绝）
bool coreBusy() {
    return (gPaintDepth.load(std::memory_order_relaxed) +
            gDispatchDepth.load(std::memory_order_relaxed)) > 0;
}

/**
 * 量取子树高度（层级数；叶子为 1）。
 *
 * 用显式栈而非递归——树深由用户数据决定。栈缓冲是线程局部复用的，热路径
 * 不产生堆分配。
 */
int32_t coreSubtreeHeight(XgWNode* root) {
    int32_t deepest = 0;
    gWalkStack.clear();
    gDepthStack.clear();
    gWalkStack.push_back(root);
    gDepthStack.push_back(0);
    while (!gWalkStack.empty()) {
        XgWNode* current = gWalkStack.back();
        gWalkStack.pop_back();
        const int32_t depth = gDepthStack.back();
        gDepthStack.pop_back();
        if (depth > deepest) {
            deepest = depth;
        }
        for (XgWNode* child = current->firstChild; child != nullptr;
             child = child->nextSibling) {
            gWalkStack.push_back(child);
            gDepthStack.push_back(depth + 1);
        }
    }
    return deepest + 1;
}

/**
 * 把子树整体平移层级（挂载/摘除时调用；显式栈）。
 *
 * **必须整棵子树一起平移**：挂载改变的是"根的层级"，而子孙的层级是相对根的
 * ——只改根不改子孙，下一次深度检查就会用错数据（09 篇 §2.3 的深度上限是
 * 硬约束，算错等于没有）。
 */
void coreShiftDepths(XgWNode* root, int32_t delta) {
    if (root == nullptr || delta == 0) {
        return;
    }
    gWalkStack.clear();
    gWalkStack.push_back(root);
    while (!gWalkStack.empty()) {
        XgWNode* current = gWalkStack.back();
        gWalkStack.pop_back();
        current->depth += delta;
        for (XgWNode* child = current->firstChild; child != nullptr;
             child = child->nextSibling) {
            gWalkStack.push_back(child);
        }
    }
}

/**
 * 仅改指针的摘除（不动层级）。
 *
 * 释放子树时用这个：**逐个摘除时平移层级是白做工**——子树整体要没了，
 * 层级是多少已无意义，而平移会让整体释放退化成 O(n²)。
 */
void coreUnlink(XgWNode* node) {
    if (node == nullptr) {
        return;
    }
    XgWNode* parent = node->parent;
    if (parent == nullptr) {
        return;
    }
    if (node->prevSibling != nullptr) {
        node->prevSibling->nextSibling = node->nextSibling;
    } else {
        parent->firstChild = node->nextSibling;
    }
    if (node->nextSibling != nullptr) {
        node->nextSibling->prevSibling = node->prevSibling;
    } else {
        parent->lastChild = node->prevSibling;
    }
    node->prevSibling = nullptr;
    node->nextSibling = nullptr;
    node->parent = nullptr;
    parent->dirtyRelayout = true;
    parent->dirtyRepaint = true;
}

/**
 * 释放子树（显式栈；子节点先于父节点释放）。
 *
 * 父子顺序重要：父节点释放后子节点的 parent 指针会悬空，故先把子节点摘下
 * 再压栈，逐个释放。
 */
void coreReleaseSubtree(XgWNode* root) {
    if (root == nullptr) {
        return;
    }
    gWalkStack.clear();
    gWalkStack.push_back(root);
    while (!gWalkStack.empty()) {
        XgWNode* current = gWalkStack.back();
        gWalkStack.pop_back();
        while (current->firstChild != nullptr) {
            XgWNode* child = current->firstChild;
            coreUnlink(child);
            gWalkStack.push_back(child);
        }
        /* ⚠ 释放前必须把要用到的字段取出来：FreeNode 之后节点内存即失效 */
        const bool isItem = current->isItem;
        /* 通知 L6 丢弃该句柄的滚动状态（L7 → L6 是合法的向下依赖）。
         * ⚠ 必须在 FreeNode **之前**调用——之后句柄已失效。 */
        (void)XgScroll_Release(current->handle);
        /* 解除样式绑定（样式引擎的旁表按句柄索引 ⇒ 控件释放后必须解绑，
         * 否则旁表里的快照会一直指向已释放的控件）。 */
        (void)xgui_style::XgI_StyleUnbindWidget(current->handle);
        current->state = XG_WIDGET_STATE_DESTROYED;
        if (current->pendingCounted) {
            current->pendingCounted = false;
            if (!isItem) {
                gPending.fetch_sub(1, std::memory_order_relaxed);
            }
        }
        XgWidgetCore_FreeNode(current);
    }
}

/**
 * 把子树标记为 DEFERRED_DELETE（显式栈）。
 *
 * 容器被销毁时其子孙必须一起离开树——否则会出现"父已死、子仍挂在死父的
 * 子链上"的破链状态，后续遍历会访问到已释放的父。
 *
 * @param[in] root   子树根。
 * @param[in] retire true ⇒ 同时置**退役态**（句柄立刻悬空；见文件头"退役态"段）。
 */
void coreMarkSubtreeDeferred(XgWNode* root, bool retire) {
    gWalkStack.clear();
    gWalkStack.push_back(root);
    while (!gWalkStack.empty()) {
        XgWNode* current = gWalkStack.back();
        gWalkStack.pop_back();
        current->state = XG_WIDGET_STATE_DEFERRED_DELETE;
        if (retire) {
            current->retired = true;  /* 句柄立刻悬空（内存仍待泵回收） */
        }
        if (!current->pendingCounted) {
            current->pendingCounted = true;
            if (!current->isItem) {
                gPending.fetch_add(1, std::memory_order_relaxed);
            }
        }
        for (XgWNode* child = current->firstChild; child != nullptr;
             child = child->nextSibling) {
            gWalkStack.push_back(child);
        }
    }
}

/* ── 焦点环（focus ring）与 Tab 序 ─────────────────────────────────────────── */

/**
 * 控件是否持有键盘焦点（读交互状态位）。
 *
 * ⚠ **焦点位住在交互层的旁表里**（`XG_STATE_FOCUSED`），不在控件节点上——
 *   那样 a11y 状态映射、样式失效与焦点环读的是**同一份事实**，不会出现
 *   "a11y 说有焦点、焦点环说没有"的双源分叉。
 */
bool coreHasFocus(const XgWNode* node) {
    return (xgui::widget::InteractionStateBits(node->handle) & XG_STATE_FOCUSED) != 0u;
}

/// 控件是否被禁用（`XG_STATE_DISABLED` 置位）。
bool coreIsDisabled(const XgWNode* node) {
    return (xgui::widget::InteractionStateBits(node->handle) & XG_STATE_DISABLED) != 0u;
}

/**
 * 该控件是否被 a11y 侧标为**装饰性**（不进朗读序列 ⇒ 不进 Tab 序）。
 *
 * **判据（三条同时成立）**：控件**有可访问影子**（已注册）、却**不在朗读
 * 序列里**（a11y 父为空）、且它**有已注册的祖先**。最后一条排除"孤儿
 * 影子"——自己就是朗读序列之根的控件，a11y 父同样为空，但它是**正常**的。
 *
 * 装饰性标记的实现正是"把影子摘出朗读序列"，故这三条恰好刻画了它。
 * ⚠ 本层**不读 a11y 的私有表**（兄弟模块的内部状态），只问公共查询面。
 */
bool coreIsDecorative(const XgWNode* node) {
    XgHandle a11yParent = XG_HANDLE_NULL;
    const XgStatus st = XgA11y_AskParent(node->handle, &a11yParent);
    if (st == XG_A11Y_NOT_REGISTERED) {
        return false;  /* 没有影子 ⇒ 没有装饰标记 */
    }
    if (st != XG_OK) {
        return false;  /* 读不到 ⇒ 不武断判装饰 */
    }
    if (a11yParent != XG_HANDLE_NULL) {
        return false;  /* 在朗读序列里 ⇒ 不是装饰 */
    }
    for (const XgWNode* ancestor = node->parent; ancestor != nullptr;
         ancestor = ancestor->parent) {
        XgA11yRole role = XG_A11Y_ROLE_NONE;
        if (XgA11y_AskRole(ancestor->handle, &role) == XG_OK &&
            role != XG_A11Y_ROLE_NONE) {
            return true;  /* 有已注册的祖先 ⇒ 本控件已被摘出朗读序列 */
        }
    }
    return false;
}

/**
 * 该控件是否**可获焦**（进 Tab 序）。
 *
 * 判据（公共面冻结的契约）：未被禁用（`XG_STATE_DISABLED` 未置）且**非装饰**。
 * 绘制项（`isItem`）没有交互语义 ⇒ 不可获焦。
 */
bool coreFocusable(const XgWNode* node) {
    if (node->isItem) {
        return false;
    }
    if (coreIsDisabled(node)) {
        return false;
    }
    return !coreIsDecorative(node);
}

/**
 * 按**文档序**收集子树内可获焦的控件（父先于子、兄弟按挂载序）。
 *
 * ⚠ **显式栈、禁递归**（01 篇 L018）：树深由用户数据决定。
 * ⚠ 兄弟顺序取**子链顺序**（= 挂载序），**不取注册序**——注册时刻与"谁先念"
 *   无关；朗读序与 Tab 序必须同构（09 篇 §7.1），二者都以文档序为准。
 */
void coreCollectFocusOrder(XgWNode* root, std::vector<XgWidget>* out) {
    out->clear();
    gFocusStack.clear();
    gFocusStack.push_back(root);
    while (!gFocusStack.empty()) {
        XgWNode* current = gFocusStack.back();
        gFocusStack.pop_back();
        if (current->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
            continue;  /* 已摘除 ⇒ 不可见 */
        }
        if (coreFocusable(current)) {
            out->push_back(current->handle);
        }
        /* 逆序压栈 ⇒ 出栈顺序即子链顺序（= 文档序） */
        for (XgWNode* child = current->lastChild; child != nullptr;
             child = child->prevSibling) {
            gFocusStack.push_back(child);
        }
    }
}

/**
 * 清掉**同树**内其它控件的焦点（焦点至多一个）。
 *
 * ⚠ "同一窗口内"在本层落为"**同一棵控件树**内"：L7 没有窗口对象，L8 的
 *   窗口托管一棵控件树 ⇒ 树根就是窗口内的焦点域边界。
 */
void coreClearOtherFocus(XgWNode* target) {
    XgWNode* root = target;
    while (root->parent != nullptr) {
        root = root->parent;
    }
    gFocusStack.clear();
    gFocusStack.push_back(root);
    while (!gFocusStack.empty()) {
        XgWNode* current = gFocusStack.back();
        gFocusStack.pop_back();
        if (current != target && current->state != XG_WIDGET_STATE_DEFERRED_DELETE &&
            coreHasFocus(current)) {
            (void)xgui::widget::InteractionFocusOut(current->handle);
        }
        for (XgWNode* child = current->lastChild; child != nullptr;
             child = child->prevSibling) {
            gFocusStack.push_back(child);
        }
    }
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 层内核对接口（供兄弟层调用；实现见 WidgetCore.h 的声明）
 * ──────────────────────────────────────────────────────────────────────── */

XgStatus XgWidgetCore_Lookup(XgHandle handle, XgWNode** out) {
    return coreLookupInternal(handle, /*allowRetired=*/false, out);
}

XgStatus XgWidgetCore_CreateNode(XgWidgetKind kind, bool isItem, XgWNode** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败路径不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则；内部头
     *   `WidgetCore.h` 的 `@param[out] out 节点指针（失败时不写）`）：
     *   下面的**分配失败**与**槽位登记失败**两条失败出口都不得先写 `out`
     *   ⇒ 调用方在失败后读到的仍是自己传入的值（"半写状态"与"结果为空"
     *   不可区分 ⇒ 禁止）。★ 哨兵写只能落在**成功路径**上（末尾统一写出节点）。 */

    void* memory = nullptr;
    XgStatus st = XgMem_Alloc(sizeof(XgWNode), &memory);
    if (st != XG_OK) {
        return st;
    }
    XgWNode* node = static_cast<XgWNode*>(memory);
    memset(node, 0, sizeof(*node));

    WidgetTable& table = widgetTable();
    std::lock_guard<std::mutex> lock(table.mutex);

    uint32_t slot = 0;
    bool haveSlot = false;
    while (!table.freeSlots.empty()) {
        const uint32_t candidate = table.freeSlots.back();
        table.freeSlots.pop_back();
        const uint32_t index = slotCellFind(table.cells, table.cellMask, candidate);
        if (index == kSlotMiss) {
            continue;  /* 理论不可达：退役的槽位不入空闲栈 */
        }
        if (table.cells[index].nextGen > kMaxGen) {
            /* 世代号饱和 ⇒ 该槽位永久退役（不复用），与 L0 对象表语义一致
             * ⇒ 从表里摘除（否则墓碑会永久累积 ⇒ 槽位表单调增长）。 */
            slotTableErase(table, candidate);
            continue;
        }
        slot = candidate;
        haveSlot = true;
        break;
    }
    if (!haveSlot) {
        /* 新槽位：编号单调递增（与稠密数组版的"下标 = 槽位号"完全同序 ⇒
         * **句柄值逐位相同**）。 */
        slot = table.nextSlotId++;
        (void)slotTableInsert(table, slot);
    }
    const uint32_t index = slotCellFind(table.cells, table.cellMask, slot);
    if (index == kSlotMiss) {
        /* 理论不可达（槽位刚登记过）⇒ 保守失败，绝不写坏内存。 */
        XgMem_Free(node);
        return XG_OOM;
    }
    SlotCell& cell = table.cells[index];
    const uint16_t nextGen = cell.nextGen;
    const uint8_t gen = static_cast<uint8_t>(nextGen);
    cell.nextGen = static_cast<uint16_t>(nextGen + 1u);

    node->handle = XgHandle_Make(slot, gen, XG_WIDGET_PARTITION);
    node->kind = kind;
    node->state = XG_WIDGET_STATE_CREATED;
    node->gen = gen;
    node->slot = slot;
    node->depth = 1;  /* 层级：自身成树时为 1 */
    node->isItem = isItem;
    node->affinity = XgThread_Current();
    cell.node = node;

    /* 统计（**创建侧**）：口径 = "**每个控件节点恰好配对计一次**" ⇒ 计数点必须与
     * 释放点成对（见 `XgWidgetCore_FreeNode`）⇒ **内部创建路径**（本函数直调）与
     * **公共创建路径**（`XgWidget_Create`）同一口径 ⇒ 内部创建的节点经作用域销毁
     * 路径销毁时，创建/销毁计数同样对称（此前创建侧只在公共路径计数 ⇒ 不对称）。
     * ⚠ 绘制项（isItem）不是控件 ⇒ 不计入控件统计（与销毁侧同口径）。 */
    if (!isItem) {
        gCreated.fetch_add(1, std::memory_order_relaxed);
    }

    *out = node;
    return XG_OK;
}

void XgWidgetCore_FreeNode(XgWNode* node) {
    if (node == nullptr) {
        return;
    }
    WidgetTable& table = widgetTable();
    {
        std::lock_guard<std::mutex> lock(table.mutex);
        const uint32_t index = slotCellFind(table.cells, table.cellMask, node->slot);
        if (index != kSlotMiss && table.cells[index].node == node) {
            table.cells[index].node = nullptr;
            if (table.cells[index].nextGen <= kMaxGen) {
                table.freeSlots.push_back(node->slot);
            } else {
                /* 世代号饱和 ⇒ 该槽位永久退役（索引永不复用）⇒ **从表里摘除**
                 * ⇒ 槽位表不再随对象生命周期单调增长（RSS 曲线平坦的关键：
                 * 实测修前 863~1055 KiB/min ⇒ 修后须 ≤ 5 KiB/min）。 */
                slotTableErase(table, node->slot);
            }
        }
    }
    /* 统计（**销毁侧**）：与创建侧同一口径（每建必配对计一次）⇒ 节点**真正归还
     * 内存**时才计数（退役态 ⇒ 泵跑之前不计数 ⇒ "内存延后释放"仍可观测）。
     * ⚠ 绘制项不是控件 ⇒ 不计入控件统计（与创建侧同口径）。 */
    if (!node->isItem) {
        gDestroyed.fetch_add(1, std::memory_order_relaxed);
    }
    XgMem_Free(node);
}

/**
 * 退役一棵子树：句柄**立刻悬空** + 立即摘链 + 内存**延迟释放**。
 *
 * ⚠ **为什么要有第三态**：L7 的删除是两段式（`XgWidget_RequestDestroy` 摘除 +
 *   泵里释放）⇒ 泵运行前句柄**仍解析成功** ⇒ 宿主"嵌套结束后重新校验"
 *   （10 篇 §4.2 / F-17）会把"已摘除"误判成"仍有效"。⇒ 退役态只改**句柄层面**
 *   的可见性：解析立刻返回 `XG_STALE_HANDLE`，而**内存仍由既有泵路径回收**
 *   （泵/回收时机不变）⇒ 既能立刻判失效，又不引入"悬空即释放"的早崩风险。
 *
 * @param[in] node 节点（不得为空）。
 * @return XG_OK 成功；已退役 ⇒ 幂等返回 XG_OK（不重复计数、不重复入队）。
 * @retval XG_BAD_PARAM node 为空。
 */
XgStatus XgWidgetCore_RetireNode(XgWNode* node) {
    if (node == nullptr) {
        return XG_BAD_PARAM;
    }
    if (node->retired) {
        return XG_OK;  /* 幂等：已退役 ⇒ 不重复入队（否则会重复释放） */
    }
    /* ① 退役：整棵子树的句柄立刻悬空（状态同步转 DEFERRED_DELETE + 计待释放数） */
    coreMarkSubtreeDeferred(node, /*retire=*/true);
    /* ② 摘除段：立即离开父链（用户看不到已退役控件） */
    XgWidgetCore_Detach(node);
    /* ③ 释放段：进**既有**待释放队列 ⇒ 泵/回收时机不变 */
    WidgetTable& table = widgetTable();
    {
        std::lock_guard<std::mutex> lock(table.mutex);
        table.pending.push_back(node->handle);
    }
    return XG_OK;
}

/**
 * 作用域退出时的 L7 销毁原语（"退役"语义）。
 *
 * ⚠ **一律按句柄解析**：登记时传入的用户上下文（节点指针）**可能已失效**
 *   （对象已被宿主提前销毁）⇒ 解引用它就是释放后使用。⇒ 解析失败 ⇒ 什么都不做
 *   （引擎对销毁回调的规定：必须容忍"对象已经不在了"）。
 *
 * @param[in] h    对象句柄。
 * @param[in] user 登记时传入的上下文（**不得解引用**）。
 */
void XgWidgetCore_ScopeDestroy(XgHandle h, void* user) {
    (void)user;  /* 上下文可能已失效 ⇒ 一律按句柄解析 */
    XgWNode* node = nullptr;
    if (coreLookupInternal(h, /*allowRetired=*/true, &node) != XG_OK) {
        return;  /* 容忍"对象已经不在了" */
    }
    (void)XgWidgetCore_RetireNode(node);
}

/// 把控件的样式相关快照喂给样式引擎（旁表登记）。
///
/// ⚠ **为什么由控件层喂**：样式引擎自持"样式相关快照"（kind/state/id/class/父链），
///   公共面**没有**交互状态掩码的查询入口（`XgInteraction_AskState` 属兄弟模块）
///   ⇒ 样式引擎若自己去问，可用性就会取决于兄弟模块的交付时序（StyleEngine.h 的
///   文件头已定此纪律）。
/// ⚠ **无锁序风险**：样式引擎**只写自己的旁表**，不回访控件树 ⇒ 此处调用不会
///   形成"控件表锁 → 样式锁 → 控件表锁"的环。
/// @note **"交互状态变化"这一路尚未接线**：交互状态机的状态写入发生在**持交互锁**
///       的内部原语里，回调样式引擎会形成"交互锁 → 样式锁"的顺序；而样式编译
///       路径会回访控件 ⇒ 存在锁序反转风险。⇒ 该路需要一条明确的兄弟模块失效
///       通知协议，已登记为设计待定（台账 A-048）。
void bindStyleSnapshot(XgWNode* node) {
    if (node == nullptr) {
        return;
    }
    xgui_style::StyleWidgetInfo info;
    memset(&info, 0, sizeof(info));
    info.kind = static_cast<int32_t>(node->kind);
    info.state = 0u;
    uint32_t bits = 0u;
    if (XgInteraction_AskState(node->handle, &bits) == XG_OK) {
        info.state = bits;
    }
    info.parent = (node->parent != nullptr) ? node->parent->handle : XG_HANDLE_NULL;
    (void)xgui_style::XgI_StyleBindWidget(node->handle, &info);
}

XgStatus XgWidgetCore_Attach(XgWNode* node, XgWNode* parent) {
    if (node == nullptr || parent == nullptr) {
        return XG_BAD_PARAM;
    }
    const int32_t depth = parent->depth + 1;
    if (depth > XG_WIDGET_TREE_DEPTH_MAX) {
        return XG_LAYOUT_DEPTH_LIMIT;
    }
    node->prevSibling = parent->lastChild;
    node->nextSibling = nullptr;
    if (parent->lastChild != nullptr) {
        parent->lastChild->nextSibling = node;
    } else {
        parent->firstChild = node;
    }
    parent->lastChild = node;
    node->parent = parent;
    /* 层级 = 相对根的层号：整棵子树一起平移 */
    coreShiftDepths(node, depth - node->depth);
    node->depth = depth;
    parent->dirtyRelayout = true;
    parent->dirtyRepaint = true;
    noteDepth(depth);
    /* 挂载时按 kind 自动登记默认可访问角色。
     * ⚠ **必须在挂载之后登记**：a11y 影子要挂进"最近的树祖先"，挂载前登记
     *   会留下**没有父链的孤儿子节点** ⇒ `XgA11y_ValidateTree` 报"父链断裂"。
     *   （游离控件不登记：它还不可见，a11y 门禁的"可见可绘制"前提不成立。）
     * ⚠ 登记的是**默认角色**，控件随后可显式覆盖一次（列表项 ⇒ LIST_ITEM…）。 */
    (void)XgIA11y_AutoRegister(node->handle, node->kind);
    /* 样式快照随挂载登记（样式引擎自持旁表，不回访控件树） */
    bindStyleSnapshot(node);
    return XG_OK;
}

void XgWidgetCore_Detach(XgWNode* node) {
    if (node == nullptr) {
        return;
    }
    XgWNode* parent = node->parent;
    if (parent == nullptr) {
        node->depth = 1;  /* 游离节点自成一棵树（层级 1） */
        return;
    }
    const int32_t previous = node->depth;
    coreUnlink(node);
    /* 摘除后本节点成为独立树的根 ⇒ 层级回到 1，子孙随之平移 */
    coreShiftDepths(node, 1 - previous);
    node->depth = 1;
}

/* ── 子项裁剪（面板裁剪落点） ─────────────────────────────────────────────── */


/// 逻辑像素矩形 → 设备像素矩形（与控件层 `toDeviceRect` 同口径：原点向下取整、
/// 远边向上取整 ⇒ 裁剪不吞掉半像素）。
XgRectI toDeviceRect(const XgRectF& local, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    const float x0 = std::floor(local.origin.x * s);
    const float y0 = std::floor(local.origin.y * s);
    const float x1 = std::ceil((local.origin.x + local.size.width) * s);
    const float y1 = std::ceil((local.origin.y + local.size.height) * s);
    return XgRectI_Make(static_cast<int32_t>(x0), static_cast<int32_t>(y0),
                        static_cast<int32_t>(x1 - x0), static_cast<int32_t>(y1 - y0));
}

/**
 * @brief 树空间偏移（逻辑像素）→ 设备空间偏移（整数像素）。
 *
 * ⚠ **取整口径**：**向下取整**（与 `toDeviceRect` 的原点口径一致）。理由：
 *   控件的几何是"先按局部坐标折算到设备空间、再整体平移"的 ⇒ 平移量取
 *   `floor(偏移 × 缩放)` 时，**局部原点在 (0,0)** 的控件（绝大多数）其设备
 *   原点与"直接对 (局部矩形 + 偏移) 折算"**逐位相同**（floor(0) + floor(Ox·s)
 *   = floor(Ox·s)）；取整口径若改成四舍五入，反而会差 1 像素。
 *   ⚠ **远边仍可能差 1 像素**：远边 = ceil((局部原点 + 宽)·s)，平移无法把远边
 *   的分数部分带走 ⇒ 分数缩放下最多 1px 的取整差（09 篇 §3.1.1 第 6 条风险
 *   已登记：像素基线允许 1px 级抖动）。
 *
 * @param[in] treeOffset 树空间偏移（逻辑像素）。
 * @param[in] scale      设备缩放。
 * @return 设备空间偏移（像素）。
 */
int32_t deviceShift(float treeOffset, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    return static_cast<int32_t>(std::floor(treeOffset * s));
}

/// 面板子项裁剪的判定结果。
enum PanelClipKind {
    kPanelClipOff = 0,    ///< 未开启裁剪 ⇒ 子项裁剪 = 父裁剪（行为与既有完全一致）
    kPanelClipOn = 1,     ///< 开启裁剪且交集非空 ⇒ 子项裁剪 = 父裁剪 ∩ 内容区
    kPanelClipEmpty = 2   ///< 开启裁剪但交集为空 ⇒ 整棵子树跳过（录制期剪枝）
};

/**
 * @brief 求面板的子项裁剪（"父裁剪 ∩ 面板内容区"，**树空间**）。
 *
 * **只影响绘制**：本函数不改任何节点的分配矩形 ⇒ 溢出子项仍占据其分配矩形。
 *
 * @param[in]  panel         面板控件句柄。
 * @param[in]  parentClip    父裁剪（**树空间**）。
 * @param[in]  panelOriginX  面板局部原点在树空间中的 X。
 * @param[in]  panelOriginY  面板局部原点在树空间中的 Y。
 * @param[out] outClip       子项裁剪（**树空间**）。
 * @return 判定结果（见 PanelClipKind）。
 *
 * **为什么内容区要换算到树空间**：面板内容区是**面板局部坐标**下的矩形
 * （`XgPanel_AskContentRect`），而父裁剪在树空间 ⇒ 两者不在同一空间时，
 * 求交出来的"裁剪"既不是面板的也不是树的（rev4 的两条链混空间的根因：
 * 子项的 bounds 在**面板**空间，而裁剪却在**宿主**空间 ⇒ 求交无意义）。
 * 归一后：内容区 → 树空间 ⇒ 与父裁剪同空间 ⇒ 逐层求交即得"祖先裁剪 ∩
 * 自身内容矩形"⇒ **内层无法放开祖先的裁剪**。
 */
PanelClipKind resolvePanelClip(XgWidget panel, const XgRectF& parentClip, float panelOriginX,
                               float panelOriginY, XgRectF* outClip) {
    bool wantClip = false;
    if (XgPanel_AskClipChildren(panel, &wantClip) != XG_OK || !wantClip) {
        return kPanelClipOff;  /* 未开启裁剪 ⇒ 行为与既有逐条一致 */
    }
    XgRectF content;
    if (XgPanel_AskContentRect(panel, &content) != XG_OK) {
        return kPanelClipOff;
    }
    /* 几何空间：内容区（面板局部坐标）换算到树空间。 */
    XgRectF contentTree = XgRectF_Make(panelOriginX + content.origin.x,
                                       panelOriginY + content.origin.y,
                                       content.size.width, content.size.height);
    XgRectF narrowed;
    (void)XgRectF_Intersect(&parentClip, &contentTree, &narrowed);
    if (XgRectF_IsEmpty(&narrowed)) {
        return kPanelClipEmpty;
    }
    *outClip = narrowed;
    return kPanelClipOn;
}

/**
 * @brief 在命令流里开启矩形裁剪（**树空间**矩形 → 设备像素矩形）。
 *
 * ⚠ **落点说明**：命令流既有的矩形裁剪通道是"层包围盒"——CPU 光栅把层包围盒
 * 当裁剪用（`CPURaster.cpp` 的 `layerClipEntry`）。命令流的 `clipId` 通道
 * **没有裁剪表**（07 篇 §14.1 ② 已裁定要改公共面）⇒ 暂走层通道；公共面补上
 * `XgClipEntry` 载荷后，**只需换掉本函数与其配对项**。
 */
XgStatus beginClip(XgPaintSink* sink, const XgRectF& treeClip, float scale) {
    if (sink == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgRectI rect = toDeviceRect(treeClip, scale);
    const XgDamageRect bounds = XgDamage_Make(rect.origin.x, rect.origin.y,
                                               rect.size.width, rect.size.height);
    return XgPaintSink_BeginLayer(sink, &bounds);
}

/// 关闭矩形裁剪（与 beginClip 严格配对）。
XgStatus endClip(XgPaintSink* sink) {
    if (sink == nullptr) {
        return XG_BAD_PARAM;
    }
    return XgPaintSink_EndLayer(sink);
}

XgStatus XgWidgetCore_PaintTree(XgWidget root, XgPaintCtx* ctx) {
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(root, false, &node);
    if (st != XG_OK) {
        return st;
    }

    /* **绘制期禁止重入**（同线程）：遍历栈与平移暂存资源都是线程局部的复用
     * 缓冲 ⇒ 嵌套的第二次遍历会踩掉外层的内容（外层只画一半 / 命令重复）。
     * ⇒ 明确拒绝（与既有"绘制期禁改状态"同一口径）：失败必须变成结论。 */
    if (gTreePaintDepth > 0) {
        return XG_WIDGET_BUSY;
    }

    /* 帧级重置：释放上一帧的平移资源（路径/字形实例）。 */
    (void)XgI_PaintSpace_BeginFrame();
    gTreePaintDepth += 1;

    XgPaintSink* sink = static_cast<XgPaintSink*>(ctx->cmdSink);

    /* **树空间** = 控件树所在的窗口空间。根控件没有父 ⇒ 它的 bounds 原点就是
     * 根在树空间里的位置（根的局部原点恒为 (0,0) ⇒ 根的树盒 = 它的 bounds）。
     * 入口裁剪（视口）也在树空间。 */
    const XgRectF rootBox = node->bounds;
    XgRectF entry = (ctx->clip != nullptr) ? *ctx->clip : rootBox;
    XgRectF rootClip;
    (void)XgRectF_Intersect(&entry, &rootBox, &rootClip);

    gPaintStack.clear();
    gPaintStack.push_back(PaintFrame{node, rootClip, node->bounds.origin.x,
                                     node->bounds.origin.y, false});
    gDispatchDepth.fetch_add(1, std::memory_order_relaxed);
    XgStatus result = XG_OK;
    while (!gPaintStack.empty()) {
        const PaintFrame frame = gPaintStack.back();
        gPaintStack.pop_back();
        if (frame.endClip) {
            /* 裁剪结束标记：与 beginClip 严格配对（先压栈 ⇒ 后出栈 ⇒ 裁剪在
             * **所有子项画完之后**才闭合）。 */
            (void)endClip(sink);
            continue;
        }
        XgWNode* current = frame.node;
        if (current->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
            continue;  /* 已摘除 ⇒ 不可见 */
        }
        /* 本节点的盒（**树空间**）：原点 = 本节点局部原点在树空间中的位置，
         * 尺寸 = 自身 bounds 的尺寸。 */
        const XgRectF treeBox = XgRectF_Make(frame.originX, frame.originY,
                                              current->bounds.size.width,
                                              current->bounds.size.height);
        /* 裁剪（树空间）= 父裁剪 ∩ 本节点盒。**链只有这一条**：交给控件的
         * 裁剪、面板内容区的求交、像素裁剪的层包围盒，全部取自它。 */
        XgRectF clip;
        (void)XgRectF_Intersect(&frame.clip, &treeBox, &clip);

        XgWidgetPaintFn fn = current->paintFn;
        void* user = current->paintUser;
        if (fn == nullptr && current->hasHooks) {
            fn = current->hooks.paint;
            user = nullptr;  /* 钩子表无 user 字段（契约缺口，见交付报告） */
        }
        if (fn == nullptr) {
            /* **kind 默认绘制**：既无绘制回调、又无钩子表时，按控件种类取默认
             * 绘制器（13 个行为型控件各有默认外观）。没有默认绘制器的种类
             * ⇒ 保持"不画"——**不是画一个空壳**。
             * ⚠ 取到绘制器后**仍由核心调用**：绘制期记账（禁止修改状态）在
             *   核心，默认绘制必须与自定义绘制走同一条路径。 */
            fn = XgIWidget_DefaultPaint(current->kind);
        }
        if (fn != nullptr) {
            XgPaintCtx local = *ctx;
            local.clip = &clip;
            /* **样式表**（缺口 D-09）：`XgPaintCtx.style` 承诺"本控件编译后的样式
             *   属性表（借用视图）"，而实现曾**恒传 NULL** ⇒ 宿主在绘制回调里根本
             *   查不到本控件的样式（"样式 → 绘制"链断在最后一环）。
             *   ⚠ **借用视图**：表结构存在节点里（与控件同寿），`entries` 指向
             *   样式引擎的编译产物 ⇒ **样式变更或控件解绑后即失效** ⇒ 宿主只能
             *   在本次绘制回调内使用，不得跨帧持有（见 StyleEngine.h 的 @note）。
             *   无样式表（控件未登记 / 生效链无表）⇒ 传 NULL（"没有表"）。 */
            XgStyleTable table;
            memset(&table, 0, sizeof(table));
            (void)xgui_style::XgI_StyleAskTable(current->handle, &table);
            current->styleTable = table;
            local.style = (table.entries != nullptr) ? &current->styleTable : nullptr;
            /* **录制期平移**（树的空间合成接入绘制）：控件在自己的局部原点
             * 作画 ⇒ 非零原点的控件，其命令必须按"父累计偏移 + 自身 bounds
             * 原点"平移到树空间，否则一律画在画布原点。平移量 = 树空间偏移
             * × 缩放（**向下取整**，见 `deviceShift` 的口径说明；整数偏移 +
             * 整数缩放时逐位精确）。 */
            const int32_t shiftX = deviceShift(frame.originX, ctx->scale);
            const int32_t shiftY = deviceShift(frame.originY, ctx->scale);
            gPaintDepth.fetch_add(1, std::memory_order_relaxed);
            XgStatus paintStatus = XG_OK;
            if ((shiftX == 0 && shiftY == 0) || sink == nullptr) {
                /* 零偏移（或没有接收器）⇒ 命令已在树空间 ⇒ 直接进目标接收器。 */
                paintStatus = fn(current->handle, &local, user);
            } else {
                XgPaintSink* scratch = nullptr;
                st = XgI_PaintSpace_Begin(&scratch);
                if (st != XG_OK) {
                    paintStatus = st;  /* 暂存接收器拿不到 ⇒ 画不出 ⇒ 如实报错 */
                } else {
                    local.cmdSink = scratch;
                    paintStatus = fn(current->handle, &local, user);
                    if (paintStatus == XG_OK) {
                        st = XgI_PaintSpace_Flush(scratch, sink, shiftX, shiftY);
                        if (st != XG_OK) {
                            paintStatus = st;  /* 平移/转发失败 ⇒ 如实报错 */
                        }
                    }
                }
            }
            gPaintDepth.fetch_sub(1, std::memory_order_relaxed);
            gPainted.fetch_add(1, std::memory_order_relaxed);
            if (paintStatus != XG_OK) {
                result = paintStatus;
                break;  /* 失败必须**变成结论**：不静默产出半张图 */
            }
            if (current->state < XG_WIDGET_STATE_RENDERED) {
                current->state = XG_WIDGET_STATE_RENDERED;
            }
        }

        /* ── 子项裁剪（树空间） ─────────────────────────────────────────────
         * 面板开启裁剪时：子项裁剪 = 父裁剪 ∩ 面板内容区（**只影响绘制**，
         * 节点的分配矩形一个字节都不改）。未开启时：子项裁剪 = 父裁剪（与
         * 既有行为逐条一致）。 */
        XgRectF childClip = clip;
        bool clipped = false;
        if (current->kind == XG_WIDGET_KIND_PANEL) {
            XgRectF panelClip;
            const PanelClipKind kind =
                resolvePanelClip(current->handle, clip, frame.originX, frame.originY, &panelClip);
            if (kind == kPanelClipEmpty) {
                /* 交集为空 ⇒ 整棵子树跳过（录制期剪枝，07 篇 §2.3）。 */
                continue;
            }
            if (kind == kPanelClipOn) {
                childClip = panelClip;
                clipped = true;
            }
        }

        if (clipped) {
            /* 把裁剪矩形落到命令流 ⇒ 越界子项的**像素**被裁掉。裁剪矩形是
             * **树空间**的 ⇒ 折算到设备空间后与几何同空间（rev5 归一：此前
             * 像素链在面板局部空间，与几何链差一个面板绝对偏移）。 */
            if (beginClip(sink, childClip, ctx->scale) == XG_OK) {
                /* 结束标记**先**压栈 ⇒ **后**出栈 ⇒ 裁剪覆盖整棵子子树。 */
                gPaintStack.push_back(PaintFrame{nullptr, XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f),
                                                 0.0f, 0.0f, true});
            }
        }

        /* 逆序压栈 ⇒ 出栈顺序即子链顺序（绘制顺序 = 插入顺序）。
         * 子项的树空间原点 = 本节点原点 + 子项 bounds 原点（父坐标系）。 */
        for (XgWNode* child = current->lastChild; child != nullptr;
             child = child->prevSibling) {
            gPaintStack.push_back(PaintFrame{child, childClip,
                                             frame.originX + child->bounds.origin.x,
                                             frame.originY + child->bounds.origin.y, false});
        }
    }
    gDispatchDepth.fetch_sub(1, std::memory_order_relaxed);
    gTreePaintDepth -= 1;
    return result;
}

XgStatus XgWidgetCore_Measure(XgWidget w, float availWidth, float availHeight,
                               XgMeasureMode mode, XgMeasureResult* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWNode* node = nullptr;
    /* 绘制项同样参与布局 ⇒ 度量入口对两者一视同仁 */
    XgStatus st = coreResolve(w, false, &node);
    if (st != XG_OK) {
        return st;
    }
    if (node->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
        return XG_IN_USE;
    }
    if (node->hasHooks && node->hooks.measure != nullptr) {
        XgMeasureResult result = {};
        st = node->hooks.measure(node->handle, availWidth, availHeight, mode, &result, nullptr);
        if (st != XG_OK) {
            return st;
        }
        *out = result;
    } else {
        out->width = 0.0f;
        out->height = 0.0f;
        out->baseline = -1.0f;
    }
    if (node->state == XG_WIDGET_STATE_ATTACHED) {
        node->state = XG_WIDGET_STATE_MEASURED;
    }
    return XG_OK;
}

XgStatus XgWidgetCore_Arrange(XgWidget w, const XgRectF* rect) {
    if (rect == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWNode* node = nullptr;
    /* 绘制项同样参与布局 ⇒ 布置入口对两者一视同仁 */
    XgStatus st = coreResolve(w, false, &node);
    if (st != XG_OK) {
        return st;
    }
    if (node->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
        return XG_IN_USE;
    }
    if (node->hasHooks && node->hooks.arrange != nullptr) {
        st = node->hooks.arrange(node->handle, rect, nullptr);
        if (st != XG_OK) {
            return st;
        }
    } else {
        node->bounds = *rect;
    }
    if (node->state < XG_WIDGET_STATE_ARRANGED) {
        node->state = XG_WIDGET_STATE_ARRANGED;
    }
    return XG_OK;
}

XgStatus XgWidgetCore_PumpDeferredDeletes(void) {
    if (coreBusy()) {
        return XG_WIDGET_BUSY;
    }
    WidgetTable& table = widgetTable();
    std::vector<XgHandle> pending;
    {
        std::lock_guard<std::mutex> lock(table.mutex);
        pending.swap(table.pending);
    }
    for (XgHandle handle : pending) {
        XgWNode* node = nullptr;
        /* 句柄解析自带世代号校验：已被连带释放的条目解析失败 ⇒ 跳过。
         * ⚠ **必须允许命中"已退役"节点**（allowRetired=true）：退役态让句柄对外
         *   立刻悬空，而节点的**内存**仍要在这里回收 ⇒ 用对外解析会永远找不到它
         *   ⇒ 节点永不释放 ⇒ 泄漏。 */
        if (coreLookupInternal(handle, /*allowRetired=*/true, &node) != XG_OK) {
            continue;
        }
        if (node->state != XG_WIDGET_STATE_DEFERRED_DELETE) {
            continue;
        }
        XgWidgetCore_Detach(node);
        coreReleaseSubtree(node);
    }
    return XG_OK;
}

XgStatus XgWidgetCore_Shutdown(void) {
    if (coreBusy()) {
        return XG_WIDGET_BUSY;
    }
    /* 先清控件注册表（13 个行为型控件 + 视图）：它们的状态按句柄索引存放，
     * 控件表释放后那些状态就成了悬空的引用。 */
    (void)XgIWidget_ResetControlRegistries();
    WidgetTable& table = widgetTable();
    {
        std::lock_guard<std::mutex> lock(table.mutex);
        table.pending.clear();
    }
    /* 先收集"树根"再释放：释放会改写子节点的 parent 指针，事后再判会踩悬空 */
    std::vector<XgWNode*> roots;
    {
        std::lock_guard<std::mutex> lock(table.mutex);
        for (const SlotCell& cell : table.cells) {
            if (cell.node != nullptr && cell.node->parent == nullptr) {
                roots.push_back(cell.node);
            }
        }
    }
    for (XgWNode* root : roots) {
        coreReleaseSubtree(root);
    }
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * Widget.h 的公开导出
 * ──────────────────────────────────────────────────────────────────────── */

XgStatus XgWidget_Create(XgWidgetKind kind, XgHandle parent, XgWidget* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!kindIsValid(kind)) {
        return XG_BAD_PARAM;
    }

    XgWNode* parentNode = nullptr;
    if (parent != XG_HANDLE_NULL) {
        XgStatus st = coreResolve(parent, true, &parentNode);
        if (st != XG_OK) {
            return st;
        }
        if (parentNode->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
            return XG_IN_USE;
        }
        if (parentNode->depth + 1 > XG_WIDGET_TREE_DEPTH_MAX) {
            return XG_LAYOUT_DEPTH_LIMIT;
        }
    }

    XgWNode* node = nullptr;
    XgStatus st = XgWidgetCore_CreateNode(kind, false, &node);
    if (st != XG_OK) {
        return st;
    }
    /* 作用域登记：作用域内创建的对象 ⇒ 作用域退出即失效（10 篇 §4.2 / F-17）。
     * ⚠ 登记必须发生在**写出参之前** ⇒ 登记失败时销毁刚建的节点并上抛错误，
     *   既不留"没被登记的对象"，也不把半写状态留给调用方（失败不写出参）。
     * ⚠ 通道未绑定时是**空操作**；公共面**能力缺失**（MILD）时**跳过登记**
     *   （见 `XgI_WidgetScope_Register`）⇒ 这两种状态下控件照常创建。 */
    st = XgI_WidgetScope_Register(node);
    if (st != XG_OK) {
        XgWidgetCore_FreeNode(node);  /* 登记失败 ⇒ 对象被销毁（节点尚未挂载 ⇒ 直接释放） */
        return st;
    }
    if (parentNode != nullptr) {
        st = XgWidgetCore_Attach(node, parentNode);
        if (st != XG_OK) {
            XgWidgetCore_FreeNode(node);
            return st;
        }
        node->state = XG_WIDGET_STATE_ATTACHED;
    }
    *out = node->handle;
    return XG_OK;
}

XgStatus XgWidget_RequestDestroy(XgWidget w) {
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (node->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
        return XG_OK;  /* 幂等 */
    }
    if (corePaintActive()) {
        gMutated.fetch_add(1, std::memory_order_relaxed);
        return XG_WIDGET_STATE_MUTATED;
    }

    coreMarkSubtreeDeferred(node, /*retire=*/false);
    XgWidgetCore_Detach(node);  /* 立即摘除 ⇒ 用户看不到已删控件 */

    WidgetTable& table = widgetTable();
    {
        std::lock_guard<std::mutex> lock(table.mutex);
        table.pending.push_back(node->handle);
    }
    return XG_OK;
}

XgStatus XgWidget_DestroyNow(XgWidget w) {
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (coreBusy()) {
        return XG_WIDGET_BUSY;  /* 派发栈/绘制回调内禁止立即释放 */
    }
    XgWidgetCore_Detach(node);
    coreReleaseSubtree(node);
    return XG_OK;
}

XgStatus XgWidget_AskState(XgWidget w, XgWidgetState* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    *out = node->state;
    return XG_OK;
}

XgStatus XgWidget_SetParent(XgWidget w, XgHandle parent) {
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (node->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
        return XG_IN_USE;
    }
    if (corePaintActive()) {
        gMutated.fetch_add(1, std::memory_order_relaxed);
        return XG_WIDGET_STATE_MUTATED;
    }

    XgWNode* parentNode = nullptr;
    if (parent != XG_HANDLE_NULL) {
        st = coreResolve(parent, true, &parentNode);
        if (st != XG_OK) {
            return st;
        }
        if (parentNode == node) {
            return XG_BAD_PARAM;  /* 自环 */
        }
        if (parentNode->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
            return XG_IN_USE;
        }
        /* 环检测：新父的祖先链里不得出现本节点 */
        for (XgWNode* ancestor = parentNode; ancestor != nullptr;
             ancestor = ancestor->parent) {
            if (ancestor == node) {
                return XG_BAD_PARAM;
            }
        }
        if (node->parent == parentNode) {
            return XG_OK;  /* 同一父 ⇒ 无变化（不得把子节点挪到队尾） */
        }
        /* 深度检查：按**子树高度**算（移动的是整棵子树） */
        const int32_t height = coreSubtreeHeight(node);
        if (parentNode->depth + height > XG_WIDGET_TREE_DEPTH_MAX) {
            return XG_LAYOUT_DEPTH_LIMIT;
        }
    }

    XgWNode* oldParent = node->parent;
    XgWidgetCore_Detach(node);
    if (parentNode != nullptr) {
        st = XgWidgetCore_Attach(node, parentNode);
        if (st != XG_OK) {
            if (oldParent != nullptr) {
                XgWidgetCore_Attach(node, oldParent);  /* 回滚 */
            } else {
                node->state = XG_WIDGET_STATE_CREATED;
            }
            return st;
        }
        node->state = XG_WIDGET_STATE_ATTACHED;
    } else {
        node->state = XG_WIDGET_STATE_CREATED;
        node->bounds = XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);  /* 游离 ⇒ bounds 归零 */
    }
    /* 换父改变了父链 ⇒ 样式快照要跟着更新（选择器的后代/子代关系依赖父链） */
    bindStyleSnapshot(node);
    return XG_OK;
}

XgStatus XgWidget_AskParent(XgWidget w, XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    *out = (node->parent != nullptr) ? node->parent->handle : XG_HANDLE_NULL;
    return XG_OK;
}

XgStatus XgWidget_AskChildren(XgWidget w, XgHandle* buf, int32_t cap, int32_t* count) {
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    if (cap < 0) {
        return XG_BAD_PARAM;
    }
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }

    int32_t total = 0;
    for (XgWNode* child = node->firstChild; child != nullptr; child = child->nextSibling) {
        total++;
    }
    *count = total;
    if (buf == nullptr || cap == 0) {
        return XG_OK;  /* 两段式：只取数量 */
    }
    if (cap < total) {
        return XG_OVERFLOW;  /* 容量不足（已写入需求数） */
    }
    int32_t index = 0;
    for (XgWNode* child = node->firstChild; child != nullptr; child = child->nextSibling) {
        buf[index++] = child->handle;
    }
    return XG_OK;
}

XgStatus XgWidget_AskKind(XgWidget w, XgWidgetKind* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    *out = node->kind;
    return XG_OK;
}

XgStatus XgWidget_SetKind(XgWidget w, XgWidgetKind kind) {
    if (!kindIsValid(kind)) {
        return XG_BAD_PARAM;
    }
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (corePaintActive()) {
        gMutated.fetch_add(1, std::memory_order_relaxed);
        return XG_WIDGET_STATE_MUTATED;
    }
    if (node->state != XG_WIDGET_STATE_CREATED) {
        return XG_WIDGET_KIND_LOCKED;  /* 已挂载 ⇒ 种类锁定 */
    }
    node->kind = kind;
    return XG_OK;
}

XgStatus XgWidget_AskBounds(XgWidget w, XgRectF* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    *out = node->bounds;
    return XG_OK;
}

XgStatus XgWidget_SetBounds(XgWidget w, const XgRectF* rect) {
    /* ① 入参校验（**先于句柄解析**：与邻近导出的口径一致）。
     *   · 空指针 ⇒ 参数错误；
     *   · 宽/高为负 ⇒ 参数错误。⚠ `XgRectF_Make` 会把负值**归零** ⇒ 这里若不
     *     拒，"负宽"会被静默变成 0 宽 ⇒ 宿主以为自己摆了一个 100 宽的控件；
     *   · NaN/Inf ⇒ 参数错误。⚠ 负宽检查对 NaN **恒假**（NaN 的任何比较都是
     *     false）⇒ 必须显式查有限性，否则 NaN 会一路写进 bounds ⇒ 后续几何
     *     运算整条链被污染（且绘制期不报错 ⇒ 静默画不出东西）。
     *   ⇒ 失败一律**在写之前**返回 ⇒ 现有 bounds 一个字节都不动。 */
    if (rect == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!std::isfinite(rect->origin.x) || !std::isfinite(rect->origin.y) ||
        !std::isfinite(rect->size.width) || !std::isfinite(rect->size.height)) {
        return XG_BAD_PARAM;
    }
    if (rect->size.width < 0.0f || rect->size.height < 0.0f) {
        return XG_BAD_PARAM;
    }

    /* ② 句柄解析（**既有**错误码口径：空句柄/异分区 ⇒ XG_BAD_PARAM、悬空 ⇒
     *    XG_STALE_HANDLE、异线程 ⇒ XG_WRONG_THREAD；不新造错误码）。 */
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    /* ③ 已摘除待释放 ⇒ 不可再写几何（与 `XgWidgetCore_Arrange` 同口径）。 */
    if (node->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
        return XG_IN_USE;
    }
    /* ④ 绘制期禁改（09 篇 §3.3）：半更新画面 ⇒ 拒绝，且**不改** bounds。 */
    if (corePaintActive()) {
        gMutated.fetch_add(1, std::memory_order_relaxed);
        return XG_WIDGET_STATE_MUTATED;
    }

    /* ⑤ 写入。
     *   ⚠ **直接写**（不走 arrange 回调）：本导出是"宿主写矩形"的**权威**入口 ⇒
     *     读回必须**逐位**相等；而 arrange 回调是**布局阶段**的通知（回调本身
     *     不写 bounds）⇒ 走它会让"读回逐位相等"变成有条件承诺。
     *   ⇒ bounds 的写入者因此有**两个**：布局侧（`XgWidgetCore_Arrange`，子树
     *     几何）与本导出（宿主侧，根容器/自由摆放）⇒ 所有权边界由公共面契约
     *     表达：**宿主写根、布局写子**（受管辖子项的值会被下一次求解覆盖）。 */
    node->bounds = *rect;
    if (node->state < XG_WIDGET_STATE_ARRANGED) {
        node->state = XG_WIDGET_STATE_ARRANGED;
    }

    /* ⑥ 失效传播：**复用**既有通路（几何 ⇒ 重排；外观 ⇒ 重绘），不另造一套。
     *   ⚠ `XgWidget_QueueRelayout` 的既有语义会把 ARRANGED/RENDERED **回退**到
     *     MEASURED（"几何失效 ⇒ 回退"）⇒ 设置之后本控件处于"待重排"态 ⇒ 布局
     *     求解（`XgWidget_SyncLayoutGeometry`）后回到 ARRANGED。 */
    (void)XgWidget_QueueRelayout(w);
    (void)XgWidget_QueueRepaint(w);
    return XG_OK;
}

XgStatus XgWidget_QueueRelayout(XgWidget w) {
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (corePaintActive()) {
        gMutated.fetch_add(1, std::memory_order_relaxed);
        return XG_WIDGET_STATE_MUTATED;
    }
    /* 子树级失效：沿父链向上打标记（零分配） */
    for (XgWNode* current = node; current != nullptr; current = current->parent) {
        current->dirtyRelayout = true;
        if (current->state == XG_WIDGET_STATE_ARRANGED ||
            current->state == XG_WIDGET_STATE_RENDERED) {
            current->state = XG_WIDGET_STATE_MEASURED;  /* 几何失效 ⇒ 回退 */
        }
    }
    return XG_OK;
}

XgStatus XgWidget_QueueRepaint(XgWidget w) {
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (corePaintActive()) {
        gMutated.fetch_add(1, std::memory_order_relaxed);
        return XG_WIDGET_STATE_MUTATED;
    }
    /* 外观失效：只打标记，不改状态（几何与外观是两条正交通路） */
    for (XgWNode* current = node; current != nullptr; current = current->parent) {
        current->dirtyRepaint = true;
    }
    return XG_OK;
}

XgStatus XgWidget_SetPaintHandler(XgWidget w, XgWidgetPaintFn fn, void* user) {
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (corePaintActive()) {
        gMutated.fetch_add(1, std::memory_order_relaxed);
        return XG_WIDGET_STATE_MUTATED;
    }
    if (node->hasHooks && node->hooks.paint != nullptr) {
        return XG_WIDGET_HOOK_CONFLICT;  /* 钩子表已注册绘制回调 */
    }
    node->paintFn = fn;
    node->paintUser = user;
    node->dirtyRepaint = true;
    return XG_OK;
}

XgStatus XgWidget_SetHooks(XgWidget w, const XgWidgetHooks* hooks) {
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (corePaintActive()) {
        gMutated.fetch_add(1, std::memory_order_relaxed);
        return XG_WIDGET_STATE_MUTATED;
    }
    if (hooks == nullptr) {
        node->hooks = XgWidgetHooks{};
        node->hasHooks = false;
        return XG_OK;
    }
    if (hooks->structSize != static_cast<int32_t>(sizeof(XgWidgetHooks))) {
        return XG_BAD_PARAM;
    }
    if (node->hasHooks) {
        return XG_WIDGET_HOOK_CONFLICT;  /* 已注册钩子表 */
    }
    if (node->paintFn != nullptr) {
        return XG_WIDGET_HOOK_CONFLICT;  /* 与已注册回调冲突 */
    }
    node->hooks = *hooks;
    node->hasHooks = true;
    return XG_OK;
}

XgStatus XgStyle_AskDefault(XgWidgetKind kind, XgStylePropId prop, XgStyleValue* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!kindIsValid(kind)) {
        return XG_BAD_PARAM;
    }

    /* 通用文本属性：所有控件种类共有（兜底层的最小可用集） */
    switch (prop) {
        case XG_STYLE_PROP_COLOR:
            *out = styleColor(0.0f, 0.0f, 0.0f, 1.0f);
            return XG_OK;
        case XG_STYLE_PROP_FONT_SIZE:
            *out = styleNumber(13.0f);
            return XG_OK;
        case XG_STYLE_PROP_LINE_HEIGHT:
            *out = styleNumber(1.2f);
            return XG_OK;
        case XG_STYLE_PROP_TEXT_ALIGN:
            *out = styleEnum(0);
            return XG_OK;
        default:
            break;
    }

    /* 种类专有属性 */
    switch (kind) {
        case XG_WIDGET_KIND_BUTTON:
            if (prop == XG_STYLE_PROP_BACKGROUND_COLOR) {
                *out = styleColor(0.25f, 0.25f, 0.25f, 1.0f);
                return XG_OK;
            }
            if (prop == XG_STYLE_PROP_BORDER_RADIUS) {
                *out = styleLength(4.0f);
                return XG_OK;
            }
            if (prop == XG_STYLE_PROP_PADDING) {
                *out = styleLength(8.0f);
                return XG_OK;
            }
            break;
        case XG_WIDGET_KIND_PANEL:
            if (prop == XG_STYLE_PROP_BACKGROUND_COLOR) {
                *out = styleColor(0.0f, 0.0f, 0.0f, 0.0f);  /* 透明 */
                return XG_OK;
            }
            break;
        case XG_WIDGET_KIND_SEPARATOR:
            if (prop == XG_STYLE_PROP_BACKGROUND_COLOR) {
                *out = styleColor(0.5f, 0.5f, 0.5f, 1.0f);
                return XG_OK;
            }
            if (prop == XG_STYLE_PROP_HEIGHT) {
                *out = styleLength(1.0f);
                return XG_OK;
            }
            break;
        case XG_WIDGET_KIND_PROGRESS:
            if (prop == XG_STYLE_PROP_BACKGROUND_COLOR) {
                *out = styleColor(0.2f, 0.5f, 0.2f, 1.0f);
                return XG_OK;
            }
            if (prop == XG_STYLE_PROP_HEIGHT) {
                *out = styleLength(8.0f);
                return XG_OK;
            }
            break;
        case XG_WIDGET_KIND_SLIDER:
            if (prop == XG_STYLE_PROP_HEIGHT) {
                *out = styleLength(16.0f);
                return XG_OK;
            }
            break;
        case XG_WIDGET_KIND_TEXT:
        case XG_WIDGET_KIND_EDIT:
            if (prop == XG_STYLE_PROP_BORDER) {
                *out = styleColor(0.4f, 0.4f, 0.4f, 1.0f);
                return XG_OK;
            }
            if (prop == XG_STYLE_PROP_PADDING) {
                *out = styleLength(4.0f);
                return XG_OK;
            }
            break;
        default:
            break;
    }
    return XG_NOT_FOUND;  /* 该种类无此属性的默认值 */
}

XgStatus XgWidget_AskStats(XgWidgetStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    out->createdCount = gCreated.load(std::memory_order_relaxed);
    out->destroyedCount = gDestroyed.load(std::memory_order_relaxed);
    out->pendingDelete = gPending.load(std::memory_order_relaxed);
    out->paintedCount = gPainted.load(std::memory_order_relaxed);
    out->mutatedCount = gMutated.load(std::memory_order_relaxed);
    out->maxTreeDepth = gMaxDepth.load(std::memory_order_relaxed);
    return XG_OK;
}

XgStatus XgWidget_PumpDeferredDeletes(void) {
    return XgWidgetCore_PumpDeferredDeletes();
}

XgStatus XgWidget_Shutdown(void) {
    return XgWidgetCore_Shutdown();
}

/* ───────────────────────────────────────────────────────────────────────────
 * 布局几何 → 控件分配矩形（B2-6；缺口 D-13 / D-16）
 *
 * ⚠ **这是"样式 → 绘制"链上唯一缺的一段**：`XgWidgetCore_Arrange`（控件 bounds
 *   的**唯一**写入者）在生产路径上零调用 ⇒ 布局层算出的几何**永远进不了**控件
 *   bounds ⇒ 控件 bounds 恒 0×0 ⇒ 各 kind 的默认绘制器在"bounds 为零"处**直接
 *   返回** ⇒ 一条命令都不产出。
 * ──────────────────────────────────────────────────────────────────────── */

/// 列出一个节点的**直接子项**句柄（两段式：先问数量，再取句柄）。
///
/// @param[in]  parent 父节点句柄。
/// @param[out] out    子项句柄序列（追加）。
/// @return XG_OK 成功；其余为公共面的错误码。
static XgStatus collectDirectChildren(XgWidget parent, std::vector<XgHandle>* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    int32_t count = 0;
    XgStatus st = XgWidget_AskChildren(parent, nullptr, 0, &count);
    if (st != XG_OK) {
        return st;
    }
    if (count <= 0) {
        return XG_OK;
    }
    const size_t base = out->size();
    out->resize(base + static_cast<size_t>(count));
    st = XgWidget_AskChildren(parent, out->data() + base, count, &count);
    if (st != XG_OK) {
        out->resize(base);  /* 失败不留半写状态 */
        return st;
    }
    out->resize(base + static_cast<size_t>(count));
    return XG_OK;
}

XgStatus XgWidget_SyncLayoutGeometry(XgWidget container, XgLayout layout) {
    /* ① 容器句柄校验（公共面的错误码口径：空/悬空/异线程）。 */
    XgWNode* root = nullptr;
    XgStatus st = coreResolve(container, false, &root);
    if (st != XG_OK) {
        return st;
    }
    if (root->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
        return XG_IN_USE;
    }
    /* ② 布局句柄校验：`XgLayout_AskStats` 对空/悬空/异线程布局分别给出
     *    XG_BAD_PARAM / XG_STALE_HANDLE / XG_WRONG_THREAD（与公共面口径一致）。
     *    ⚠ 用**只读查询**校验句柄，而不是"先遍历子项再说"——那样容器没有子项
     *    时就**永远校验不到**布局 ⇒ 非法布局会静默返回 XG_OK（假成功）。 */
    XgLayoutStats stats;
    st = XgLayout_AskStats(layout, &stats);
    if (st != XG_OK) {
        return st;
    }

    /* ③ 确定**空间基准**：布局空间里容器的原点。
     *
     *    两种**可判定**的关系（其余一律判红，见 ④）：
     *    (a) 容器本身就是该布局的子项（被父级布局管辖）⇒ 布局知道它的矩形 ⇒
     *        顺带把容器自身的 bounds 回写（父坐标系），基准 = 该矩形的原点；
     *    (b) 该布局**绑定在容器自己身上** ⇒ 布局空间 = 容器的父空间 ⇒
     *        基准 = 容器已有的 bounds 原点（宿主或父级同步写好的）。
     */
    XgRectF containerRect;
    st = XgLayout_AskGeometry(layout, container, &containerRect);
    float refX = 0.0f;
    float refY = 0.0f;
    if (st == XG_OK) {
        /* (a) 容器被该布局管辖 ⇒ 它的矩形就在**布局空间**里。但控件层的 bounds
         *   要的是**父坐标系** ⇒ 只有当"该布局绑定在容器的父上"时两者才同一
         *   空间；否则空间不可比（见 ④）。 */
        XgHandle parent = XG_HANDLE_NULL;
        (void)XgWidget_AskParent(container, &parent);
        XgLayout boundOfParent = XG_HANDLE_NULL;
        if (!XgHandle_IsNull(parent)) {
            (void)XgLayoutMgr_AskLayout(parent, &boundOfParent);
        }
        if (boundOfParent != layout) {
            return XG_BAD_PARAM;  /* 空间关系不可比 ⇒ 拒绝（不写半截几何） */
        }
        /* ⚠ **换算：布局空间 → 控件层的父坐标系**（差**一个父原点**）。
         *   · 布局把子项矩形表达在"**容器自身矩形所在的空间**"（Layout.h：
         *     "矩形使用父容器的坐标系"）⇒ 这里得到的是 `containerRect`，它在
         *     **该布局绑定的父节点**的**父空间**里；
         *   · 控件层的 bounds 是"**父节点的局部空间**"（`XgWidget_AskBounds`：
         *     "父坐标系"）⇒ 容器的 bounds 必须落在**它的父**的局部空间里。
         *   ⇒ `bounds.origin = containerRect.origin − 父.bounds.origin`。
         *   ⚠ 直接照抄布局矩形会**双重计入**父子偏移（父偏移为 0 的既有用例
         *     遮蔽了这一点 ⇒ 看着对、其实是错的）。
         *   父的 bounds 是"父在布局空间里的原点"的**唯一公共来源**（布局侧
         *   只有 `XgLayout_AskGeometry` 一个回读口，而它对**容器自身**恒返回
         *   `XG_NOT_FOUND` ⇒ 拿不到布局眼中的容器矩形）。 */
        XgRectF parentBounds;
        memset(&parentBounds, 0, sizeof(parentBounds));
        if (!XgHandle_IsNull(parent)) {
            (void)XgWidget_AskBounds(parent, &parentBounds);
        }
        XgRectF containerLocal;
        containerLocal.origin.x = containerRect.origin.x - parentBounds.origin.x;
        containerLocal.origin.y = containerRect.origin.y - parentBounds.origin.y;
        containerLocal.size.width = containerRect.size.width;
        containerLocal.size.height = containerRect.size.height;
        st = XgWidgetCore_Arrange(container, &containerLocal);
        if (st != XG_OK) {
            return st;
        }
        /* 基准（子树换算的锚）= 容器在**布局空间**里的原点（不是控件层的局部
         *   原点）⇒ 后代仍按"布局矩形 − 父在布局空间里的原点"换算。 */
        refX = containerRect.origin.x;
        refY = containerRect.origin.y;
    } else if (st == XG_NOT_FOUND) {
        /* (b) 容器不是该布局的子项 ⇒ 只有"布局绑定在容器自己身上"时，布局
         *    空间才等于容器的父空间 ⇒ 否则无从比较 ⇒ 拒绝。 */
        XgLayout bound = XG_HANDLE_NULL;
        (void)XgLayoutMgr_AskLayout(container, &bound);
        if (bound != layout) {
            return XG_BAD_PARAM;
        }
        refX = root->bounds.origin.x;
        refY = root->bounds.origin.y;
    } else {
        return st;  /* XG_STALE_HANDLE / XG_WRONG_THREAD 等 ⇒ 如实上报 */
    }

    /* ④ 回写子树：只写**该布局管辖**的后代；管辖关系用 `XgLayout_AskGeometry`
     *    判定（返回 XG_NOT_FOUND = 不归它管 ⇒ **跳过**，不是错误）。 */
    std::vector<SyncFrame> stack;
    std::vector<XgHandle> kids;
    st = collectDirectChildren(container, &kids);
    if (st != XG_OK) {
        return st;
    }
    for (XgHandle kid : kids) {
        stack.push_back(SyncFrame{kid, refX, refY, 1});
    }
    while (!stack.empty()) {
        const SyncFrame frame = stack.back();
        stack.pop_back();
        XgRectF geo;
        st = XgLayout_AskGeometry(layout, frame.widget, &geo);
        if (st == XG_NOT_FOUND) {
            /* 不归该布局管辖 ⇒ 跳过；**并且不再往下走**：本节点在布局空间里的
             * 原点未知 ⇒ 它的后代无法换算 ⇒ 猜着写只会写出错位几何。 */
            continue;
        }
        if (st != XG_OK) {
            return st;
        }
        /* 布局空间 → 该节点的**父坐标系**：减去父节点在布局空间里的原点。 */
        XgRectF local;
        local.origin.x = geo.origin.x - frame.parentOffsetX;
        local.origin.y = geo.origin.y - frame.parentOffsetY;
        local.size.width = geo.size.width;
        local.size.height = geo.size.height;
        st = XgWidgetCore_Arrange(frame.widget, &local);
        if (st == XG_IN_USE) {
            continue;  /* 已摘除待释放 ⇒ 与绘制遍历同一口径：不可见，跳过 */
        }
        if (st != XG_OK) {
            return st;
        }
        if (frame.depth >= XG_WIDGET_TREE_DEPTH_MAX) {
            /* ⚠ **不静默截断**：截断会让调用方以为整棵子树都回写过了。 */
            return XG_LAYOUT_DEPTH_LIMIT;
        }
        kids.clear();
        st = collectDirectChildren(frame.widget, &kids);
        if (st != XG_OK) {
            return st;
        }
        for (XgHandle kid : kids) {
            /* 本节点在布局空间里的原点 = 它的布局矩形原点。 */
            stack.push_back(SyncFrame{kid, geo.origin.x, geo.origin.y, frame.depth + 1});
        }
    }
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 焦点环与"控件树 → 像素"（公共面新增的三个导出）
 * ──────────────────────────────────────────────────────────────────────── */

XgStatus XgWidget_PaintTree(XgWidget root, void* cmdSink, const XgRectI* viewport) {
    /* **薄封装**：无参数变体 = `opts == nullptr` ⇒ 缩放恒 1.0 ⇒ 与历史行为
     * **逐条一致**（含平移、裁剪链归一与绘制期禁重入）。 */
    return XgWidget_PaintTreeEx(root, cmdSink, viewport, nullptr);
}

XgStatus XgWidget_PaintTreeEx(XgWidget root, void* cmdSink, const XgRectI* viewport,
                               const XgPaintTreeOpts* opts) {
    if (cmdSink == nullptr) {
        return XG_BAD_PARAM;  /* 没有接收器 ⇒ 无处可画 */
    }
    /* ⚠ **版本守卫**：structSize 不对 ⇒ **拒绝**（不猜、不按"能读多少读多少"）。
     *   宁可拒绝，也不把一份**布局不同**的参数结构按旧布局解释。 */
    if (opts != nullptr && opts->structSize != static_cast<int32_t>(sizeof(XgPaintTreeOpts))) {
        return XG_BAD_PARAM;
    }
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = cmdSink;
    ctx.style = nullptr;
    /* 缩放：`<= 0` 视为 1.0（缺省）；`deviceScale` 缺省跟随 `scale`
     * （公共头的契约是"设备像素缩放（供像素对齐用）"⇒ 两者同值是合法且最常见的）。 */
    float scale = 1.0f;
    float deviceScale = 1.0f;
    if (opts != nullptr) {
        if (opts->scale > 0.0f) {
            scale = opts->scale;
        }
        deviceScale = (opts->deviceScale > 0.0f) ? opts->deviceScale : scale;
    }
    ctx.scale = scale;
    ctx.deviceScale = deviceScale;
    XgRectF clip;
    if (viewport != nullptr) {
        (void)XgRectI_ToRectF(viewport, &clip);
        ctx.clip = &clip;
    } else {
        ctx.clip = nullptr;  /* ⇒ 层内用根控件自身几何 */
    }
    /* **薄封装**：遍历、裁剪与"绘制期禁改状态"的记账全在层内入口里，
     * 本导出只负责把公共面的参数翻译成层内上下文 ⇒ 行为与层内入口
     * **逐条一致**（不会出现"两套遍历、两套裁剪规则"的漂移）。 */
    return XgWidgetCore_PaintTree(root, &ctx);
}

XgStatus XgWidget_SetFocus(XgWidget w, bool focus) {
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(w, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (node->state == XG_WIDGET_STATE_DEFERRED_DELETE) {
        return XG_IN_USE;  /* 已摘除待释放 ⇒ 不再是可聚焦对象 */
    }
    if (corePaintActive()) {
        gMutated.fetch_add(1, std::memory_order_relaxed);
        return XG_WIDGET_STATE_MUTATED;  /* 绘制期禁改状态（既有纪律） */
    }
    if (!focus) {
        if (coreHasFocus(node)) {
            (void)xgui::widget::InteractionFocusOut(node->handle);
            (void)XgWidget_QueueRepaint(node->handle);
        }
        return XG_OK;  /* 撤销焦点是幂等的 */
    }
    if (coreIsDisabled(node)) {
        /* 禁用的控件不可获焦 ⇒ 明确拒绝（不静默忽略）。 */
        return XG_BAD_PARAM;
    }
    /* 焦点至多一个：授予新焦点 ⇒ 同树内旧焦点先撤销。 */
    coreClearOtherFocus(node);
    /* 程序聚焦**不置** FOCUS_VISIBLE（与指针聚焦同款语义：焦点环只由
     * 键盘导航点亮——09 篇 §4.2 的 T3/T6 与 T7 之分）。 */
    (void)xgui::widget::InteractionFocusIn(node->handle, false);
    (void)XgWidget_QueueRepaint(node->handle);
    return XG_OK;
}

XgStatus XgWidget_AskFocusOrder(XgWidget root, XgWidget* out, int32_t cap, int32_t* count) {
    XgWNode* node = nullptr;
    XgStatus st = coreResolve(root, true, &node);
    if (st != XG_OK) {
        return st;
    }
    if (out == nullptr && cap != 0) {
        return XG_BAD_PARAM;  /* out 为空但 cap 非零 ⇒ 不是两段式查询 */
    }
    if (out != nullptr && cap <= 0) {
        return XG_BAD_PARAM;
    }
    coreCollectFocusOrder(node, &gFocusOrder);
    const int32_t total = static_cast<int32_t>(gFocusOrder.size());
    if (count != nullptr) {
        *count = total;
    }
    if (out == nullptr) {
        return XG_OK;  /* 两段式：只报需求个数 */
    }
    if (cap < total) {
        return XG_OVERFLOW;  /* 容量不足（需求个数已写入 count） */
    }
    for (int32_t i = 0; i < total; ++i) {
        out[i] = gFocusOrder[static_cast<size_t>(i)];
    }
    return XG_OK;
}
