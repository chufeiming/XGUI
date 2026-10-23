/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Store.h
 *  模块:   core（L0 底座） / store（内部对象表）
 *  职责:   进程级对象表：槽位分配、世代号回收、代理解析（内部私有头）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：禁止被任何公共头 include（17 篇 §1）。
 *      公共 API 只暴露句柄，不暴露对象表。
 *
 *      **对象表是进程级的，但分区是逻辑隔离的**：GUI 对象（窗口、控件、字体）
 *      本质上属于"应用"而非"会话"——一个进程里同时存在两个互不相干的应用实例
 *      是没有意义的（Qt 同此）。故对象表为进程级单例，其上按 partition 字段
 *      做逻辑隔离：跨分区引用在解引用路径即被判为 XG_WRONG_PARTITION。
 *      这与 XK 的 Session/Partition 两级模型同构：Session 进程级，Partition 逻辑级。
 *
 *      **空闲槽位用 free-list（后进先出）**：LIFO 让刚释放的槽位立即被复用，
 *      局部性好（缓存命中率高），且能让"反复创建销毁同一控件"的场景不再持续
 *      增长槽位表。
 *      世代号 8 位 ⇒ 256 次回收上限：达到上限时换槽（把该槽位从 free-list
 *      移除并新分配一个），而不是让 gen 回绕——回绕会让旧句柄重新变"有效"，
 *      ABA 防护失效。代价是极少数情况下槽位表缓慢增长，可接受。
 *------------------------------------------------------------------------------
 *  依赖:   core/handle、core/status、core/class、core/thread
 *  导出:   XgStore、XgSlot、XgStore_Init/Shutdown/Create/Destroy/Resolve/Count
 *  不变量: 活槽位数 == count - freeCount；每槽 gen 在 [1,255]；
 *          活槽位的 gen 与句柄中携带的 gen 一致
 *  线程:   thread-safe（内部互斥保护）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *      2026-10-23  rev2  「说明」段数收敛：4→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/
#ifndef XGUI_CORE_INTERNAL_STORE_H
#define XGUI_CORE_INTERNAL_STORE_H

#include <stdint.h>

#include "XGUI/Core/Class.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 对象表槽位（布局私有）
typedef struct XgSlot {
    XgClass    cls;        ///< 对象类
    uint8_t    gen;        ///< 世代号（1..255）
    uint32_t   partition;  ///< 所属分区
    XgThreadId affinity;   ///< 亲和线程；XG_THREAD_INVALID = 无亲和限制
    bool       live;       ///< 是否存活
} XgSlot;

/// 进程级对象表（布局私有）
typedef struct XgStore {
    XgSlot*    slots;      ///< 槽位数组
    uint32_t   count;      ///< 槽位总数（含空闲）
    uint32_t   capacity;   ///< 数组容量
    uint32_t*  freeList;   ///< 空闲槽位索引栈（LIFO）
    uint32_t   freeCount;  ///< 空闲槽位数
    uint32_t   freeCapacity;
    uint32_t   liveCount;  ///< 活对象数
    uint32_t   partition;  ///< 当前分区号
} XgStore;

/**
 * @brief 初始化进程级对象表。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 幂等：重复调用不重置已有对象。
 */
XgStatus XgStore_Init(void);

/**
 * @brief 关闭对象表（释放全部槽位）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 仅供进程退出或测试清理使用。
 */
XgStatus XgStore_Shutdown(void);

/**
 * @brief 创建一个对象槽位。[INTERNAL]
 * @param[in]  cls      对象类。
 * @param[in]  affinity 亲和线程；XG_THREAD_INVALID = 无亲和限制。
 * @param[out] out      新对象句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       无法扩容槽位表。
 */
XgStatus XgStore_Create(XgClass cls, XgThreadId affinity, XgHandle* out);

/**
 * @brief 销毁对象槽位。[INTERNAL]
 * @param[in] h 对象句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空或已销毁。
 * @retval XG_IN_USE       对象仍被引用（引用计数未归零）。
 */
XgStatus XgStore_Destroy(XgHandle h);

/**
 * @brief 解析句柄为槽位。[INTERNAL]
 * @param[in]  h      句柄。
 * @param[in]  expect 期望的对象类；XG_CLASS_INVALID = 不校验。
 * @param[out] out    槽位指针（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE    句柄悬空（世代号不匹配或槽位已死）。
 * @retval XG_WRONG_PARTITION 跨分区引用。
 * @retval XG_BAD_PARAM       句柄类与 expect 不符。
 */
XgStatus XgStore_Resolve(XgHandle h, XgClass expect, const XgSlot** out);

/**
 * @brief 取活对象计数。[INTERNAL]
 * @return 当前存活对象数。
 */
uint32_t XgStore_Count(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_CORE_INTERNAL_STORE_H */
