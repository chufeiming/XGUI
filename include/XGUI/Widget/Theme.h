/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Theme.h
 *  模块:   widget（L7 控件与样式） / theme（主题模式、主题变量与主题包）
 *  职责:   亮/暗/高对比主题模式、主题变量绑定与平台主题同步
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **高对比是一等公民模式，不是"另一套皮肤"**（09 篇 §6.1）：高对比是
 *      **可访问性需求**（视障用户的刚需），把它做成内核模式意味着切换时
 *      保证对比度达 WCAG AA、与 a11y 树联动（焦点环必须可见），且
 *      **应用不能覆盖它**（见 §6.3 的来源优先级）。GTK4 没有"高对比"这一等
 *      公民模式——高对比在 GTK4 里是主题作者自己写的另一套 CSS。
 *
 *      **L1 只提供原生事实，L7 负责语义解释**（09 篇 §6.2）：L1 的
 *      `XgPlatformTheme_AskPalette` / `AskFont` / `AskIcon` / `AskPixelMetric` /
 *      `AskGeneration` 给出平台快照与代次（04 篇 §9）；**"当前该用亮还是暗"
 *      是 L7 的判断**。本头只消费，不重新定义平台探测接口。
 *
 *      **主题变量是间接层**（09 篇 §5.6）：样式表写 `@accent` 而不是
 *      `#3584e4`。变量**在编译期展开**为具体值，并记录"该值来自变量
 *      `@accent`"——于是变量改值时，只需重编译**引用了该变量**的规则，
 *      而不是整个样式表。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、widget/style（仅允许向下依赖）
 *  导出:   XgThemeMode、XgTheme、XgThemeVar、XgTheme_*
 *  不变量: 同一变量名在同一主题内只有一个绑定；变量引用在编译期已展开
 *  线程:   thread-affine（主题对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *      2026-10-21  rev2  追加 XgTheme_SetVariableOverwrite 与
 *                       XgTheme_UnsetVariable（变量改值/删除；
 *                       SetVariable 同名报 ALREADY_EXISTS ⇒ 用户变量不可改值）
 *============================================================================*/
#ifndef XGUI_WIDGET_THEME_H
#define XGUI_WIDGET_THEME_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Style.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 主题模式（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgThemeMode {
    XG_THEME_MODE_SYSTEM        = 0,  ///< 跟随系统（默认）
    XG_THEME_MODE_LIGHT         = 1,  ///< 强制亮色
    XG_THEME_MODE_DARK          = 2,  ///< 强制暗色
    XG_THEME_MODE_HIGH_CONTRAST = 3   ///< 强制高对比
} XgThemeMode;

/// 主题句柄（L7 侧主题定义）[STABLE]
typedef XgHandle XgTheme;

/// 主题变量标识（编译期展开用；同一变量在主题内唯一）[STABLE]
typedef XgHandle XgThemeVar;

/**
 * @brief 创建主题对象。[STABLE]
 * @param[out] out 新建主题句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       内存不足或超出 Arena 配额。
 * @note 新建主题的模式为 XG_THEME_MODE_SYSTEM，未绑定任何样式表。
 * @see XgTheme_SetMode()
 */
XgStatus XgTheme_Create(XgTheme* out);

/**
 * @brief 设置主题模式。[STABLE]
 * @param[in] theme 主题句柄。
 * @param[in] mode  主题模式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   theme 无效或 mode 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 切换模式会触发主题包重载、变量重绑定与样式增量重编译。
 * @see XgTheme_AskMode()
 */
XgStatus XgTheme_SetMode(XgTheme theme, XgThemeMode mode);

/**
 * @brief 查询主题模式。[STABLE]
 * @param[in]  theme 主题句柄。
 * @param[out] out   主题模式（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   theme 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgTheme_SetMode()
 */
XgStatus XgTheme_AskMode(XgTheme theme, XgThemeMode* out);

/**
 * @brief 从平台主题同步一次快照并按模式解释为语义值。[STABLE]
 * @param[in]  theme         主题句柄。
 * @param[in]  platformTheme L1 平台主题句柄（04 篇的 XgTheme）。
 * @param[out] outGeneration 本次采用的平台主题代次（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   theme 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_UNSUPPORTED 当前平台无平台主题能力（退回内置主题）。
 * @note **语义解释在 L7**：L1 只给原生事实（调色板/字体/图标/度量/代次），
 *       "该用亮还是暗"由本层判定。
 * @note 模式为 SYSTEM 时采用平台解释结果；应用显式设了 LIGHT/DARK 时
 *       **不自动切换**，但仍记录平台模式。
 * @see XgTheme_SetMode()
 */
XgStatus XgTheme_SyncPlatform(XgTheme theme, XgHandle platformTheme, uint64_t* outGeneration);

/**
 * @brief 绑定主题变量。[STABLE]
 * @param[in] theme  主题句柄。
 * @param[in] name   变量名（UTF-8；NUL 结尾；不含 '@' 前缀）。
 * @param[in] expr   变量值表达式（UTF-8；NUL 结尾；可以是字面量或 `@其他变量`）。
 * @param[in] unit   长度类表达式的单位。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   theme 无效或 name/expr 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_ALREADY_EXISTS 该变量名已绑定。
 * @note 变量引用**在样式编译期展开**；变量改值只重编译引用它的规则。
 * @see XgTheme_AskVariable()
 */
XgStatus XgTheme_SetVariable(XgTheme theme, const char* name, const char* expr, XgLengthUnit unit);

/**
 * @brief **覆盖式**设置主题变量（同名时替换旧值）。[STABLE]
 * @param[in] theme 主题句柄。
 * @param[in] name  变量名（UTF-8；NUL 结尾；不含 '@' 前缀）。
 * @param[in] expr  变量值表达式（UTF-8；NUL 结尾；可以是字面量或 `@其他变量`）。
 * @param[in] unit  长度类表达式的单位。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   theme 无效或 name/expr 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 与 `XgTheme_SetVariable` 的区别：后者**同名即报 `XG_ALREADY_EXISTS`**
 *       （不静默改写既有绑定），本接口**显式覆盖** ⇒ 供"用户改设置"这类
 *       反复写同一变量的场景使用（§5.6「变量改值只重编译引用它的规则」）。
 * @see XgTheme_UnsetVariable()
 */
XgStatus XgTheme_SetVariableOverwrite(XgTheme theme, const char* name, const char* expr,
                                      XgLengthUnit unit);

/**
 * @brief 删除一个主题变量。[STABLE]
 * @param[in] theme 主题句柄。
 * @param[in] name  变量名（UTF-8；NUL 结尾；不含 '@' 前缀）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   theme 无效或 name 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   该变量未绑定。
 * @note 删除后引用它的规则会**回落到内置默认值**（不是变成"未定义"）。
 * @see XgTheme_SetVariableOverwrite()
 */
XgStatus XgTheme_UnsetVariable(XgTheme theme, const char* name);

/**
 * @brief 查询主题变量的当前值。[STABLE]
 * @param[in]  theme 主题句柄。
 * @param[in]  name  变量名（UTF-8；NUL 结尾；不含 '@' 前缀）。
 * @param[out] out   变量值（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   theme 无效或 name/out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   该变量未绑定。
 * @see XgTheme_SetVariable()
 */
XgStatus XgTheme_AskVariable(XgTheme theme, const char* name, XgStyleValue* out);

/**
 * @brief 绑定主题样式表（优先级 80）。[STABLE]
 * @param[in] theme 主题句柄。
 * @param[in] sheet 样式表句柄（XG_HANDLE_NULL 表示解绑）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   theme 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 优先级链：应用(100) > 用户(90) > 主题(80) > 控件默认(0)。
 * @see XgStyleSheet_LoadApp()
 */
XgStatus XgTheme_SetStyleSheet(XgTheme theme, XgStyleSheet sheet);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_THEME_H */
