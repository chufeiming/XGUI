/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Backend.h
 *  模块:   platform（L1 平台抽象） / internal（私有契约：后端操作表与事件通道）
 *  职责:   平台后端操作表（vtable）、后端条目、原始事件通道与后端发现链的私有契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么 vtable 是内部面**：04 篇 §4.2 描述的 `XgPlatformBackend` 是
 *      **平台后端插件**的 ABI。但插件装载机制（19 篇）**尚未落地**——在没有
 *      装载机制时把 vtable 提升为公共插件 ABI 属**投机性公共面** ⇒ 本批只做
 *      **内部 vtable**（本文件），公共面零改动 ⇒ 不触发 ABI 冻结流程。
 *      待办（负责人排期）：插件加载器落地时，把本文件提升为
 *      `include/XGUI/Platform/Backend.h` ＋ ABI 快照 ＋ 版本号。
 *      **窗口句柄归内核，后端只持有"平台侧窗口对象"**：L1 的窗口表独占分区 6
 *      （世代号 ＋ 线程亲和 ＋ 分区闸门）⇒ 句柄必须由内核单点铸造，后端**不得**
 *      自造句柄。故窗口类 op 的窗口参数是 `void* native`（后端自己的窗口对象），
 *      而不是 04 篇草案里的 `XgHandle`——这是与 04 篇的**有意偏差**：句柄空间
 *      必须单点裁决，否则"窗口丢失即不可逆"（公共头硬约定）无法自证。
 *
 *      **原始事件通道是 L1 与 L5 的唯一接口**：平台后端**不直接产生 `XgEvent`**，
 *      它只产生**平台原始事件**（`XgRawEvent`）；L5 注册注入口
 *      （`XgI_PlatformSetEventSink`），由注入口把原始事件翻译成 `XgEvent` 并投入
 *      L5 队列（`XgEventQueue_Post`）⇒ 平台层**不依赖** L5（分层只向下），
 *      平台差异也只在这一处收敛（04 篇 §4.2 的边界要求）。
 *      **能力位是"能不能"**：后端必须**如实**发布自己做不到的能力——离屏后端
 *      没有真实窗口 ⇒ **不得**发布 `XG_PLATFORM_CAP_WINDOW_NATIVE`；没有系统
 *      主题 ⇒ **不得**发布 `XG_PLATFORM_CAP_THEME_NATIVE`。
 *
 *      **op 指针可空**：空 = 该后端不提供该能力 ⇒ 调用方按"内核内置实现兜底"
 *      处理（04 篇 §5 第 7 行："缺失时用内核内置主题"）。后端**明确**返回
 *      `XG_UNSUPPORTED` 与"没有这个 op"是**同一种意思**：本平台做不到。
 *      **三个事件注入口是"公共面导出候选"**（负责人 P-1 的实现侧准备工作）：
 *      `XgI_PlatformSetEventSink` / `XgI_PlatformPostRawEvent` /
 *      `XgI_PlatformPumpEvents` 的**声明只在本文件一处**（别处不再声明），
 *      命名统一带 `XgI_` 前缀，参数类型只依赖**公共头**类型
 *      （`XgStatus`/`int32_t`/`void*`；`XgRawEvent` 的字段只有 `uint32_t`/
 *      `int32_t`/`uint64_t`/`XgHandle`，全部来自公共头）⇒ 公共面导出时
 *      只需把 `XgRawEvent` 的定义与这三个签名原样搬进公共头，**实现不必改**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、platform/{display,surface,theme,cursor,clipboard,inputdevice}
 *  导出:   （私有，非公共 ABI 面）XgBackendOps、XgBackendEntry、XgRawEvent、
 *          XgI_RawEventFn、XgI_BackendSelect、XgI_PlatformSetEventSink、
 *          XgI_PlatformPostRawEvent、XgI_PlatformPumpEvents
 *  不变量: 后端能力位各域不重叠；op 指针可空（空 = 不提供该能力）
 *  线程:   immutable（vtable 为编译期常量）；后端实例 ctx-confined
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（L1 离屏后端落地：内部 vtable 按 04 篇 §4.2 补齐
 *                      窗口/主题/光标/剪贴板/设备/事件源，并立原始事件通道）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  **类型迁出**（批次 9b · 议题三）：`XgSurfaceGeometry`
 *                      与像素序宏 `XG_PIXEL_ORDER_*` **迁入公共面**
 *                      （`XGUI/Platform/Surface.h`）⇒ 本文件**删除**原定义、
 *                      改为 include 公共面那一份 ⇒ 避免"同名两份真相"
 *                      （两处漂移时编译期不报错、运行期行为不一致）；**字段布局不变**。
 *============================================================================*/
#ifndef XGUI_PLATFORM_INTERNAL_BACKEND_H
#define XGUI_PLATFORM_INTERNAL_BACKEND_H

#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Platform/Clipboard.h"
#include "XGUI/Platform/Cursor.h"
#include "XGUI/Platform/Display.h"
#include "XGUI/Platform/InputDevice.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Platform/Theme.h"
#include "XGUI/Platform/Window.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 表面像素序（XG_PIXEL_ORDER_*）与表面几何（XgSurfaceGeometry）**已迁入公共面**
 * ⇒ 本文件**不再定义**它们，只 include 公共面那一份
 * （`XGUI/Platform/Surface.h`，本文件已 include）——
 * ★ 理由（批次 9b · 议题三）：公共面若**另写一份**同名同构的定义 ⇒ "同名两份
 *   真相"（两处漂移时**编译期不报错、运行期行为不一致** ⇒ 极难查）⇒
 *   **公共面是唯一定义处**，层内私有头只做 include。
 * ---------------------------------------------------------------------- */

/* ── 平台原始事件（私有；L1 → L5 通道的载体） ──────────────────────────────
 * 平台层**只**产生这类原始事件；把它们翻译成 `XgEvent` 是 L5 的事（04 篇 §4.2：
 * "平台后端不直接产生 XgEvent"）。事件类型值分段递增（与 L5 的 XgEventType 同构：
 * 窗口转发段 0x07xx），只追加不复用。
 * ---------------------------------------------------------------------- */
#define XG_RAW_EVENT_NONE             0u  ///< 无效事件（零值哨兵）
#define XG_RAW_EVENT_WINDOW_RESIZED   1u  ///< 窗口尺寸变化（绘制目标已重建）
#define XG_RAW_EVENT_WINDOW_CLOSE_REQ 2u  ///< 平台请求关闭窗口

/// 平台原始事件（私有）
typedef struct XgRawEvent {
    uint32_t kind;      ///< 事件类型（XG_RAW_EVENT_*）
    XgHandle window;    ///< 关联窗口（可空）
    int32_t  x;         ///< 左（逻辑像素；尺寸类事件为窗口左）
    int32_t  y;         ///< 上（逻辑像素；尺寸类事件为窗口上）
    int32_t  width;     ///< 宽（逻辑像素；尺寸类事件有效）
    int32_t  height;    ///< 高（逻辑像素；尺寸类事件有效）
    uint32_t buttons;   ///< 按钮位（指针类事件用）
    uint32_t keys;      ///< 键码（键盘类事件用）
    uint64_t timeUs;    ///< 时间戳（微秒，单调时钟域）
} XgRawEvent;

/**
 * 原始事件注入口（由 L5 注册）。
 * @param[in] raw  平台原始事件（不可空；**不是** `XgEvent`——翻译是 L5 的职责）。
 * @param[in] user 注册时传入的用户指针。
 * @return XG_OK（已接收）/ 其它错误码（接收方拒绝）。
 * @note 注册入口的线程与调用 `pumpEvents` 的线程相同（ctx-confined）。
 */
typedef XgStatus (*XgI_RawEventFn)(const XgRawEvent* raw, void* user);

/* ── 后端操作表（私有；04 篇 §4.2 的形态，公共面不暴露后端类型） ─────────── */
typedef struct XgBackendOps {
    const char* name;  ///< 后端自述名（如 "offscreen"）
    uint64_t    caps;  ///< 后端能力位（**唯一权威**：注册表条目不再另存一份）

    /* 创建/销毁 */
    XgStatus (*create)(void** backendOut);   ///< 创建后端实例
    void      (*destroy)(void* backend);     ///< 销毁后端实例

    /* 显示器 */
    int32_t  (*displayCount)(void* backend);
    XgStatus (*displayInfo)(void* backend, int32_t index, XgDisplayDesc* out);

    /* 窗口（十个：与公共面十个窗口导出逐一对应） */
    /* ⚠ `handle` 是内核铸造的句柄，后端只当**不透明令牌**存下来——用途只有一个：
       让后端生成的原始事件能带上目标窗口。后端**不铸造、不校验**句柄。 */
    XgStatus (*windowCreate)(void* backend, XgHandle handle, const XgWindowDesc* desc,
                              void** nativeOut);
    XgStatus (*windowDestroy)(void* backend, void* native);
    XgStatus (*windowShow)(void* backend, void* native, uint32_t flags);
    XgStatus (*windowHide)(void* backend, void* native);
    XgStatus (*windowSetTitle)(void* backend, void* native, const char* utf8);
    XgStatus (*windowAskTitle)(void* backend, void* native, char* buf, int32_t cap, int32_t* len);
    XgStatus (*windowSetBounds)(void* backend, void* native, int32_t x, int32_t y,
                                int32_t width, int32_t height);
    XgStatus (*windowAskBounds)(void* backend, void* native, int32_t* x, int32_t* y,
                                int32_t* width, int32_t* height);
    XgStatus (*windowAskState)(void* backend, void* native, uint32_t* state);
    XgStatus (*windowAskNative)(void* backend, void* native, const void** out);

    /* 表面 */
    XgStatus (*surfaceCreate)(void* backend, const XgSurfaceDesc* desc,
                              void** nativeOut, XgSurfaceGeometry* geom);
    XgStatus (*surfaceDestroy)(void* backend, void* native);
    XgStatus (*surfaceResize)(void* backend, void* native, uint32_t width,
                              uint32_t height, XgSurfaceGeometry* geom);
    XgStatus (*surfacePresent)(void* backend, void* native, uint32_t flags);
    XgStatus (*surfaceAskLost)(void* backend, void* native, bool* lost);
    const void* (*surfaceNative)(void* backend, void* native);  ///< borrowed
    /**
     * 取 CPU 可见的像素缓冲（公共面 `XgSurface_AskPixelBuffer` 的实现口）。
     * @param[in]  backend    后端实例。
     * @param[in]  native     平台侧表面对象。
     * @param[out] outPixels  像素缓冲首地址（borrowed；失败时不写）。
     * @param[out] outStride  行跨度（字节；可空；失败时不写）。
     * @return XG_OK / XG_UNSUPPORTED（该表面**没有 CPU 可见像素**：窗口表面 / GPU 后端）。
     * @note ⚠ **这不是"原生句柄"**：像素缓冲不是窗口系统句柄 ⇒ 离屏后端**不**发布
     *       `XG_PLATFORM_CAP_SURFACE_NATIVE`，`XgSurface_AskNativeHandle` 仍如实报
     *       "当前平台不暴露原生句柄"（两者分工不同：像素归本 op，窗口系统句柄归那个）。
     * @note 所有权 **borrowed**：**随尺寸变更失效**（换尺寸 ⇒ 重建缓冲 ⇒ 旧指针悬空）。
     */
    XgStatus (*surfacePixels)(void* backend, void* native, const void** outPixels,
                              uint32_t* outStride);

    /* 主题（五个） */
    XgStatus (*themePalette)(void* backend, XgPalette* out);
    XgStatus (*themeFont)(void* backend, const XgThemeFont* req, XgThemeFont* out);
    XgStatus (*themeIcon)(void* backend, uint32_t iconId, XgThemeIconInfo* out);
    XgStatus (*themePixelMetric)(void* backend, uint32_t metricId, int32_t* out);
    uint64_t (*themeGeneration)(void* backend);

    /* 光标（两个） */
    XgStatus (*cursorCreate)(void* backend, const XgCursorDesc* desc, void** nativeOut);
    XgStatus (*cursorSet)(void* backend, void* native);

    /* 剪贴板（四个） */
    XgStatus (*clipboardSet)(void* backend, uint32_t fmt, const void* data, int32_t bytes);
    XgStatus (*clipboardGet)(void* backend, uint32_t fmt, void* buf, int32_t cap, int32_t* len);
    XgStatus (*clipboardFormats)(void* backend, uint32_t* mask);
    XgStatus (*clipboardClear)(void* backend);

    /* 原始设备（两个） */
    int32_t  (*deviceCount)(void* backend);
    XgStatus (*deviceInfo)(void* backend, int32_t index, XgInputDeviceInfo* out);

    /* 事件源：把平台原始事件送入 L1 → L5 通道（04 篇 §4.2 的唯一接口） */
    XgStatus (*pumpEvents)(void* backend, int32_t timeoutMs, int32_t* handled);
} XgBackendOps;

/* ── 后端描述（注册表条目） ─────────────────────────────────────────────── */
typedef struct XgBackendEntry {
    const char*         name;       ///< 后端名（探测与回退链的键）
    bool                available;  ///< 本批次是否已实现
    const char*         note;       ///< 不可用原因（供诊断文本）
    const XgBackendOps* ops;        ///< 操作表（available 为真时有效）
} XgBackendEntry;

/**
 * 取注册表条目的能力位（**唯一权威** = 操作表自述的那一份）。
 * @param[in] entry 注册表条目（可空）。
 * @return 能力位；条目为空或后端未实现 ⇒ 0。
 * @note ⚠ **能力位只存一份**：早期版本在注册表条目与操作表各存一份，于是"操作表
 *       声明的能力"与"对外发布的能力"可以分叉——改操作表**不会**改变对外行为，
 *       这样的重复字段是**假来源**（实测：能力位虚报变异存活，见交付报告 M1）。
 */
static inline uint64_t XgI_EntryCaps(const XgBackendEntry* entry) {
    if (entry == nullptr || entry->ops == nullptr) {
        return 0u;
    }
    return entry->ops->caps;
}

/* ── 离屏后端操作表（Offscreen*.cpp 提供） ──────────────────────────────── */
const XgBackendOps* XgI_OffscreenOps(void);

/* ── 后端发现链（Registry） ─────────────────────────────────────────────── */

/**
 * 选择后端：显式指定优先，否则走"平台默认探测链 → 回退链"。
 * @param[in]  requestedName 期望的后端名；NULL = 自动选择
 * @param[in]  requiredCaps  宿主硬需求能力位（不满足即判不匹配）
 * @param[out] outEntry      选中的后端条目
 * @param[out] reason        回退原因文本（无回退时为空串）
 * @param[in]  reasonCap     原因缓冲字节数
 * @return XG_OK / XG_PLATFORM_NO_BACKEND（无匹配后端，不做静默降级）
 */
XgStatus XgI_BackendSelect(const char* requestedName, uint64_t requiredCaps,
                            const XgBackendEntry** outEntry,
                            char* reason, int32_t reasonCap);

/* ── 原始事件通道（L1 → L5 的唯一通道） ─────────────────────────────────────
 * ⚠ **本节的三个声明是"公共面导出候选"（P-1）**：声明**集中在此处**，
 *   别处（SurfaceImpl.h / 任何 .cpp）**不得**再声明它们；命名带 `XgI_` 前缀；
 *   参数类型只依赖公共头类型 ⇒ 公共面导出 = 原样搬运签名 + 实现不动。
 * ---------------------------------------------------------------------- */

/**
 * 注册原始事件注入口（由 L5 在初始化时调用）。
 * @param[in] sink 注入口（可空 = 注销）。
 * @param[in] user 用户指针（随注入口回传）。
 * @return XG_OK。
 * @note 注入口收到的是**平台原始事件**，不是 `XgEvent`——翻译与入队是 L5 的职责。
 * @note 未注册注入口时，平台层**不会**自行构造事件（否则就成了"平台层造事件"）。
 */
XgStatus XgI_PlatformSetEventSink(XgI_RawEventFn sink, void* user);

/**
 * 当前是否已注册注入口（**白盒**：后端事件源用它区分"没人接收"与"接收方拒绝"）。
 * @return true = 已有注入口；false = 无人注册。
 * @note 两个情形**必须**能分开：无人接收 ⇒ 事件留在队列里等注入口就位；
 *       接收方拒绝 ⇒ 事件**丢弃并计数**（否则队头毒事件会永久堵住队列）。
 */
bool XgI_PlatformHasEventSink(void);

/**
 * 投递一个平台原始事件（后端在 pump 时调用）。
 * @param[in] raw 原始事件（不可空）。
 * @return XG_OK（已被注入口接收）/ XG_UNSUPPORTED（**无人注册注入口** ⇒ 事件无处可去，
 *         如实报告"能力缺失"，**不**静默丢弃成"已处理"）/ XG_BAD_PARAM。
 * @note 这是"04 篇 §4.2 所说的**等价内部通道**"：L1 不依赖 L5，靠注入口反向接线。
 */
XgStatus XgI_PlatformPostRawEvent(const XgRawEvent* raw);

/**
 * 泵送平台事件（宿主事件循环调用）。
 * @param[in]  timeoutMs 等待上限（毫秒；0 = 不等待）。
 * @param[out] handled    本次实际送达注入口的原始事件数（失败时不写）。
 * @return XG_OK / XG_PLATFORM_NO_BACKEND（平台未初始化）/ XG_BAD_PARAM。
 * @note 后端**不**自己等待到 timeoutMs 之外（04 篇 §4.3 的 Q7：等待由事件循环做）。
 */
XgStatus XgI_PlatformPumpEvents(int32_t timeoutMs, int32_t* handled);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_INTERNAL_BACKEND_H */
