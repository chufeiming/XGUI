/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Resource.h
 *  模块:   app（L9 应用与扩展） / resource（资源包与资源查找）
 *  职责:   资源包、主题包/字体包的挂载与资源查找
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **资源包是不可信输入**：资源包可能来自网络或用户目录，其内容**不得**
 *      被信任。故资源包解析必须受 12 篇 §2 的**四类限额**约束
 *      （深度/节点数/字节/时长），且**限额检查必须在分配之前**——
 *      先按声明尺寸分配再检查是无效防护。
 *
 *      **资源查找是"最具体优先"**：查找顺序为
 *      显式路径 → 资源包（后挂载的优先）→ 内置资源 → 失败。
 *      "后挂载优先"让主题包能覆盖内置资源，是工业级主题机制的前提。
 *
 *      **查找结果的所有权三态**：挂载的资源包内容是 `borrowed`（随包卸载
 *      失效）；由内核拷贝出来的字节是 `owned`；`XgArena` 作用域内的是
 *      `arena-scoped`。**混用这三种是悬垂指针的头号来源**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem
 *  导出:   XgResourceBundle、XgResourceKind、XgResource_Open/Close/
 *          Mount/Unmount/Find/ReadBytes
 *  不变量: 同一路径至多挂载一次（重复挂载返回 XG_ALREADY_EXISTS）
 *  线程:   thread-affine（资源表归属宿主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L9 应用与扩展）
 *============================================================================*/
#ifndef XGUI_APP_RESOURCE_H
#define XGUI_APP_RESOURCE_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 资源包句柄
typedef XgHandle XgResourceBundle;

/// 资源种类 [STABLE]
///
/// ⚠ **枚举成员名带层前缀**：L4 `Render/PaintCmd.h` 也有一个 `XG_RESOURCE_IMAGE`
///   （命令引用的资源类别）⇒ **同名枚举成员跨层撞名 ⇒ 同时 include 即硬编译错误**
///   （`redeclaration of enumerator`，gcc 实测）。
///   ⇒ **裁定**：**改动 L9 侧**（本层尚无实现 ⇒ 零代价），保留 L4 的既有名字
///   （它已实现且已冻结）。
typedef enum XgResourceKind {
    XG_RESOURCE_UNKNOWN    = 0,  ///< 未知种类
    XG_RESOURCE_KIND_IMAGE = 1,  ///< 图像
    XG_RESOURCE_FONT       = 2,  ///< 字体
    XG_RESOURCE_STYLE      = 3,  ///< 样式表
    XG_RESOURCE_THEME      = 4,  ///< 主题包
    XG_RESOURCE_LAYOUT     = 5,  ///< 布局预设
    XG_RESOURCE_TEXT       = 6,  ///< 文本/翻译
    XG_RESOURCE_RAW        = 7   ///< 原始字节
} XgResourceKind;

/**
 * @brief 打开资源包。[STABLE]
 * @param[in]  path    资源包路径（UTF-8；由调用方提供，内核不做路径逃逸检查）。
 * @param[out] out     新建的资源包句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空或 path 为空。
 * @retval XG_APP_IO_OPEN_FAILED 打开失败（路径非法/权限不足/格式损坏）。
 * @retval XG_OVERFLOW        超出限额（12 篇 §2）。
 * @note 打开**不挂载**；挂载用 `XgResource_Mount`。
 */
XgStatus XgResource_Open(const char* path, XgResourceBundle* out);

/**
 * @brief 关闭资源包。[STABLE]
 * @param[in] bundle 资源包句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_IN_USE       仍处于挂载状态（须先卸载）。
 * @warning 关闭后，此前从该包借出的资源指针全部失效。
 */
XgStatus XgResource_Close(XgResourceBundle bundle);

/**
 * @brief 挂载资源包（其内容进入查找链）。[STABLE]
 * @param[in] bundle 资源包句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE    句柄悬空。
 * @retval XG_ALREADY_EXISTS 同一资源包已挂载。
 * @note 查找顺序为"**后挂载优先**"——新挂载的包可覆盖旧包中的同名资源。
 */
XgStatus XgResource_Mount(XgResourceBundle bundle);

/**
 * @brief 卸载资源包。[STABLE]
 * @param[in] bundle 资源包句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_NOT_FOUND     该包未挂载。
 */
XgStatus XgResource_Unmount(XgResourceBundle bundle);

/**
 * @brief 查找资源。[STABLE]
 * @param[in]  path  资源路径（UTF-8，包内相对路径）。
 * @param[out] kind 资源种类输出（可空）。
 * @return 成功返回资源数据指针；失败返回 NULL。
 * @note 返回的是**借用视图**（`borrowed`）：随资源包卸载而失效，**禁止释放**。
 *       需长期持有时用 `XgResource_ReadBytes` 拷贝。
 * @warning 该函数不返回状态码（历史包袱），失败原因需另查诊断通道。
 */
const void* XgResource_Find(const char* path, XgResourceKind* kind);

/**
 * @brief 读取资源内容到调用方缓冲。[STABLE]
 * @param[in]  path 资源路径（UTF-8）。
 * @param[out] buf  目标缓冲（可空）。
 * @param[in]  cap  缓冲字节数。
 * @param[out] len  实际长度（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM buf 与 cap 的组合非法（buf 为空但 cap 非 0，或 buf 非空但 cap 为 0）。
 * @retval XG_NOT_FOUND 资源不存在。
 * @retval XG_OVERFLOW  缓冲不足（此时 len 写入需求字节数）。
 * @note 两段式：传 cap=0 且 buf=NULL 是**合法**的查询调用（此时 len 写入需求字节数，
 *       返回 XG_OK）；除此之外 buf/cap 的其它非法组合返回 XG_BAD_PARAM。
 */
XgStatus XgResource_ReadBytes(const char* path, void* buf, int32_t cap, int32_t* len);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_RESOURCE_H */
