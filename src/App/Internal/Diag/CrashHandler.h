/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CrashHandler.h
 *  模块:   app（L9 应用与扩展） / internal（崩溃报告的层内私有面）
 *  职责:   崩溃处理器的**平台胶水**声明（安装/还原处理器 ＋ 异步信号安全的落地写）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是私有面**：宿主不该 include 它（层内接缝面在 `App/CrashHandler.h`）。
 *      它把"可移植的核心"（快照构造、回调派发）与"平台胶水"（信号处理器的装卸、
 *      崩溃现场的异步信号安全写记录）分开 ⇒ 前者可单测、后者只在真崩溃时触发。
 *
 *      **崩溃现场的写路径只有三件事**：用**预分配**的静态缓冲拼出定长文本、
 *      `write()` 出去、把**已冻结**的快照交给回调。全程**无分配、无锁、无格式化**
 *      ⇒ 崩溃时内存已被破坏也不会二次崩溃在分配器锁上。
 *
 *      **二次崩溃的处置**：信号处理器有**重入守卫**；回调派发另有**重入守卫**
 *      ⇒ 回调自己再崩时**不再派发回调**，只留一条极简记录并把进程交回默认处置。
 *------------------------------------------------------------------------------
 *  依赖:   app/CrashHandler.h（层内接缝面）
 *  导出:   XgI_Crash_InstallPlatform、XgI_Crash_UninstallPlatform、
 *          XgI_Crash_IsPlatformInstalled、XgI_Crash_WriteRecord、
 *          XgI_Crash_DispatchSnapshot、XgI_Crash_NoteCallbackError
 *  不变量: 平台胶水的安装/还原**成对**（安装必还原 ⇒ 原处理器不被吞掉）；
 *          `XgI_Crash_WriteRecord` 只用**预分配**缓冲 ＋ `write()`（不分配、不加锁）
 *  线程:   安装/还原由宿主在单一控制线程上调用；写记录与派发可能发生在任意线程
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-SAFETY 崩溃报告平台胶水）
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_CRASHHANDLER_H
#define XGUI_APP_INTERNAL_CRASHHANDLER_H

#include "App/CrashHandler.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 安装平台级崩溃处理器（POSIX 装 5 个信号；Windows 装未处理异常过滤器）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_IN_USE 处理器已安装（**未改动**现状）。
 * @retval XG_UNSUPPORTED 当前平台不支持（**MILD** 级）。
 */
XgStatus XgI_Crash_InstallPlatform(void);

/**
 * @brief 卸载平台级崩溃处理器并**还原**原处理器。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_NOT_FOUND 当前未安装。
 */
XgStatus XgI_Crash_UninstallPlatform(void);

/**
 * @brief 查询平台级处理器是否已安装。[INTERNAL]
 * @return true 表示已安装。
 */
bool XgI_Crash_IsPlatformInstalled(void);

/**
 * @brief 把一份**已冻结**的快照落地成定长文本并写到标准错误（异步信号安全）。[INTERNAL]
 * @param[in] snapshot 快照（不可空）。
 * @return 无。
 * @note **只用 `write()` ＋ 预分配静态缓冲** ⇒ 不分配、不加锁、不格式化。
 * @note 写出的内容**不含任何崩溃现场的原始内存**（不读故障地址、不展开路径）
 *       ⇒ 不可信数据不会被带出（12 篇 §2 的信任边界）。
 */
void XgI_Crash_WriteRecord(const XgCrashSnapshot* snapshot);

/**
 * @brief 把一份**已冻结**的快照交给全部已注册回调。[INTERNAL]
 * @param[in] snapshot 快照（不可空）。
 * @return 无。
 * @note **重入守卫**：已在派发中 ⇒ 直接返回（**绝不递归**）。
 * @note 回调返回的错误码被**吞掉**（记入环形缓冲）⇒ 一个回调出错不影响其余回调。
 */
void XgI_Crash_DispatchSnapshot(const XgCrashSnapshot* snapshot);

/**
 * @brief 记一条被吞掉的回调错误（进**预分配**环形缓冲）。[INTERNAL]
 * @param[in] callbackIndex 出错回调的下标。
 * @param[in] status        回调返回的错误码。
 * @return 无。
 */
void XgI_Crash_NoteCallbackError(int32_t callbackIndex, XgStatus status);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_CRASHHANDLER_H */
