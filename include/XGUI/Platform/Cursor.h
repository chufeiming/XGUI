/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Cursor.h
 *  模块:   platform（L1 平台抽象） / cursor（光标形态与当前光标）
 *  职责:   光标的创建、销毁与设置
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **光标形态是平台资源**：Win32 用 `SetCursor` + `LoadCursor`/`CreateIconIndirect`，
 *      X11 用 `XDefineCursor`，Wayland 用 `wl_pointer.set_cursor`（需 surface enter），
 *      Cocoa 用 `NSCursor`（20 篇 §5）。四种路径的共同点是**平台提供形状**——
 *      故 L1 用"形状枚举 + 可选自定义图像"表达，不泄漏平台类型（20 篇纪律 1）。
 *
 *      **自定义图像需能力位**：平台不支持自定义光标图像时
 *      （`XG_PLATFORM_CAP_CURSOR_CUSTOM` 缺失），退化为平台原生形状，
 *      而不是报错——光标是装饰性能力，不该阻断交互。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgCursorShape、XG_CURSOR_SHAPE_*、XgCursorDesc、XgCursor_Create/
 *          Destroy/Set/AskCurrent
 *  不变量: 同一时刻至多一个光标为"当前光标"；销毁当前光标后自动恢复平台默认
 *  线程:   ctx-confined（当前光标是进程级全局状态；访问须串行）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L1 平台抽象）
 *============================================================================*/
#ifndef XGUI_PLATFORM_CURSOR_H
#define XGUI_PLATFORM_CURSOR_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 光标形状（值即 ABI，只追加不复用） ─────────────────────────────────── */
#define XG_CURSOR_SHAPE_ARROW        0u  ///< 默认箭头
#define XG_CURSOR_SHAPE_IBEAM        1u  ///< 文本选择（I 形）
#define XG_CURSOR_SHAPE_CROSS        2u  ///< 十字（精确选择）
#define XG_CURSOR_SHAPE_POINTING     3u  ///< 手型（可点击）
#define XG_CURSOR_SHAPE_WAIT         4u  ///< 等待（忙碌）
#define XG_CURSOR_SHAPE_PROGRESS     5u  ///< 后台工作
#define XG_CURSOR_SHAPE_NOT_ALLOWED  6u  ///< 禁止
#define XG_CURSOR_SHAPE_RESIZE_H     7u  ///< 水平缩放
#define XG_CURSOR_SHAPE_RESIZE_V     8u  ///< 垂直缩放
#define XG_CURSOR_SHAPE_RESIZE_NWSE  9u  ///< 左上-右下缩放
#define XG_CURSOR_SHAPE_RESIZE_NESW  10u ///< 右上-左下缩放
#define XG_CURSOR_SHAPE_MOVE         11u ///< 移动
#define XG_CURSOR_SHAPE_HELP         12u ///< 帮助
#define XG_CURSOR_SHAPE_SIZE_ALL     13u ///< 全尺寸拖拽

/// 光标形状（值即 ABI，只追加不复用）
typedef enum XgCursorShape {
    XG_CURSOR_ARROW        = XG_CURSOR_SHAPE_ARROW,        ///< 默认箭头
    XG_CURSOR_IBEAM        = XG_CURSOR_SHAPE_IBEAM,        ///< 文本选择
    XG_CURSOR_CROSS        = XG_CURSOR_SHAPE_CROSS,        ///< 十字
    XG_CURSOR_POINTING     = XG_CURSOR_SHAPE_POINTING,     ///< 手型
    XG_CURSOR_WAIT         = XG_CURSOR_SHAPE_WAIT,         ///< 等待
    XG_CURSOR_PROGRESS     = XG_CURSOR_SHAPE_PROGRESS,     ///< 后台工作
    XG_CURSOR_NOT_ALLOWED  = XG_CURSOR_SHAPE_NOT_ALLOWED,  ///< 禁止
    XG_CURSOR_RESIZE_H     = XG_CURSOR_SHAPE_RESIZE_H,     ///< 水平缩放
    XG_CURSOR_RESIZE_V     = XG_CURSOR_SHAPE_RESIZE_V,     ///< 垂直缩放
    XG_CURSOR_RESIZE_NWSE  = XG_CURSOR_SHAPE_RESIZE_NWSE,  ///< 左上-右下缩放
    XG_CURSOR_RESIZE_NESW  = XG_CURSOR_SHAPE_RESIZE_NESW,  ///< 右上-左下缩放
    XG_CURSOR_MOVE         = XG_CURSOR_SHAPE_MOVE,         ///< 移动
    XG_CURSOR_HELP         = XG_CURSOR_SHAPE_HELP,         ///< 帮助
    XG_CURSOR_SIZE_ALL     = XG_CURSOR_SHAPE_SIZE_ALL      ///< 全尺寸拖拽
} XgCursorShape;

/// 光标描述（版本化：structSize 打头）
typedef struct XgCursorDesc {
    int32_t  structSize;  ///< **必须** = sizeof(XgCursorDesc)（向前兼容守卫）
    uint32_t shape;       ///< 形状（XgCursorShape 之一）
    uint32_t hotX;        ///< 热点 x（图像像素）
    uint32_t hotY;        ///< 热点 y（图像像素）
    uint32_t imageHandle; ///< 自定义图像句柄（0 = 用平台原生形状）
} XgCursorDesc;

/**
 * @brief 创建光标。[STABLE]
 * @param[in]  desc 光标描述（不可空；structSize 必须为 sizeof(XgCursorDesc)）。
 * @param[out] out  新建光标句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    desc 或 out 为空，或 structSize 不匹配。
 * @retval XG_STALE_HANDLE  desc->imageHandle 悬空（世代号不匹配）。
 * @retval XG_UNSUPPORTED  当前平台不支持自定义光标图像（MILD 级；退化为原生形状）。
 * @note 描述里的 imageHandle 只在 shape 为自定义时有意义；0 表示用平台原生形状。
 * @see XgCursor_Destroy()
 */
XgStatus XgCursor_Create(const XgCursorDesc* desc, XgHandle* out);

/**
 * @brief 销毁光标。[STABLE]
 * @param[in] cursor 光标句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 销毁当前光标会自动恢复平台默认光标。
 */
XgStatus XgCursor_Destroy(XgHandle cursor);

/**
 * @brief 设置当前光标。[STABLE]
 * @param[in] cursor 光标句柄；传 XG_HANDLE_NULL 恢复平台默认光标。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_UNSUPPORTED  当前平台不支持该光标（MILD 级；保持原光标）。
 * @note 同一时刻至多一个光标为当前光标。
 * @warning 当前光标是进程级全局状态；并发设置须由调用方串行化。
 * @see XgCursor_AskCurrent()
 */
XgStatus XgCursor_Set(XgHandle cursor);

/**
 * @brief 查询当前光标。[STABLE]
 * @param[out] out 当前光标句柄（失败时不写；无自定义光标时为 XG_HANDLE_NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 返回 XG_HANDLE_NULL 表示"当前用的是平台默认光标"。
 */
XgStatus XgCursor_AskCurrent(XgHandle* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_CURSOR_H */
