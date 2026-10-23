/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   X11Backend.h
 *  模块:   platform（L1 平台抽象） / internal（私有契约：X11 后端的数据形态）
 *  职责:   X11 后端的运行期探测、编译期可用性与白盒出口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **链接期零 libX11 依赖；没有 X11 开发头也能编译**：核心层是"零第三方
 *      运行时依赖"（00 篇 §2），平台后端若静态链 libX11 就把它变成库的硬依赖 ⇒
 *      X11 后端**只在运行期** `dlopen("libX11.so.6")` + `dlsym` 取函数
 *      （`dlfcn.h` 属 libc，无新增依赖）。没有 X11 头的机器**照样能编译**：整个
 *      实现 TU 用 `__has_include` 守卫 ⇒ 编译成"后端不可用"的空实现
 *      （`XgI_X11Compiled()` 恒假、`XgI_X11Ops()` 恒空、注册表里
 *      `available=false` + 原因文本）⇒ 宿主如实回退，**不是**编译失败。
 *
 *      **本私有头不依赖 X11 头；"已实现"（编译期）与"可用"（运行期）是两件事**：
 *      头里**不出现任何 X11 类型**（XID 以 uint64_t 出面）⇒ 无论构建机有没有
 *      X11 头，这个头都能被包含（测试与诊断代码因此没有 conditional 依赖）。
 *      注册表条目的 `available` 表达的是"本构建是否实现了该后端"；X11 能不能用
 *      还取决于**运行环境**（DISPLAY 是否设置、libX11 能否 dlopen、X 服务端是否
 *      可达）⇒ 探测链在选它之前问一次运行期探测（`XgI_X11Probe`），失败即出局
 *      并把**具体原因**（DISPLAY 的值 / dlopen 错误串 / 缺失的符号名）写进诊断
 *      文本（04 篇 §4.3：回退必须可诊断，绝不静默降级）。
 *
 *      **窗口句柄仍由内核铸造**：后端只把 `XgHandle` 当**不透明令牌**存下来，
 *      用途只有一个——让后端产生的原始事件能带上目标窗口（纪律写在
 *      `Platform/Internal/Backend.h` 的盒式头里）。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/backend（后端操作表与原始事件契约）
 *  导出:   （私有，非公共 ABI 面）XgI_X11Compiled、XgI_X11UnavailableNote、
 *          XgI_X11Probe、XgI_X11Ops、XgI_X11WindowDrawable、XgI_X11SurfaceDrawable
 *  不变量: 探测失败时原因文本非空；XID 出面一律用 uint64_t（不泄漏 X11 类型）
 *  线程:   ctx-confined（后端实例属创建它的线程）；探测本身是进程级只读
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-G 组：X11 平台后端落地：运行期探测 + 私有形态
 *                      + 白盒出口；链接期零 libX11 依赖）
 *============================================================================*/
#ifndef XGUI_PLATFORM_INTERNAL_X11BACKEND_H
#define XGUI_PLATFORM_INTERNAL_X11BACKEND_H

#include <stdint.h>

#include "Platform/Internal/Backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 探测模式 ─────────────────────────────────────────────────────────────── */
#define XG_I_X11_PROBE_EXPLICIT 0  ///< 显式指定该后端（只问"环境能不能用"）
#define XG_I_X11_PROBE_AUTO     1  ///< 自动探测链（额外要求"允许自动选中"）

/**
 * 本构建是否含 X11 支持（**编译期事实**：有没有 X11 开发头）。
 * @return true = 编译进了真实现；false = 空实现（后端在本构建中不存在）。
 */
bool XgI_X11Compiled(void);

/**
 * 取编译期不可用原因（**供诊断文本**）。
 * @return 原因文本（不可空）；本构建含 X11 支持时返回空串。
 */
const char* XgI_X11UnavailableNote(void);

/**
 * 运行期可用性探测（**可用性 = 编译期支持 ∧ 环境可用**）。
 * @param[in]  mode       探测模式（XG_I_X11_PROBE_*）。
 * @param[out] reason     不可用原因文本（不可空；成功时清空）。
 * @param[in]  reasonCap  原因缓冲字节数。
 * @return XG_OK（可用）/ XG_PLATFORM_NO_DISPLAY（无显示服务端）/
 *         XG_UNSUPPORTED（本构建不支持 / 自动选中未开）。
 * @note 失败时原因文本**非空且含可诊断信息**（DISPLAY 的值、dlopen 错误串、
 *       缺失的符号名）——这是"回退必须可诊断"的兑现点（04 篇 §4.3）。
 */
XgStatus XgI_X11Probe(int32_t mode, char* reason, int32_t reasonCap);

/**
 * 取 X11 后端的操作表（**私有 vtable**，形态见 `Platform/Internal/Backend.h`）。
 * @return 操作表指针；本构建不含 X11 支持时返回空指针。
 */
const XgBackendOps* XgI_X11Ops(void);

/**
 * 取窗口的 X11 窗口 ID（**白盒**：诊断与测试用）。
 * @param[in]  native 平台侧窗口对象（不可空）。
 * @param[out] outXid XID（失败时不写）。
 * @return XG_OK / XG_BAD_PARAM / XG_STALE_HANDLE。
 * @note 公共面走 `XgWindow_AskNativeHandle`（真实窗口后端 ⇒ 有原生句柄）；
 *       本出口是"XID 的精确值"（公共面只保证非空指针）。
 */
XgStatus XgI_X11WindowDrawable(void* native, uint64_t* outXid);

/**
 * 取表面的 X11 drawable ID（**白盒**：诊断与测试用）。
 * @param[in]  native 平台侧表面对象（不可空）。
 * @param[out] outXid drawable ID（失败时不写）。
 * @return XG_OK / XG_BAD_PARAM。
 * @note ⚠ **公共面不提供这条路**：X11 后端**不发布**
 *       `XG_PLATFORM_CAP_SURFACE_NATIVE`（表面是服务端侧 drawable，没有 CPU
 *       可见像素）⇒ `XgSurface_AskNativeHandle` 如实报"不暴露原生句柄"，
 *       能力位与实际行为必须一致（04 篇 §3.1）；drawable ID 走本白盒出口。
 */
XgStatus XgI_X11SurfaceDrawable(void* native, uint64_t* outXid);

/**
 * 模拟窗口管理器的关闭请求（**白盒**：测试用；真实路径是 WM → ClientMessage）。
 * @param[in] native 平台侧窗口对象（不可空）。
 * @return XG_OK（已投递）/ XG_BAD_PARAM / XG_STALE_HANDLE。
 * @note 投递给自己的窗口一条 `WM_PROTOCOLS` / `WM_DELETE_WINDOW` 的
 *       ClientMessage ⇒ 事件泵的翻译路径与真实场景**同一条**（不是旁门）。
 */
XgStatus XgI_X11SimulateCloseRequest(void* native);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_INTERNAL_X11BACKEND_H */
