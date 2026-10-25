/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Platform.h
 *  模块:   platform（L1 平台抽象） / platform（平台总入口、能力协商与后端发现）
 *  职责:   平台实例的初始化/关闭、后端发现、能力位协商与诊断快照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **能力位是"能不能"而不是"怎么做到"**：Qt QPA 用一个扁平的能力枚举，
 *      粒度是整个平台，无法表达"这个平台支持 A 但不支持 B"，于是上层只能在
 *      运行期撞上 nullptr（研究篇 §3）。XGUI 把能力位**按域分块**（每域 8 位），
 *      且**每个能力位都必须有对应降级路径**——没有降级路径的能力位不得发布
 *      （04 篇 §3.2）。上层据此在**发问前**就知道"这个平台上做不了什么"。
 *      **位宽与查询面必须对齐**：位值是 64 位的，查询面也得是 64 位的
 *      ⇒ 32 位查询面只能覆盖低 32 位 ⇒ 域 4（位 32–39）及以上**必须**走
 *      `*64` 接口 ⇒ 否则能力位就是**在公共面却查不到**＝**头在说谎**。
 *
 *      **平台后端是插件，但走的是"进程内直调"**：后端要创建窗口、持有原生句柄、
 *      接入事件循环，这些无法跨进程（04 篇 Q3）。故平台后端是 19 篇插件机制的
 *      **显式例外**；但 ABI 对账、版本校验、结构化拒绝原因一律不打折。
 *
 *      **失败必须可诊断**：初始化失败时 `XgPlatform_AskBackendName` 仍能返回
 *      "选中了什么 + 为什么回退"，而不是让宿主在无信息的失败前盲猜（20 篇 C8）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、platform/display
 *  导出:   XgPlatformOptions、XG_PLATFORM_CAP_*、XG_CAP_DOMAIN_SHIFT、
 *          XgPlatform_Initialize/Shutdown/AskBackendName/AskCaps/HasCap/
 *          AskCaps64/HasCap64/AskDisplayCount/AskDisplay/DumpDiagnostics
 *  不变量: 能力位各域不重叠（域 0=窗口 1=表面 2=输入 3=主题设备 4=缩放显示）；
 *          Initialize 成功后 AskCaps 恒非零；AskCaps64 的低 32 位恒等于
 *          AskCaps 的返回值；HasCap64(c) 在 c < 2^32 时恒等于 HasCap(c)；
 *          Shutdown 后再 Initialize 允许
 *  线程:   ctx-confined（平台实例属调用 Initialize 的线程；查询为只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L1 平台抽象）
 *      2026-10-24  rev2  「导出」字段订正：`XgPlatform_Caps` → `XG_PLATFORM_CAP_*`
 *                      （本头无该符号，能力位以宏族表达）
 *      2026-10-25  rev3  **纯追加 64 位能力位查询面**：`XgPlatform_AskCaps64` /
 *                      `XgPlatform_HasCap64`（域 4 位 32–39 此前在公共面查不到）；
 *                      既有 `AskCaps`/`HasCap` 的**签名与语义零改动**，仅补
 *                      `@note` 明写只覆盖低 32 位并交叉引用新接口（注释级订正）
 *============================================================================*/
#ifndef XGUI_PLATFORM_PLATFORM_H
#define XGUI_PLATFORM_PLATFORM_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Platform/Display.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 能力位布局 ─────────────────────────────────────────────────────────────
 * 高位是域号，低位是域内位；每域占 8 位。域号 = 位号 / XG_CAP_DOMAIN_SHIFT。
 * 能力位值即 ABI，只追加不复用；**每个位必须有降级路径**（04 篇 §3.2）。
 * ──────────────────────────────────────────────────────────────────────── */
#define XG_CAP_DOMAIN_SHIFT 8  ///< 能力位域宽（位）：域号 = 位号 / 本值

/* 域 0：窗口（位 0–7） */
#define XG_PLATFORM_CAP_WINDOW_MULTI       0x00000001u  ///< 多窗口
#define XG_PLATFORM_CAP_WINDOW_RESIZE      0x00000002u  ///< 程序化 resize
#define XG_PLATFORM_CAP_WINDOW_TRANSPARENT 0x00000004u  ///< 透明窗口
#define XG_PLATFORM_CAP_WINDOW_NO_DECOR    0x00000008u  ///< 无边框窗口
#define XG_PLATFORM_CAP_WINDOW_NATIVE     0x00000010u  ///< 平台有**真实窗口后端**
                                              ///< （离屏/无 DISPLAY 环境不具备 ⇒
                                              ///< 宿主据此知道"拿不到原生窗口"）

/* 域 1：表面（位 8–15） */
#define XG_PLATFORM_CAP_SURFACE_VSYNC      0x00000100u  ///< 垂直同步
#define XG_PLATFORM_CAP_SURFACE_OFFSCREEN  0x00000200u  ///< 离屏表面
#define XG_PLATFORM_CAP_SURFACE_NATIVE     0x00000400u  ///< 可取原生句柄

/* 域 2：输入（位 16–23） */
#define XG_PLATFORM_CAP_INPUT_TOUCH        0x00010000u  ///< 触摸
#define XG_PLATFORM_CAP_INPUT_PEN          0x00020000u  ///< 笔压/倾斜
#define XG_PLATFORM_CAP_INPUT_IME          0x00040000u  ///< 系统 IME
#define XG_PLATFORM_CAP_INPUT_GESTURE      0x00080000u  ///< 系统级手势

/* 域 3：主题与设备（位 24–31） */
#define XG_PLATFORM_CAP_THEME_NATIVE        0x01000000u  ///< 平台原生主题
#define XG_PLATFORM_CAP_CURSOR_CUSTOM      0x02000000u  ///< 自定义光标图像
#define XG_PLATFORM_CAP_CLIPBOARD_HTML      0x04000000u  ///< HTML 剪贴板
#define XG_PLATFORM_CAP_SCALE_FRACTIONAL   0x08000000u  ///< 分数缩放

/* 域 4：缩放与显示（位 32–39） */
#define XG_PLATFORM_CAP_SCALE_PER_MONITOR   0x0000010000000000u  ///< 每显示器独立缩放
#define XG_PLATFORM_CAP_DISPLAY_HOTPLUG     0x0000020000000000u  ///< 显示器热插拔

/* 便捷别名：与 SURFACE_VSYNC 同一位的简写（同值，非两个能力） */
#define XG_PLATFORM_CAP_VSYNC XG_PLATFORM_CAP_SURFACE_VSYNC

/// 平台初始化选项（版本化：structSize 打头）
typedef struct XgPlatformOptions {
    int32_t    structSize;   ///< **必须** = sizeof(XgPlatformOptions)（向前兼容守卫）
    const char* platformName;///< 期望的平台名（UTF-8）；NULL = 按平台默认顺序探测
    const char* appName;     ///< 应用名（UTF-8），用于窗口类名与任务栏；可空
    void*      user;         ///< 透传给平台后端的宿主上下文；可空
} XgPlatformOptions;

/**
 * @brief 初始化平台实例（发现并加载后端）。[STABLE]
 * @param[in] opts 初始化选项（不可空；structSize 必须为 sizeof(XgPlatformOptions)）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM           opts 为空或 structSize 不匹配。
 * @retval XG_PLATFORM_NO_DISPLAY 无可用显示设备/服务端（无 X display、无 compositor 等）。
 * @retval XG_PLATFORM_NO_BACKEND 探测链与回退链均失败，无可用后端。
 * @retval XG_PLATFORM_BACKEND_FAIL 后端存在但初始化失败。
 * @retval XG_PLATFORM_BACKEND_MISMATCH 后端 ABI/能力与宿主不匹配。
 * @retval XG_TIMEOUT             后端握手超时。
 * @note 失败后 `XgPlatform_AskBackendName` 仍可返回"选中了什么 + 为什么回退"。
 * @warning 必须在**任何窗口/对象创建之前**调用；进程级单例，不可重复初始化。
 * @see XgPlatform_Shutdown()
 */
XgStatus XgPlatform_Initialize(const XgPlatformOptions* opts);

/**
 * @brief 关闭平台实例（释放后端资源）。[STABLE]
 * @return XgStatus 成功返回 XG_OK。
 * @note 逆序释放：先销毁窗口与表面，再销毁后端。未初始化时调用无操作。
 * @warning 关闭后不得再使用任何平台句柄（窗口/表面/显示器/光标）。
 * @see XgPlatform_Initialize()
 */
XgStatus XgPlatform_Shutdown(void);

/**
 * @brief 查询实际生效的后端名与回退原因。[STABLE]
 * @param[out] buf 名称缓冲（可空，仅用于两段式查询）。
 * @param[in]  cap 缓冲字节数。
 * @param[out] len 实际写入长度（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM cap 为 0 且 buf 非空。
 * @retval XG_OVERFLOW  缓冲不足；*len 已写入**需求字节数**（含结尾 NUL）。
 * @note 文本形如 "xcb" 或 "offscreen (reason: no display)"，供宿主定位部署问题。
 */
XgStatus XgPlatform_AskBackendName(char* buf, int32_t cap, int32_t* len);

/**
 * @brief 查询平台后端提供的能力位。[STABLE]
 * @param[out] caps 能力位掩码（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM caps 为空。
 * @retval XG_PLATFORM_NO_BACKEND 平台未初始化。
 * @note 域 0=窗口 域 1=表面 域 2=输入 域 3=主题设备 域 4=缩放显示。
 * @note **只交付低 32 位**：域 4（位 32–39，缩放与显示）的位值 >= 2^32
 *       ⇒ 本接口**表达不了** ⇒ 查域 4 **必须**改用 `XgPlatform_AskCaps64()`。
 * @note 低 32 位与 `XgPlatform_AskCaps64()` 的返回值**逐位相等**（同一份内部状态）。
 * @see XgPlatform_HasCap()
 * @see XgPlatform_AskCaps64()
 */
XgStatus XgPlatform_AskCaps(uint32_t* caps);

/**
 * @brief 判断平台是否具备某项能力。[STABLE]
 * @param[in] cap 待查能力位（XG_PLATFORM_CAP_* 之一）。
 * @return true 表示具备该能力。
 * @note 未初始化时恒返回 false。
 * @note **只覆盖低 32 位**：域 4（位 32–39，缩放与显示）的位值 >= 2^32
 *       ⇒ 本接口**查不到** ⇒ 查域 4 **必须**改用 `XgPlatform_HasCap64()`。
 * @see XgPlatform_AskCaps()
 * @see XgPlatform_HasCap64()
 */
bool XgPlatform_HasCap(uint32_t cap);

/**
 * @brief 查询平台后端提供的能力位（**完整 64 位**）。[STABLE]
 * @param[out] caps 能力位掩码（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM caps 为空。
 * @retval XG_PLATFORM_NO_BACKEND 平台未初始化。
 * @note 域 0=窗口 域 1=表面 域 2=输入 域 3=主题设备 域 4=缩放显示。
 * @note **低 32 位与 `XgPlatform_AskCaps()` 的返回值逐位相等**（同一份内部状态
 *       ⇒ 两个查询面不得分叉）。
 * @see XgPlatform_AskCaps()
 * @see XgPlatform_HasCap64()
 */
XgStatus XgPlatform_AskCaps64(uint64_t* caps);

/**
 * @brief 判断平台是否具备某项能力（**可查 >= 2^32 的能力位**）。[STABLE]
 * @param[in] cap 待查能力位（XG_PLATFORM_CAP_* 之一）。
 * @return true 表示具备该能力。
 * @note 未初始化时恒返回 false。
 * @note `cap < 2^32` 时与 `XgPlatform_HasCap((uint32_t)cap)` **完全一致**。
 * @see XgPlatform_HasCap()
 * @see XgPlatform_AskCaps64()
 */
bool XgPlatform_HasCap64(uint64_t cap);

/**
 * @brief 查询显示器数量。[STABLE]
 * @param[out] n 显示器数量（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM n 为空。
 * @retval XG_PLATFORM_NO_DISPLAY 平台未初始化或无可用显示器。
 * @note 数量会随热插拔变化；配合 XgDisplay_AskGeneration 判断是否过期。
 */
XgStatus XgPlatform_AskDisplayCount(int32_t* n);

/**
 * @brief 查询第 index 个显示器的描述快照。[STABLE]
 * @param[in]  index 显示器序号（0 起）。
 * @param[out] out   显示器描述（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_RANGE        index 越界。
 * @retval XG_PLATFORM_NO_DISPLAY 平台未初始化或无可用显示器。
 * @note 返回的是**快照**；热插拔后须重新查询。
 */
XgStatus XgPlatform_AskDisplay(int32_t index, XgDisplayDesc* out);

/**
 * @brief 导出平台诊断快照（一次性文本）。[STABLE]
 * @param[out] buf 文本缓冲（可空，仅用于两段式查询）。
 * @param[in]  cap 缓冲字节数。
 * @param[out] len 实际写入长度（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM cap 为 0 且 buf 非空。
 * @retval XG_OVERFLOW  缓冲不足；*len 已写入**需求字节数**（含结尾 NUL）。
 * @note 内容含后端名与回退原因、能力位、显示器列表与因子、主题代次、窗口列表与
 *       状态、表面列表与丢失状态、输入设备列表、剪贴板格式位——故障现场直接贴出。
 */
XgStatus XgPlatform_DumpDiagnostics(char* buf, int32_t cap, int32_t* len);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_PLATFORM_H */
