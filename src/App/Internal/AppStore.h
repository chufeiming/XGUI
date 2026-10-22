/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppStore.h
 *  模块:   app（L9 应用与扩展） / internal（层内对象表与挂载表）
 *  职责:   L9 槽位表的创建/解析/销毁、文本副本、资源包挂载表与层内互斥量
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：只在本层（App）内可见。一把锁覆盖 L9 全部内
 *      部状态：槽位表与资源包挂载表共用同一把互斥量。理由与 L8 一致：① 临界区
 *      极短（对象本身是线程亲和的，跨线程只做"读一次 + 拒绝"）；② 单锁 ⇒ 没有
 *      锁序问题。
 *
 *      **锁是递归互斥量**：挂载表查询会在持锁状态下回到槽位表（解析句柄），递
 *      归互斥量让这种"同线程重入"安全；跨线程仍然互斥。递归锁与"禁递归"纪律无
 *      关——后者禁的是函数递归（树深不可控）。挂载表与槽位表分离：挂载表只记"哪
 *      些包已挂载 + 挂载顺序"，包的内容仍在槽位里 ⇒ 卸载不复制内容，只改挂载
 *      顺序。
 *
 *      **查找顺序为"后挂载优先"**：倒序扫描挂载表 ⇒ 新挂载的包覆盖旧包的同名
 *      资源（工业级主题机制的前提，见 25 篇 §6.5）。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/apptypes（仅本层可见）
 *  导出:   XgI_App_Lock/Unlock、XgI_AppStore_*、XgI_AppMount_*
 *  不变量: 活槽位数 == 已用槽位数 - 空闲槽位数；每槽 gen 在 [1,255]；
 *          挂载表中的句柄恒指向活槽位
 *  线程:   槽位表加锁（进程级共享）；负载内容 thread-affine
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：层内对象表与挂载表）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_APPSTORE_H
#define XGUI_APP_INTERNAL_APPSTORE_H

#include "AppTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 取得 L9 层内互斥量。[INTERNAL]
 * @note 公共导出函数在**边界**加锁；层内互调走"调用方须已持锁"的内部函数。
 */
void XgI_App_Lock(void);

/**
 * @brief 释放 L9 层内互斥量。[INTERNAL]
 */
void XgI_App_Unlock(void);

/**
 * @brief 创建一个 L9 对象槽位。[INTERNAL]
 * @param[in]  kind 对象种类。
 * @param[out] out  新对象的句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM kind 非法或 out 为空。
 * @retval XG_OOM       槽位表扩容失败。
 * @note 调用方须已持有层内互斥量。
 * @note 句柄的世代号在**分配时**递增（槽位回收后旧句柄必然失配 ⇒ ABA 防护）。
 */
XgStatus XgI_AppStore_Create(XgAppObjKind kind, XgHandle* out);

/**
 * @brief 解析句柄为槽位。[INTERNAL]
 * @param[in]  h      句柄。
 * @param[in]  expect 期望的对象种类；XG_APP_OBJ_NONE = 不校验种类。
 * @param[out] out    槽位指针（**borrowed**；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM        句柄为空或种类不符。
 * @retval XG_STALE_HANDLE     句柄悬空（世代号不匹配或槽位已死）。
 * @retval XG_WRONG_PARTITION 句柄不属于 L9 分区。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_AppStore_Resolve(XgHandle h, XgAppObjKind expect, XgAppSlot** out);

/**
 * @brief 销毁一个 L9 对象槽位（**不释放**负载里的堆内存）。[INTERNAL]
 * @param[in] h 句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    句柄为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 负载的堆内存由调用方先释放再调用本函数（避免半初始化状态）。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_AppStore_Destroy(XgHandle h);

/**
 * @brief 统计某类活对象的数量。[INTERNAL]
 * @param[in] kind 对象种类。
 * @return 活对象数量。
 * @note 调用方须已持有层内互斥量。
 */
uint32_t XgI_AppStore_CountKind(XgAppObjKind kind);

/**
 * @brief 取某类的**第一个**活对象。[INTERNAL]
 * @param[in]  kind 对象种类。
 * @param[out] out  槽位指针（**borrowed**；失败时不写）。
 * @return XG_OK 成功；XG_NOT_FOUND 该类无活对象。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_AppStore_FindKind(XgAppObjKind kind, XgAppSlot** out);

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
XgStatus XgI_AppStore_CopyText(const char* src, uint32_t maxBytes, char** out);

/**
 * @brief 把一个资源包挂进挂载表。[INTERNAL]
 * @param[in] bundle 资源包句柄（须为活槽位）。
 * @return XG_OK 成功；XG_ALREADY_EXISTS 该包已挂载；XG_STALE_HANDLE 句柄悬空。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_AppMount_Attach(XgHandle bundle);

/**
 * @brief 把一个资源包移出挂载表。[INTERNAL]
 * @param[in] bundle 资源包句柄。
 * @return XG_OK 成功；XG_NOT_FOUND 该包未挂载；XG_STALE_HANDLE 句柄悬空。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_AppMount_Detach(XgHandle bundle);

/**
 * @brief 查挂载表里已挂载的资源包数。[INTERNAL]
 * @return 已挂载的资源包数。
 * @note 调用方须已持有层内互斥量。
 */
uint32_t XgI_AppMount_Count(void);

/**
 * @brief 查资源包是否已挂载。[INTERNAL]
 * @param[in] bundle 资源包句柄。
 * @return true 表示已挂载。
 * @note 调用方须已持有层内互斥量。
 */
bool XgI_AppMount_IsMounted(XgHandle bundle);

/**
 * @brief 取挂载表第 index 项的资源包句柄。[INTERNAL]
 * @param[in]  index  序号（0 = 最早挂载）。
 * @param[out] bundle 资源包句柄（失败时不写）。
 * @return XG_OK 成功；XG_RANGE 越界。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_AppMount_BundleAt(uint32_t index, XgHandle* bundle);

/**
 * @brief 取资源包里的第 index 个条目。[INTERNAL]
 * @param[in]  bundle 资源包句柄。
 * @param[in]  index  条目序号。
 * @param[out] path   条目路径（**borrowed**；失败时不写）。
 * @param[out] data   条目数据（**borrowed**；失败时不写）。
 * @param[out] bytes  数据字节数（可空）。
 * @param[out] kind   资源种类（可空）。
 * @return XG_OK 成功；XG_RANGE 越界；XG_STALE_HANDLE 句柄悬空。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_AppMount_EntryAt(XgHandle bundle, uint32_t index, const char** path,
                              const uint8_t** data, uint32_t* bytes, uint32_t* kind);

/**
 * @brief 在挂载表里查找资源（**后挂载优先**）。[INTERNAL]
 * @param[in]  path  资源路径（包内相对路径）。
 * @param[out] data  命中的数据指针（**borrowed**：随包卸载失效；失败时不写）。
 * @param[out] bytes 命中的字节数（可空）。
 * @param[out] kind  命中的资源种类（可空）。
 * @return XG_OK 命中；XG_NOT_FOUND 未命中。
 * @note 调用方须已持有层内互斥量。
 */
XgStatus XgI_AppMount_Lookup(const char* path, const uint8_t** data, uint32_t* bytes,
                             uint32_t* kind);

/**
 * @brief 清空 L9 槽位表与挂载表（进程退出或测试复位用）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 释放全部槽位负载里的堆内存（owned），含应用实例持有的事件循环。
 */
XgStatus XgI_AppStore_Shutdown(void);

/**
 * @brief 复位 L9 全部内部状态（**仅供测试**）。[INTERNAL]
 * @note 清空对象表与挂载表。
 * @warning 进程运行期调用会丢弃全部 L9 状态（应用实例、区域设置、资源包）。
 */
void XgI_App_ResetAll(void);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_APPSTORE_H */
