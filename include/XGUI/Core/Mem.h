/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Mem.h
 *  模块:   core（L0 底座） / mem（内存与 Arena）
 *  职责:   内核分配器接口、作用域 Arena 与内存统计
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **禁裸 new/delete**：对象一律驻对象表，临时数据一律走 Arena。理由不是洁癖，
 *      而是渲染帧的中间数据量大且短命（路径展开、字形轮廓、布局结果），逐个释放
 *      既慢又易漏；Arena 整体释放把"泄漏"从一类 bug 变成不可能。
 *      Arena 只支持整体释放（不支持单块 free）：刻意的取舍——单块释放需要空闲链
 *      与合并，反而引入碎片与复杂度；操作级作用域整体释放语义清晰，且天然给出内存
 *      峰值上界（可配额、可防炸弹输入）。
 *
 *      **分配器可注入**：宿主可把内核接到自己的内存池（大型应用、嵌入式、或需要精确
 *      计费的场景必需）；注入后所有 Arena 与对象表均走同一回调，宿主池无旁路。
 *
 *      **统计是能力不是装饰**：GUI 引擎最常见的线上问题就是"内存涨了但不知道涨在哪"。
 *      内核提供分类计数（按 Arena 归属、按分配尺寸桶），宿主据此可做泄漏看板。
 *------------------------------------------------------------------------------
 *  依赖:   core/status
 *  导出:   XgAllocFn、XgMem_SetAllocator/Alloc/Realloc/Free/Stats、
 *          XgArena、XgArena_Create/Destroy/Alloc/Reset/AskUsage/SetCapacity
 *  不变量: Arena 的每次分配 8 字节对齐；Reset 后已取指针全部失效；
 *          全部分配/释放都经过注入分配器
 *  线程:   ctx-confined（一个 Arena 同一时刻仅一个线程使用）；
 *          XgMem_* 与分配器切换由宿主保证串行（进程级全局）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *      2026-10-23  rev2  「说明」4→3 段：合并「禁裸 new/delete」与「Arena 只支持整体释放」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_CORE_MEM_H
#define XGUI_CORE_MEM_H

#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 分配函数指针类型（宿主内存池对接点）
/// 语义：size>0 分配/重分配；ptr!=NULL 且 size==0 释放；失败返回 NULL
/// ⚠ **内核在每块通用堆数据前预留 16 字节"尺寸前缀"**（记录该块的用户请求
///   尺寸）。由此产生三条**对宿主可见**的契约：
///   1. 注入分配器收到的 size **含前缀** = 用户请求尺寸 **+ 16**；释放时必须
///      归还内核交出的**同一基址**（用户指针 = 基址 + 16）；
///   2. 宿主若按"用户请求字节"计费或配额，会**多算 16 字节/块** ⇒ 宿主池的
///      "最大块尺寸"必须为前缀留出余量；
///   3. `XgMem_Stats.liveBytes` 统计的是**用户请求尺寸之和（不含前缀）** ⇒
///      它与宿主按分配器实际尺寸算出的口径**每块差 16 字节**，这是**有意
///      为之**（内核口径面向"用户要了多少"，宿主口径面向"池里占了多少"）。
///   4. ⚠ **宿主池交出的"用户指针"与其分配基址相距须 ≥ 16 字节**：内核在释放
///      与重分配时**读指针前方那 16 字节**做尺寸前缀校验 ⇒ 若宿主池的用户指针
///      紧贴其分配基址（相距 < 16 字节），内核会**越界读**（ASan 下必红）。
typedef void* (*XgAllocFn)(void* ptr, size_t size, void* user);

/// 内存统计快照（按分类计数；用于宿主泄漏看板与性能剖析）
/// ⚠ `liveBytes` = **存活块的用户请求尺寸之和**（**不含** 16 字节尺寸前缀；
///   内核用前缀自证每块大小，故释放与重分配都能精确扣减）：分配 +size、释放
///   −size、重分配按差额 ⇒ 该字段**会减少**，可直接用作泄漏基线比对。
///   `peakBytes` 是 `liveBytes` 的历史峰值（只增不减）。
/// ⚠ `allocCount` 统计的是**累计分配请求次数**（`XgMem_Realloc` 也计一次），
///   `freeCount` 统计的是**累计释放次数**（重分配不计释放）⇒
///   `allocCount - freeCount` = 存活块数 **+ 重分配次数**，不等于存活块数。
/// ⚠ `freeCount` **含**对"非本分配器分配的指针"的释放次数（那是**调用方违约**）；
///   该次数从未计入 `allocCount` ⇒ 更不能用 `allocCount - freeCount` 推算存活块数。
typedef struct XgMemStats {
    int64_t  allocCount;    ///< 累计分配次数
    int64_t  freeCount;     ///< 累计释放次数
    int64_t  liveBytes;     ///< 当前在用字节数（分配未释放）
    int64_t  peakBytes;     ///< 历史峰值在用字节数
    int64_t  arenaCount;    ///< 当前存活 Arena 数
    int64_t  arenaLiveBytes;///< 当前存活 Arena 的**真实占用**（块头 ＋ 块数据区 ＋ Arena 控制块）
    int64_t  overLimitCount;///< 累计因配额/上限被拒绝的次数
} XgMemStats;

/**
 * @brief 注入内核分配器（对接宿主内存池）。[STABLE]
 * @param[in] fn   分配函数；传 NULL 恢复默认（malloc/free）。
 * @param[in] user 透传给 fn 的用户上下文。
 * @return XgStatus 成功返回 XG_OK。
 * @note 进程级全局（非会话级）：分配器必须在任何对象创建前就位。中途切换会让旧内存
 *       用新分配器释放，故不提供"每会话不同分配器"。
 * @warning 切换前宿主须保证不存在由**旧分配器**分配且尚需释放的**通用堆内存**
 *          （`XgMem_Alloc` / `XgMem_Realloc` 的结果）。
 * @note ⚠ **Arena 的块与 Arena 控制块自带分配器归属**：分配时记录、释放时
 *       **原路归还**给当时的分配器 ⇒ **切换分配器不影响它们的释放**
 *       ⇒ 宿主"退出前切回默认分配器"这一常见写法对 Arena 也是安全的。
 * @see XgAllocFn
 */
XgStatus XgMem_SetAllocator(XgAllocFn fn, void* user);

/**
 * @brief 通用堆分配（走注入分配器）。[STABLE]
 * @param[in]  size 请求字节数；0 时返回成功且 *out == NULL。
 * @param[out] out  分配得到的指针（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       分配失败。
 * @note 供上层小对象使用（IO 缓冲/回调返回数组）；内核内部临时数据一律走 Arena。
 *       与 Arena 共用同一注入分配器，宿主池无旁路。
 * @note 返回指针带 16 字节尺寸前缀（内核簿记），对齐不低于宿主分配器的保证
 *       （8/16 字节对齐不受影响）；分配尺寸计入 `XgMemStats.liveBytes`。
 * @see XgMem_Free()
 */
XgStatus XgMem_Alloc(size_t size, void** out);

/**
 * @brief 通用堆重分配（走注入分配器）。[STABLE]
 * @param[in]  ptr  原指针（NULL 等价 Alloc）。
 * @param[in]  size 新字节数；0 等价 Free 且 *out == NULL。
 * @param[out] out  新指针（失败时不写，原块保持有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       分配失败。
 * @note `liveBytes` 按**差额**调整（减旧尺寸、加新尺寸），不是只增不减。
 * @warning **只接受本层分配器返回的指针**。传入其它指针属**契约外输入**：
 *          本层会读取该指针**前方 16 字节**做尺寸前缀校验（校验不符时按原样
 *          交给分配器重分配、且不改动统计）⇒ 该读取**可能触发越界读**。
 * @see XgMem_Alloc()
 */
XgStatus XgMem_Realloc(void* ptr, size_t size, void** out);

/**
 * @brief 通用堆释放（走注入分配器；NULL 安全）。[STABLE]
 * @param[in] ptr 待释放指针；NULL 时无操作。
 * @note 只可释放由 XgMem_Alloc/Realloc 产生的指针；Arena 内块不支持单块释放。
 * @note 释放会把该块的**用户请求尺寸**从 `XgMemStats.liveBytes` 中扣减 ⇒
 *       liveBytes 会减少，可用作泄漏基线比对。
 * @warning **只接受本层分配器返回的指针**。传入其它指针属**契约外输入**：
 *          本层会读取该指针**前方 16 字节**做尺寸前缀校验（校验不符时按原样
 *          交给分配器释放、且不改动统计）⇒ 该读取**可能触发越界读**。
 * @see XgMem_Alloc()
 */
void XgMem_Free(void* ptr);

/**
 * @brief 取内存统计快照。[STABLE]
 * @param[out] out 统计输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 计数为进程级累计值，读取本身不加锁（近似值，允许轻微偏差）；
 *       精确诊断请在单线程下采集。
 * @see XgMemStats
 */
XgStatus XgMem_Stats(XgMemStats* out);

/**
 * @brief 内存统计计数归零（仅用于测试基线重置）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 不重置 liveBytes 与 peakBytes（真实占用与水位），仅清零计数类字段。
 * @warning 仅供测试使用；生产路径调用会破坏泄漏看板的连续性。
 */
XgStatus XgMem_ResetStats(void);

/// 作用域分配器（不透明类型）：整体释放，不支持单块回收
/// 布局与实现细节私有（src/Core/Mem.cpp），调用方只经 XgArena_* 接口访问
typedef struct XgArena XgArena;

/**
 * @brief 创建作用域分配器。[STABLE]
 * @param[in]  capacity 字节配额上限；0 表示不限。
 * @param[out] out      新建的 Arena（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM      无法分配控制结构。
 * @note 配额是防"炸弹输入"的第一道闸门（12 篇 §3）：超限返回错误而非无限增长。
 * @see XgArena_Destroy()
 */
XgStatus XgArena_Create(size_t capacity, XgArena** out);

/**
 * @brief 销毁 Arena，整体释放所有块。[STABLE]
 * @param[in] arena 目标 Arena；NULL 时无操作。
 * @note 不支持单块回收：整体释放把"泄漏"从一类 bug 变成不可能。
 * @see XgArena_Reset()
 */
void XgArena_Destroy(XgArena* arena);

/**
 * @brief 从 Arena 分配内存（8 字节对齐）。[STABLE]
 * @param[in]  arena 目标 Arena。
 * @param[in]  size  请求字节数；0 时返回成功且 *out == NULL。
 * @param[out] out   分配得到的指针。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena 或 out 为空。
 * @retval XG_OOM       超出配额或系统内存不足。
 * @warning Reset 后此前取出的指针全部失效（不可再访问）。
 * @see XgArena_Reset()
 */
XgStatus XgArena_Alloc(XgArena* arena, size_t size, void** out);

/**
 * @brief 重置 Arena（保留块，游标归零）。[STABLE]
 * @param[in] arena 目标 Arena；NULL 时无操作。
 * @note 峰值用量保持不变，便于配额审计（16 篇诊断用）。
 * @warning 已取出的指针全部失效。
 * @see XgArena_AskUsage()
 */
void XgArena_Reset(XgArena* arena);

/**
 * @brief 查询 Arena 当前用量与峰值。[STABLE]
 * @param[in]  arena 目标 Arena（NULL 时输出 0）。
 * @param[out] used  当前**已交出**的字节数（可空；跨块累计，按 8 字节对齐计）。
 * @param[out] peak  历史峰值字节（可空；= `used` 的历史最大值，**Reset 不清零**）。
 * @note ⚠ **`used` 与 `XgMemStats.arenaLiveBytes` 是两个量**：前者是"已经从 Arena
 *       拿走了多少字节"（面向配额与用量），后者是"Arena 实际占了多少内存"
 *       （含块头与控制块，面向真实占用）。
 * @note 峰值是内存调优与配额设定的依据（PERF 标注点常用）。
 * @see XgArena_Reset()
 */
void XgArena_AskUsage(const XgArena* arena, size_t* used, size_t* peak);

/**
 * @brief 调整 Arena 配额上限。[STABLE]
 * @param[in] arena    目标 Arena。
 * @param[in] capacity 新配额字节数；0 表示不限。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena 为空。
 * @retval XG_RANGE    新配额小于当前已用量（下调会立刻破坏现存活指针语义）。
 * @note 配额**只增不减**除非显式下调且当前用量已降下来；用于把"事后发现"的
 *       失控增长改成"事前受限"。
 */
XgStatus XgArena_SetCapacity(XgArena* arena, size_t capacity);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_CORE_MEM_H */
