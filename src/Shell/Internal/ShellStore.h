/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellStore.h
 *  模块:   shell（L8 窗口外壳） / internal（层内对象表与锁）
 *  职责:   L8 自持槽位表的创建/解析/销毁、字符串副本与层内互斥量
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：只在本层（Shell）内可见。
 *      **一把锁覆盖 L8 全部内部状态**：槽位表、窗口策略表、模态栈与后端
 *      注册表共用同一把互斥量。理由有二：① 临界区极短（对象本身是线程
 *      亲和的，跨线程只做"读一次 + 拒绝"）；② 单锁 ⇒ **没有锁序问题**，
 *      不存在"A 持锁调 B、B 持锁调 A"的死锁路径。
 *
 *      **锁是递归互斥量**：策略模块在持锁状态下会调用后端注册表的查询接口
 *      （后者自行加锁），递归互斥量让这种"同线程重入"安全；跨线程仍然互斥。
 *      递归**锁**与"禁递归"纪律无关——后者禁的是**函数**递归（树深不可控）。
 *      **锁的粒度在公共 API 边界**：公共导出函数进入时加锁、退出时解锁；
 *      层内互调一律走"调用方须已持锁"的内部函数（避免自死锁）。
 *
 *      **不变量检查在锁内完成**：世代号比对、亲和线程比对都在锁内读槽位，
 *      因此"另一个线程正在改这个对象"不会与检查构成数据竞争。
 *------------------------------------------------------------------------------
 *  依赖:   shell/internal/shelltypes（仅本层可见）
 *  导出:   XgI_Shell_Lock/Unlock、XgI_ShellStore_*、XgI_ShellStore_CopyText
 *  不变量: 活槽位数 == 已用槽位数 - 空闲槽位数；每槽 gen 在 [1,255]
 *  线程:   槽位表加锁（进程级共享）；负载内容 thread-affine
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：层内对象表）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_SHELL_INTERNAL_SHELLSTORE_H
#define XGUI_SHELL_INTERNAL_SHELLSTORE_H

#include "ShellTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 取得 L8 层内互斥量。[INTERNAL]
 * @note 公共导出函数在**边界**加锁；层内互调走"调用方须已持锁"的内部函数。
 */
void XgI_Shell_Lock(void);

/**
 * @brief 释放 L8 层内互斥量。[INTERNAL]
 */
void XgI_Shell_Unlock(void);

/**
 * @brief 创建一个 L8 对象槽位。[INTERNAL]
 * @param[in]  kind 对象种类。
 * @param[out] out  新对象的句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM kind 非法或 out 为空。
 * @retval XG_OOM       槽位表扩容失败。
 * @note 调用方须已持有层内互斥量。
 * @note 句柄的世代号在**分配时**递增（槽位回收后旧句柄必然失配 ⇒ ABA 防护）。
 */
XgStatus XgI_ShellStore_Create(XgShellObjKind kind, XgHandle* out);

/**
 * @brief 解析句柄为槽位。[INTERNAL]
 * @param[in]  h      句柄。
 * @param[in]  expect 期望的对象种类；XG_SHELL_OBJ_NONE = 不校验种类。
 * @param[out] out    槽位指针（**borrowed**；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      句柄为空或种类不符。
 * @retval XG_STALE_HANDLE   句柄悬空（世代号不匹配或槽位已死）。
 * @retval XG_WRONG_PARTITION 句柄不属于 L8 分区。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_ShellStore_Resolve(XgHandle h, XgShellObjKind expect, XgShellSlot** out);

/**
 * @brief 销毁一个 L8 对象槽位（**不释放**负载里的堆内存）。[INTERNAL]
 * @param[in] h 句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 负载的堆内存由调用方先释放再调用本函数（避免半初始化状态）。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_ShellStore_Destroy(XgHandle h);

/**
 * @brief 清空 L8 槽位表（进程退出或测试复位用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 释放全部槽位负载里的堆内存（owned）。
 */
XgStatus XgI_ShellStore_Shutdown(void);

/**
 * @brief 统计某类活对象的数量。[INTERNAL]
 * @param[in] kind 对象种类。
 * @return 活对象数量。
 * @note 调用方须已持有层内互斥量。
 */
uint32_t XgI_ShellStore_CountKind(XgShellObjKind kind);

/**
 * @brief 按"同类活对象序号"取对象。[INTERNAL]
 * @param[in]  kind  对象种类。
 * @param[in]  index 同类活对象序号（从 0 起）。
 * @param[out] out   槽位指针（**borrowed**；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_RANGE     index 越界。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_ShellStore_At(XgShellObjKind kind, uint32_t index, XgShellSlot** out);

/**
 * @brief 复制一段文本到堆内存（**owned**：调用方须用 `XgMem_Free` 释放）。[INTERNAL]
 * @param[in]  src      源文本（UTF-8；不得为空）。
 * @param[in]  maxBytes 长度上限（字节）；超限返回 XG_RANGE。
 * @param[out] out      副本指针（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM src 或 out 为空。
 * @retval XG_RANGE     文本长度超出上限（**不截断**）。
 * @retval XG_OOM       分配失败。
 */
XgStatus XgI_ShellStore_CopyText(const char* src, uint32_t maxBytes, char** out);

/**
 * @brief 复位 L8 全部内部状态（**仅供测试**）。[INTERNAL]
 * @note 清空对象表、窗口策略表、模态栈与后端注册表。
 * @warning 进程运行期调用会丢弃全部外壳状态（菜单、托盘、装饰协商）。
 */
void XgI_Shell_ResetAll(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_INTERNAL_SHELLSTORE_H */
