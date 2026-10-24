/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Window.h
 *  模块:   platform（L1 平台抽象） / window（顶层窗口）
 *  职责:   顶层窗口的创建、显隐、几何与状态查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **窗口丢失是状态迁移，不是错误**：平台销毁窗口（用户注销、显示器热插拔
 *      迁走、宿主崩溃）后，句柄仍可查询，但一切改变平台状态的操作必须失败。
 *      XGUI 选**不可逆**：Wayland 的 `wl_surface` 一旦销毁无法重建，跨平台统一的
 *      "复活"并不存在，故不复刻 Qt 的 `QPlatformWindow::create()` 复活路径
 *      （04 篇 §7.2）。上层收到 XG_EVENT_WINDOW_LOST 后应销毁并重建。
 *
 *      **不支持平台父子窗口**：三平台的父子语义完全不同（Win32 真子 HWND、
 *      X11 只有 transient、Wayland 完全没有），Qt 为此专门设了能力位（研究篇 §3）。
 *      XGUI 统一为"逻辑父子 + 独立顶层窗口"，模态用 **transient** 表达
 *      （有置顶与关联语义，但**无层级**）——差异只在一处。
 *
 *      **几何一律逻辑像素**：平台折算在 L1 边界完成一次；上层不接触设备像素。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgWindowDesc、XgWindowInfo、XG_WINDOW_FLAG_*、XG_WINDOW_STATE_*、
 *          XgWindow_Create/Destroy/Show/Hide/
 *          SetTitle/AskTitle/SetBounds/AskBounds/AskState/AskNativeHandle/
 *          AskCount/AskInfo
 *  不变量: 同一窗口的状态位中 LOST 与 VISIBLE 互斥；宽高参数非负；
 *          窗口枚举只含**存活**窗口（平台已销毁者不在其中）
 *  线程:   ctx-confined（窗口属创建它的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L1 平台抽象）
 *      2026-10-21  rev2  负责人冻结三处：`XgWindowDesc.parent` 由 uint32_t 改
 *                      `XgHandle`（64 位句柄用 32 位存会静默截断 ⇒ 父句柄可能
 *                      变成别的窗口）；补窗口枚举 `XgWindow_AskCount/AskInfo`
 *                      （解 L9 的"窗口存活"判据缺口）；补 `XG_UNSUPPORTED`
 *                      （无真实窗口后端）与 `XG_RANGE`（标题超长）两个未列返回码
 *      2026-10-23  rev3  **批次 3 公共面冻结**：`XgWindow_Show` 增列 `XG_UNSUPPORTED`
 *                      返回码（后端**无显示能力**时明确拒绝，**不**谎报"已显示"）——纯
 *                      文档级，零 ABI 破坏；措辞按**后端能力**表述（离屏后端**有** show
 *                      能力 ⇒ 返 `XG_OK` 并置可见位）。
 *      2026-10-24  rev4  「导出」字段订正：删除冗余虚构类型 `XgWindowFlags`、
 *                      `XgWindowState`（真实宏族 `XG_WINDOW_FLAG_*` /
 *                      `XG_WINDOW_STATE_*` 已在列）
 *============================================================================*/
#ifndef XGUI_PLATFORM_WINDOW_H
#define XGUI_PLATFORM_WINDOW_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 窗口标志位（值即 ABI，只追加不复用） ──────────────────────────────── */
#define XG_WINDOW_FLAG_RESIZABLE    0x00000001u  ///< 允许用户调整大小
#define XG_WINDOW_FLAG_NO_DECOR     0x00000002u  ///< 无标题栏/边框（自绘）
#define XG_WINDOW_FLAG_NO_TASKBAR   0x00000004u  ///< 不在任务栏/程序坞出现
#define XG_WINDOW_FLAG_TOOL_WINDOW  0x00000008u  ///< 工具窗（不参与 Alt+Tab）
#define XG_WINDOW_FLAG_TRANSPARENT  0x00000010u  ///< 透明窗口
#define XG_WINDOW_FLAG_FULLSCREEN   0x00000020u  ///< 全屏
#define XG_WINDOW_FLAG_KEEP_ON_TOP  0x00000040u  ///< 置顶
#define XG_WINDOW_FLAG_TRANSIENT    0x00000080u  ///< 瞬态窗口（模态用；非平台子窗口）
#define XG_WINDOW_FLAG_MODAL        0x00000100u  ///< 模态（阻塞父窗口输入）
#define XG_WINDOW_FLAG_ACCEPT_FOCUS 0x00000200u  ///< 可获得键盘焦点

/* ── 窗口状态位（只读；值即 ABI，只追加不复用） ────────────────────────── */
#define XG_WINDOW_STATE_VISIBLE     0x0001u  ///< 可见
#define XG_WINDOW_STATE_FOCUSED     0x0002u  ///< 有键盘焦点
#define XG_WINDOW_STATE_MINIMIZED  0x0004u  ///< 最小化
#define XG_WINDOW_STATE_MAXIMIZED  0x0008u  ///< 最大化
#define XG_WINDOW_STATE_FULLSCREEN 0x0010u  ///< 全屏
#define XG_WINDOW_STATE_LOST       0x0020u  ///< 平台已销毁该窗口（不可逆）
#define XG_WINDOW_STATE_OBSCURED   0x0040u  ///< 被完全遮挡

/// 窗口描述（版本化：structSize 打头）
typedef struct XgWindowDesc {
    int32_t    structSize;    ///< **必须** = sizeof(XgWindowDesc)（向前兼容守卫）
    const char* title;        ///< 初始标题（UTF-8；可空）
    int32_t    x;             ///< 初始位置左（逻辑像素）
    int32_t    y;             ///< 初始位置上（逻辑像素）
    int32_t    width;         ///< 初始宽（逻辑像素，非负）
    int32_t    height;        ///< 初始高（逻辑像素，非负）
    uint32_t   flags;         ///< 窗口标志位（XG_WINDOW_FLAG_*）
    XgHandle   parent;        ///< 父窗口句柄（XG_HANDLE_NULL = 顶层；**逻辑**父子，
                              ///< 非平台子窗口）。⚠ 2026-10-21 由 `uint32_t` 改为
                              ///< `XgHandle`：句柄是 **64 位**，用 32 位存会**静默截断**
                              ///< （高位丢失 ⇒ 父句柄变成别的窗口）。
    uint32_t   surfaceFormat; ///< 期望的表面格式位（XG_SURFACE_FORMAT_*）
} XgWindowDesc;

/**
 * @brief 创建顶层窗口。[STABLE]
 * @param[in]  desc 窗口描述（不可空；structSize 必须为 sizeof(XgWindowDesc)）。
 * @param[out] out  新建窗口句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM                   desc 或 out 为空，或 structSize 不匹配。
 * @retval XG_PLATFORM_WINDOW_CREATE_FAIL 平台窗口创建失败（后端拒绝或资源不足）。
 * @retval XG_UNSUPPORTED                 请求的标志当前平台不支持（如无边框窗口，MILD 级）。
 * @note 窗口创建后处于**未映射**状态；需显式 XgWindow_Show 才可见。
 * @warning 窗口属创建它的线程；跨线程访问返回 XG_WRONG_THREAD。
 * @see XgWindow_Show()
 */
XgStatus XgWindow_Create(const XgWindowDesc* desc, XgHandle* out);

/**
 * @brief 销毁窗口。[STABLE]
 * @param[in] window 窗口句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE          句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_WINDOW_LOST  窗口已被平台销毁（不可逆，无需再销毁）。
 * @note 销毁后该窗口创建的一切表面同时失效。
 * @warning 窗口属创建它的线程；跨线程访问返回 XG_WRONG_THREAD。
 * @see XgWindow_Create()
 */
XgStatus XgWindow_Destroy(XgHandle window);

/**
 * @brief 显示窗口。[STABLE]
 * @param[in] window 窗口句柄。
 * @param[in] flags  显示标志（保留位，必须为 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM              window 为空句柄。
 * @retval XG_STALE_HANDLE           句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_WINDOW_LOST   窗口已被平台销毁（**不可复活**）。
 * @retval XG_UNSUPPORTED            当前后端**没有显示能力**（**按后端能力判定**：
 *                                   离屏后端**有** show 能力 ⇒ 返 `XG_OK` 并置
 *                                   可见位；真正无窗口系统的后端才走这一档）⇒
 *                                   **明确拒绝**，不谎报"已显示"（MILD 级：调用方
 *                                   的正确反应是跳过该路径）。
 * @note 平台在 X11/Wayland 上的"首次映射"会触发实际的 surface 提交。
 * @note ⚠ 返回 `XG_OK` **只**表示"后端已接受显示请求"；是否**真的可见**以
 *       `XgWindow_AskState` 的可见位为准（后端不支持时**不会**置可见位）。
 * @warning 窗口属创建它的线程；跨线程访问返回 XG_WRONG_THREAD。
 * @see XgWindow_Hide()
 */
XgStatus XgWindow_Show(XgHandle window, uint32_t flags);

/**
 * @brief 隐藏窗口。[STABLE]
 * @param[in] window 窗口句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            window 为空句柄。
 * @retval XG_STALE_HANDLE         句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_WINDOW_LOST 窗口已被平台销毁。
 * @note 隐藏后窗口仍可再次显示（与"丢失"不同）。
 * @warning 窗口属创建它的线程；跨线程访问返回 XG_WRONG_THREAD。
 * @see XgWindow_Show()
 */
XgStatus XgWindow_Hide(XgHandle window);

/**
 * @brief 设置窗口标题。[STABLE]
 * @param[in] window 窗口句柄。
 * @param[in] utf8   标题（UTF-8；可空表示置空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            utf8 非 NUL 结尾的非法编码。
 * @retval XG_STALE_HANDLE         句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_WINDOW_LOST 窗口已被平台销毁。
 * @retval XG_RANGE                标题超过长度上限（64 KiB；**不截断**）。
 * @note 标题会被内核复制，调用方可在返回后立即释放 utf8。
 * @warning 窗口属创建它的线程；跨线程访问返回 XG_WRONG_THREAD。
 */
XgStatus XgWindow_SetTitle(XgHandle window, const char* utf8);

/**
 * @brief 查询窗口标题。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[out] buf    标题缓冲（可空，仅用于两段式查询）。
 * @param[in]  cap    缓冲字节数。
 * @param[out] len    实际写入长度（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    cap 为 0 且 buf 非空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_OVERFLOW     缓冲不足；*len 已写入**需求字节数**（含结尾 NUL）。
 * @note 两段式：先传 buf=NULL/cap=0 取需求长度，再传足量缓冲取值。
 */
XgStatus XgWindow_AskTitle(XgHandle window, char* buf, int32_t cap, int32_t* len);

/**
 * @brief 设置窗口几何（逻辑像素）。[STABLE]
 * @param[in] window 窗口句柄。
 * @param[in] x      左（逻辑像素）。
 * @param[in] y      上（逻辑像素）。
 * @param[in] width  宽（逻辑像素，非负）。
 * @param[in] height 高（逻辑像素，非负）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            width 或 height 为负。
 * @retval XG_STALE_HANDLE         句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_WINDOW_LOST 窗口已被平台销毁。
 * @retval XG_UNSUPPORTED          当前平台不支持程序化定位（MILD 级）。
 * @note Wayland 下客户端**无权自选全局坐标**，请求可能被 compositor 拒绝。
 * @warning 窗口属创建它的线程；跨线程访问返回 XG_WRONG_THREAD。
 */
XgStatus XgWindow_SetBounds(XgHandle window, int32_t x, int32_t y,
                            int32_t width, int32_t height);

/**
 * @brief 查询窗口几何（逻辑像素）。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[out] x      左（失败时不写）。
 * @param[out] y      上（失败时不写）。
 * @param[out] width  宽（失败时不写）。
 * @param[out] height 高（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    任一出参为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 返回的是平台**实际**几何，与 SetBounds 的请求可能不同（如窗口管理器约束）。
 */
XgStatus XgWindow_AskBounds(XgHandle window, int32_t* x, int32_t* y,
                             int32_t* width, int32_t* height);

/**
 * @brief 查询窗口状态位。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[out] state  状态位掩码（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    state 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note XG_WINDOW_STATE_LOST 置位表示窗口已被平台销毁，一切改变状态的操作失败。
 * @see XgWindow_AskBounds()
 */
XgStatus XgWindow_AskState(XgHandle window, uint32_t* state);

/**
 * @brief 查询窗口原生句柄。[STABLE]
 * @param[in]  window 窗口句柄。
 * @param[out] out    原生句柄指针（**borrowed**；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            out 为空。
 * @retval XG_STALE_HANDLE         句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_WINDOW_LOST 窗口已被平台销毁。
 * @retval XG_UNSUPPORTED          当前平台**无真实窗口后端**（离屏/无 DISPLAY）
 *                                ⇒ 不得写出参、不得返回伪指针（MILD 级）。
 * @note 所有权为 **borrowed**：随窗口失效，**禁止释放**；仅供后端互操作使用。
 * @note 宿主若要预先知道"本平台有无真实窗口"，查能力位
 *       `XG_PLATFORM_CAP_WINDOW_NATIVE`（见 `Platform.h`），**不要**靠本函数
 *       返回 UNSUPPORTED 反推（那是错误路径，不是能力查询）。
 */
XgStatus XgWindow_AskNativeHandle(XgHandle window, const void** out);

/* ───────────────────────────────────────────────────────────────────────────
 * 窗口枚举（2026-10-21 负责人冻结）
 *
 *  解决 L9 的依赖缺口 G3：「应用销毁时是否仍有窗口存活」此前**不可判定**
 *  （L1 公共面没有枚举出口 ⇒ L9 只能拿"已挂载资源包"当替代判据）。
 *  ⇒ 冻结为 L1 内的**只读快照**接口：值拷贝、不转移任何所有权、不跨层。
 * ──────────────────────────────────────────────────────────────────────── */

/// 窗口快照（版本化：structSize 打头）
typedef struct XgWindowInfo {
    int32_t  structSize;  ///< **必须** = sizeof(XgWindowInfo)（向前兼容守卫）
    uint64_t handle;      ///< 窗口句柄（`XgHandle` 的位模式，当**不透明标识**用）
    uint32_t state;       ///< 状态位（XG_WINDOW_STATE_*）
    uint32_t flags;       ///< 窗口标志位（XG_WINDOW_FLAG_*）
    int32_t  x;           ///< 左（逻辑像素）
    int32_t  y;           ///< 上（逻辑像素）
    int32_t  width;       ///< 宽（逻辑像素）
    int32_t  height;      ///< 高（逻辑像素）
} XgWindowInfo;

/**
 * @brief 取**存活**窗口数。[STABLE]
 * @param[out] count 存活窗口数（失败时不写；**不可空**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM count 为空。
 * @note **"存活"= 平台尚未销毁**：已丢失（`XG_WINDOW_STATE_LOST`）的窗口**不计入**。
 * @see XgWindow_AskInfo()
 */
XgStatus XgWindow_AskCount(int32_t* count);

/**
 * @brief 按下标取窗口快照。[STABLE]
 * @param[in]  index 窗口下标（`0 .. AskCount()-1`）。
 * @param[out] out   窗口快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空或 structSize 不匹配。
 * @retval XG_RANGE       index 越界（**不**静默返回最后一个）。
 * @note 快照是**值拷贝**：不含标题（标题走 `XgWindow_AskTitle`，它有两段式语义）。
 * @warning 窗口属创建它的线程；跨线程访问返回 XG_WRONG_THREAD。
 * @see XgWindow_AskCount()
 */
XgStatus XgWindow_AskInfo(int32_t index, XgWindowInfo* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_WINDOW_H */
