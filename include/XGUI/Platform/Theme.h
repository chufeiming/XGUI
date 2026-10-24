/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Theme.h
 *  模块:   platform（L1 平台抽象） / theme（平台主题）
 *  职责:   平台主题的调色板、字体解析、图标与像素度量查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **主题是"带代次的不可变快照"**：Qt 的 QSS 在主题/样式表变更时**全量清空
 *      缓存**并让所有控件重新匹配选择器（研究篇 §10），在控件多的界面上是一
 *      次可见卡顿。XGUI 给主题加**代次号**（generation），上层比对代次即可
 *      判断"要不要重取调色板/字体/图标"，从而把换肤降为**增量刷新**（04 篇 §9）。
 *
 *      **L1 只给"平台原生"事实，不做控件度量解释**：X11 无原生主题，Wayland 更
 *      没有；20 篇 §2.3 的决策是 X11 后端只取字体与颜色偏好，**控件度量用 XGUI
 *      自己的样式系统**（09 篇）。故本头只暴露数据，不暴露"怎么画"。
 *
 *      **字体解析结果以"家族+样式+字号"表达，不含字体文件**：字体文件的解析与
 *      缓存是 L3 Text 的职责（06 篇）。L1 只回答"平台认为该请求对应哪个字体"，
 *      避免 L1 依赖 L3（依赖只向下，G4 机械强制）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgPalette、XgPaletteRole、XG_PALETTE_ROLE_*、XgThemeFont、XgThemeIcon、
 *          XG_THEME_ICON_*、XgPixelMetric、XG_PIXEL_METRIC_*、XgThemeIconInfo、
 *          XgPlatformTheme、XgPlatform_AskTheme、
 *          XgPlatformTheme_AskPalette/AskFont/AskIcon/AskPixelMetric/
 *          AskGeneration/Refresh
 *  不变量: XgPalette::colors 的下标即 XgPaletteRole 值；角色数恒为 24；
 *          AskGeneration 单调不减
 *  线程:   ctx-confined（主题属平台线程；查询为只读快照）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L1 平台抽象）
 *      2026-10-24  rev2  订正 XgPlatformTheme_AskIcon 的契约描述：标注两段式协议与
 *                    XG_OVERFLOW 为**尚未启用**的设计意图；当前实现恒 XG_UNSUPPORTED
 *                    且不写出参（清偿「头在承诺、实现是空壳」一族缺陷）
 *      2026-10-24  rev3  XG_OVERFLOW 一行补注「**当前实现不可达**」⇒ 契约面不再留
 *                    一条永不触发的分支（独立验收 W-V-C1 的 P2-2）
 *      2026-10-24  rev4  **纯追加** `XgPlatform_AskTheme(XgHandle* out)`：主题句柄的
 *                    **公共取得入口**（此前主题链对宿主"是死的"——`XgPlatformTheme_*`
 *                    六个查询都要先有主题句柄，而公共面**取不到**它；层内早有
 *                    `XgI_ThemeHandle`，只是私有面）⇒ **不改任何既有签名**。
 *============================================================================*/
#ifndef XGUI_PLATFORM_THEME_H
#define XGUI_PLATFORM_THEME_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 调色板角色（值即 ABI，只追加不复用；共 24 个，下标即 colors 下标） ── */
#define XG_PALETTE_ROLE_NONE            0u  ///< 无角色（零值哨兵）
#define XG_PALETTE_ROLE_WINDOW          1u  ///< 窗口背景
#define XG_PALETTE_ROLE_WINDOW_TEXT     2u  ///< 窗口文字
#define XG_PALETTE_ROLE_BASE            3u  ///< 输入框/编辑区背景
#define XG_PALETTE_ROLE_TEXT            4u  ///< 输入框/编辑区文字
#define XG_PALETTE_ROLE_BUTTON          5u  ///< 按钮背景
#define XG_PALETTE_ROLE_BUTTON_TEXT     6u  ///< 按钮文字
#define XG_PALETTE_ROLE_BRIGHT_TEXT     7u  ///< 高亮文字（危险操作）
#define XG_PALETTE_ROLE_LIGHT           8u  ///< 浅色（立体边框亮边）
#define XG_PALETTE_ROLE_MIDLIGHT        9u  ///< 中浅色
#define XG_PALETTE_ROLE_DARK           10u  ///< 深色（立体边框暗边）
#define XG_PALETTE_ROLE_MID            11u  ///< 中间色
#define XG_PALETTE_ROLE_SHADOW         12u  ///< 阴影
#define XG_PALETTE_ROLE_HIGHLIGHT      13u  ///< 选中高亮背景
#define XG_PALETTE_ROLE_HIGHLIGHTED_TEXT 14u ///< 选中高亮文字
#define XG_PALETTE_ROLE_LINK           15u  ///< 超链接
#define XG_PALETTE_ROLE_LINK_VISITED   16u  ///< 已访问超链接
#define XG_PALETTE_ROLE_ALTERNATE_BASE 17u  ///< 交替行背景（表格）
#define XG_PALETTE_ROLE_TOOLTIP_BASE   18u  ///< 提示框背景
#define XG_PALETTE_ROLE_TOOLTIP_TEXT   19u  ///< 提示框文字
#define XG_PALETTE_ROLE_PLACEHOLDER_TEXT 20u ///< 占位文字
#define XG_PALETTE_ROLE_ACCENT         21u  ///< 强调色
#define XG_PALETTE_ROLE_ACCENT_TEXT    22u  ///< 强调色上的文字
#define XG_PALETTE_ROLE_ERROR_TEXT     23u  ///< 错误文字

/// 调色板角色（值即 ABI，只追加不复用；共 24 个）
typedef enum XgPaletteRole {
    XG_ROLE_NONE              = XG_PALETTE_ROLE_NONE,              ///< 无角色
    XG_ROLE_WINDOW            = XG_PALETTE_ROLE_WINDOW,            ///< 窗口背景
    XG_ROLE_WINDOW_TEXT       = XG_PALETTE_ROLE_WINDOW_TEXT,       ///< 窗口文字
    XG_ROLE_BASE              = XG_PALETTE_ROLE_BASE,              ///< 编辑区背景
    XG_ROLE_TEXT              = XG_PALETTE_ROLE_TEXT,              ///< 编辑区文字
    XG_ROLE_BUTTON            = XG_PALETTE_ROLE_BUTTON,            ///< 按钮背景
    XG_ROLE_BUTTON_TEXT       = XG_PALETTE_ROLE_BUTTON_TEXT,       ///< 按钮文字
    XG_ROLE_BRIGHT_TEXT       = XG_PALETTE_ROLE_BRIGHT_TEXT,       ///< 高亮文字
    XG_ROLE_LIGHT             = XG_PALETTE_ROLE_LIGHT,             ///< 浅色
    XG_ROLE_MIDLIGHT          = XG_PALETTE_ROLE_MIDLIGHT,          ///< 中浅色
    XG_ROLE_DARK              = XG_PALETTE_ROLE_DARK,              ///< 深色
    XG_ROLE_MID               = XG_PALETTE_ROLE_MID,               ///< 中间色
    XG_ROLE_SHADOW            = XG_PALETTE_ROLE_SHADOW,            ///< 阴影
    XG_ROLE_HIGHLIGHT         = XG_PALETTE_ROLE_HIGHLIGHT,         ///< 选中高亮背景
    XG_ROLE_HIGHLIGHTED_TEXT  = XG_PALETTE_ROLE_HIGHLIGHTED_TEXT,  ///< 选中高亮文字
    XG_ROLE_LINK              = XG_PALETTE_ROLE_LINK,              ///< 超链接
    XG_ROLE_LINK_VISITED      = XG_PALETTE_ROLE_LINK_VISITED,      ///< 已访问超链接
    XG_ROLE_ALTERNATE_BASE    = XG_PALETTE_ROLE_ALTERNATE_BASE,    ///< 交替行背景
    XG_ROLE_TOOLTIP_BASE      = XG_PALETTE_ROLE_TOOLTIP_BASE,      ///< 提示框背景
    XG_ROLE_TOOLTIP_TEXT      = XG_PALETTE_ROLE_TOOLTIP_TEXT,      ///< 提示框文字
    XG_ROLE_PLACEHOLDER_TEXT  = XG_PALETTE_ROLE_PLACEHOLDER_TEXT,  ///< 占位文字
    XG_ROLE_ACCENT            = XG_PALETTE_ROLE_ACCENT,            ///< 强调色
    XG_ROLE_ACCENT_TEXT       = XG_PALETTE_ROLE_ACCENT_TEXT,       ///< 强调色文字
    XG_ROLE_ERROR_TEXT        = XG_PALETTE_ROLE_ERROR_TEXT         ///< 错误文字
} XgPaletteRole;

/// 调色板快照（不可变；主题变化时产生**新**快照而非原地改）
typedef struct XgPalette {
    uint32_t version;         ///< 调色板版本号（每次内容变化递增）
    uint32_t reserved;        ///< 保留（显式填充，保持 8 字节对齐）
    uint32_t colors[24];      ///< 各角色颜色（ARGB8888）；下标即 XgPaletteRole
} XgPalette;

/* ── 主题图标（值即 ABI，只追加不复用） ───────────────────────────────── */
#define XG_THEME_ICON_NONE        0u  ///< 无图标
#define XG_THEME_ICON_CLOSE       1u  ///< 关闭
#define XG_THEME_ICON_MINIMIZE    2u  ///< 最小化
#define XG_THEME_ICON_MAXIMIZE    3u  ///< 最大化
#define XG_THEME_ICON_RESTORE     4u  ///< 还原
#define XG_THEME_ICON_MENU        5u  ///< 菜单
#define XG_THEME_ICON_CHECK       6u  ///< 勾选
#define XG_THEME_ICON_RADIO       7u  ///< 单选
#define XG_THEME_ICON_ARROW_UP    8u  ///< 向上箭头
#define XG_THEME_ICON_ARROW_DOWN  9u  ///< 向下箭头
#define XG_THEME_ICON_ARROW_LEFT  10u ///< 向左箭头
#define XG_THEME_ICON_ARROW_RIGHT 11u ///< 向右箭头
#define XG_THEME_ICON_FOLDER      12u ///< 文件夹
#define XG_THEME_ICON_FILE        13u ///< 文件
#define XG_THEME_ICON_SAVE        14u ///< 保存
#define XG_THEME_ICON_OPEN        15u ///< 打开
#define XG_THEME_ICON_WARNING     16u ///< 警告
#define XG_THEME_ICON_ERROR       17u ///< 错误
#define XG_THEME_ICON_INFO        18u ///< 信息
#define XG_THEME_ICON_QUESTION    19u ///< 询问

/// 主题图标标识（值即 ABI，只追加不复用）
typedef enum XgThemeIcon {
    XG_ICON_NONE        = XG_THEME_ICON_NONE,        ///< 无图标
    XG_ICON_CLOSE       = XG_THEME_ICON_CLOSE,       ///< 关闭
    XG_ICON_MINIMIZE    = XG_THEME_ICON_MINIMIZE,    ///< 最小化
    XG_ICON_MAXIMIZE    = XG_THEME_ICON_MAXIMIZE,    ///< 最大化
    XG_ICON_RESTORE     = XG_THEME_ICON_RESTORE,     ///< 还原
    XG_ICON_MENU        = XG_THEME_ICON_MENU,        ///< 菜单
    XG_ICON_CHECK       = XG_THEME_ICON_CHECK,       ///< 勾选
    XG_ICON_RADIO       = XG_THEME_ICON_RADIO,       ///< 单选
    XG_ICON_ARROW_UP    = XG_THEME_ICON_ARROW_UP,    ///< 向上箭头
    XG_ICON_ARROW_DOWN  = XG_THEME_ICON_ARROW_DOWN,  ///< 向下箭头
    XG_ICON_ARROW_LEFT  = XG_THEME_ICON_ARROW_LEFT,  ///< 向左箭头
    XG_ICON_ARROW_RIGHT = XG_THEME_ICON_ARROW_RIGHT, ///< 向右箭头
    XG_ICON_FOLDER      = XG_THEME_ICON_FOLDER,      ///< 文件夹
    XG_ICON_FILE        = XG_THEME_ICON_FILE,        ///< 文件
    XG_ICON_SAVE        = XG_THEME_ICON_SAVE,        ///< 保存
    XG_ICON_OPEN        = XG_THEME_ICON_OPEN,        ///< 打开
    XG_ICON_WARNING     = XG_THEME_ICON_WARNING,     ///< 警告
    XG_ICON_ERROR       = XG_THEME_ICON_ERROR,       ///< 错误
    XG_ICON_INFO        = XG_THEME_ICON_INFO,        ///< 信息
    XG_ICON_QUESTION    = XG_THEME_ICON_QUESTION     ///< 询问
} XgThemeIcon;

/* ── 平台像素度量（值即 ABI，只追加不复用） ─────────────────────────────── */
#define XG_PIXEL_METRIC_FRAME_WIDTH        0u  ///< 窗口外框宽度
#define XG_PIXEL_METRIC_TITLE_BAR_HEIGHT   1u  ///< 标题栏高度
#define XG_PIXEL_METRIC_MENU_BAR_HEIGHT    2u  ///< 菜单栏高度
#define XG_PIXEL_METRIC_TOOLBAR_HEIGHT      3u  ///< 工具栏高度
#define XG_PIXEL_METRIC_STATUS_BAR_HEIGHT  4u  ///< 状态栏高度
#define XG_PIXEL_METRIC_SCROLLBAR_WIDTH    5u  ///< 滚动条厚度
#define XG_PIXEL_METRIC_SCROLLBAR_EXTENDED 6u  ///< 滚动条扩展厚度
#define XG_PIXEL_METRIC_RESIZE_GRIP_SIZE   7u  ///< 缩放拖拽区尺寸
#define XG_PIXEL_METRIC_ICON_SIZE          8u  ///< 标准图标尺寸
#define XG_PIXEL_METRIC_CURSOR_WIDTH       9u  ///< 标准光标宽
#define XG_PIXEL_METRIC_CURSOR_HEIGHT     10u  ///< 标准光标高
#define XG_PIXEL_METRIC_TIP_MARGIN        11u  ///< 提示框边距

/// 平台像素度量标识（值即 ABI，只追加不复用）
typedef enum XgPixelMetric {
    XG_METRIC_FRAME_WIDTH        = XG_PIXEL_METRIC_FRAME_WIDTH,        ///< 外框宽
    XG_METRIC_TITLE_BAR_HEIGHT   = XG_PIXEL_METRIC_TITLE_BAR_HEIGHT,   ///< 标题栏高
    XG_METRIC_MENU_BAR_HEIGHT    = XG_PIXEL_METRIC_MENU_BAR_HEIGHT,    ///< 菜单栏高
    XG_METRIC_TOOLBAR_HEIGHT     = XG_PIXEL_METRIC_TOOLBAR_HEIGHT,     ///< 工具栏高
    XG_METRIC_STATUS_BAR_HEIGHT  = XG_PIXEL_METRIC_STATUS_BAR_HEIGHT,  ///< 状态栏高
    XG_METRIC_SCROLLBAR_WIDTH    = XG_PIXEL_METRIC_SCROLLBAR_WIDTH,    ///< 滚动条厚
    XG_METRIC_SCROLLBAR_EXTENDED = XG_PIXEL_METRIC_SCROLLBAR_EXTENDED, ///< 滚动条扩展厚
    XG_METRIC_RESIZE_GRIP_SIZE   = XG_PIXEL_METRIC_RESIZE_GRIP_SIZE,   ///< 缩放拖拽区
    XG_METRIC_ICON_SIZE          = XG_PIXEL_METRIC_ICON_SIZE,          ///< 图标尺寸
    XG_METRIC_CURSOR_WIDTH       = XG_PIXEL_METRIC_CURSOR_WIDTH,       ///< 光标宽
    XG_METRIC_CURSOR_HEIGHT      = XG_PIXEL_METRIC_CURSOR_HEIGHT,      ///< 光标高
    XG_METRIC_TIP_MARGIN         = XG_PIXEL_METRIC_TIP_MARGIN          ///< 提示框边距
} XgPixelMetric;

/// 字体请求/解析结果（版本化：structSize 打头）
/// 语义：L1 只回答"平台认为该请求对应哪个字体"，不含字体文件（那是 L3 的事）
typedef struct XgThemeFont {
    int32_t structSize;   ///< **必须** = sizeof(XgThemeFont)（向前兼容守卫）
    int32_t weight;       ///< 字重（100–900；CSS 数值约定）
    int32_t slant;        ///< 倾斜：0=正体 1=斜体 2=倾斜体
    int32_t pixelSize;    ///< 字号（像素）
    char   family[64];    ///< 家族名（UTF-8，NUL 结尾；请求时为空 = 平台默认）
    char   styleName[64]; ///< 平台给出的样式名（UTF-8，NUL 结尾；结果时有效）
} XgThemeFont;

/// 图标信息（两段式取像用）
typedef struct XgThemeIconInfo {
    int32_t  structSize;  ///< **必须** = sizeof(XgThemeIconInfo)（向前兼容守卫）
    uint32_t width;       ///< 宽（像素）
    uint32_t height;      ///< 高（像素）
    uint32_t bytes;       ///< RGBA8888 字节数（= width × height × 4）
    uint8_t  isMask;      ///< 1 = 平台提供的是 1 位模板（RGBA 的 alpha 通道即模板值）
    uint8_t  _pad[3];     ///< 显式填充（保持 8 字节对齐）
} XgThemeIconInfo;

/// 主题句柄（类型化别名；底层为 XgHandle，误传由运行期类校验拦截）
typedef XgHandle XgPlatformTheme;

/**
 * @brief 取得平台主题句柄。[STABLE]
 * @param[out] out 主题句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM            out 为空。
 * @retval XG_PLATFORM_NO_BACKEND  当前无平台后端（主题无处安放）。
 * @note 取得句柄后用 XgPlatformTheme_AskPalette() 等查询其内容；**本入口只负责
 *       "取句柄"**，内容由那六个查询各自报告（含各自的失败码）。
 * @see XgPlatformTheme_AskPalette()
 */
XgStatus XgPlatform_AskTheme(XgHandle* out);

/**
 * @brief 查询主题调色板快照。[STABLE]
 * @param[in]  theme 主题句柄。
 * @param[out] out   调色板快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM             out 为空。
 * @retval XG_STALE_HANDLE          句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_THEME_UNAVAILABLE 当前平台无原生主题（MILD 级；内核用内置主题）。
 * @note 返回的是**不可变快照**；调用方不得修改其内容。
 * @see XgPlatformTheme_AskGeneration()
 */
XgStatus XgPlatformTheme_AskPalette(XgHandle theme, XgPalette* out);

/**
 * @brief 解析字体请求。[STABLE]
 * @param[in]  theme   主题句柄。
 * @param[in]  request 字体请求（family 可空 = 平台默认；失败时不写）。
 * @param[out] out     解析结果（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM             request 或 out 为空，或 structSize 不匹配。
 * @retval XG_STALE_HANDLE          句柄悬空（世代号不匹配）。
 * @retval XG_PLATFORM_THEME_UNAVAILABLE 当前平台无字体偏好（MILD 级）。
 * @note 只解析"家族+样式+字号"；字体文件与字形由 L3 Text 负责。
 * @see XgPlatformTheme_AskPalette()
 */
XgStatus XgPlatformTheme_AskFont(XgHandle theme, const XgThemeFont* request, XgThemeFont* out);

/**
 * @brief 取主题图标的像素数据（两段式）。[STABLE]
 * @param[in]  theme  主题句柄。
 * @param[in]  iconId 图标标识（XgThemeIcon 之一）。
 * @param[out] info   图标信息（失败时不写）。
 * @param[out] rgba   RGBA8888 像素缓冲（可空，仅用于两段式查询）。
 * @param[in]  cap    缓冲字节数。
 * @param[out] written 实际写入字节数（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    info 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_UNSUPPORTED  当前主题不含图标位图（MILD 级缺失：调用方应走图标主题回退）。
 * @retval XG_OVERFLOW     缓冲不足；*written 已写入**需求字节数**（E1 容量档）。
 *                          ⚠ **当前实现不可达**（恒 XG_UNSUPPORTED，见下条 @note）；
 *                          待图标位图来源接入后方才生效。
 * @note 两段式（**设计意图，尚未启用**）：先传 rgba=NULL/cap=0 取需求字节数，再传足量
 *       缓冲取像素。**当前实现恒返回 XG_UNSUPPORTED** ⇒ 不产出像素、也不产生
 *       XG_OVERFLOW（故 *written 不会被写）；待图标位图来源接入后按两段式兑现。
 * @warning 像素缓冲由调用方提供；内核不持有副本。
 */
XgStatus XgPlatformTheme_AskIcon(XgHandle theme, uint32_t iconId,
                         XgThemeIconInfo* info, void* rgba, int32_t cap, int32_t* written);

/**
 * @brief 查询平台像素度量。[STABLE]
 * @param[in]  theme  主题句柄。
 * @param[in]  metric 度量标识（XgPixelMetric 之一）。
 * @param[out] out    度量值（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM             out 为空。
 * @retval XG_STALE_HANDLE          句柄悬空（世代号不匹配）。
 * @retval XG_UNSUPPORTED           该度量当前平台不提供（MILD 级；调用方用自有值）。
 * @note X11/Wayland 无原生控件度量，通常返回 XG_UNSUPPORTED（20 篇 §2.3）。
 */
XgStatus XgPlatformTheme_AskPixelMetric(XgHandle theme, uint32_t metric, int32_t* out);

/**
 * @brief 查询主题代次。[STABLE]
 * @param[in]  theme 主题句柄。
 * @param[out] gen   代次号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 主题内容不变时代次恒定；变化时递增。上层据此做**增量**刷新而非全量重绘。
 * @see XgPlatformTheme_Refresh()
 */
XgStatus XgPlatformTheme_AskGeneration(XgHandle theme, uint64_t* gen);

/**
 * @brief 强制重新读取平台主题并递增代次。[STABLE]
 * @param[in] theme 主题句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 用于"平台不能自动通知主题变化"的场景（X11/Wayland）；宿主显式调用。
 * @warning 单帧内多次调用应合并到下一次布局前，避免重绘风暴（04 篇 §9.4）。
 */
XgStatus XgPlatformTheme_Refresh(XgHandle theme);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_THEME_H */
