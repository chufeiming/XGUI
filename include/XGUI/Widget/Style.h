/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Style.h
 *  模块:   widget（L7 控件与样式） / style（样式表、属性模型与编译）
 *  职责:   样式属性枚举、样式值表示、样式表解析与控件属性表编译
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **样式是编译化的，不是运行时匹配的**（09 篇 §5.4，ADR-4）：选择器在
 *      **绑定期**求值一次，编译为该控件的**扁平属性表**；绘制期只做 O(1)
 *      查表，**零选择器匹配**。这消除了 QSS 最大的性能陷阱——Qt 的
 *      `QStyleSheet::repolish` 在样式变更时**全量清空**缓存并让所有控件
 *      重新匹配选择器（研究篇 §6）。本引擎在变更期用**指纹比对**只重编译
 *      受影响的控件。
 *
 *      **样式值用定长 tagged 联合体**（09 篇 §12 Q8）：必须是**定长**且
 *      **可安全比较**的——因为增量失效的正确性论证依赖"属性表 Diff"能比较
 *      值，而不能比较指针。若用指针 + 生命周期，指针比较会给出错误的
 *      "未变化"结论，静默漏掉失效。
 *
 *      **继承在编译期摊平**（09 篇 §5.3）：可继承属性（color/font/text-align…）
 *      在绑定期沿祖先链累积并**烘焙进控件的属性表**，运行时查表零继承开销。
 *      代价是父样式变更须向下传播失效——已建模为第三类失效源。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem（仅允许向下依赖）
 *  导出:   XgStylePropId、XgStyleValueType、XgLengthUnit、XgStyleColor、
 *          XgStyleValue、XgStyleEntry、XgStyleTable、XgStyleStats、XgStyle_*、
 *          XgStyleSheet_*
 *  不变量: 属性表条目按 prop 升序且无重复；值类型与 prop 类别匹配
 *          （几何类属性只出现在 LENGTH/NUMBER）；XgStyleValue 可按字节比较
 *  线程:   immutable（纯类型与查询）；样式表对象 thread-affine
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *      2026-10-21  rev3  追加 XG_STYLE_PROP_ROW_HEIGHT_PX（**像素**行高），
 *                       属性总数 19 ⇒ 20。
 *                       ⚠ 与 XG_STYLE_PROP_LINE_HEIGHT（**倍数**语义）**并存**：
 *                       改既有属性的语义即 ABI 破坏 ⇒ 只能另加一个。
 *                       ⚠ 追加前先确认了属性表的写入侧（**逐字段写**，不做整结构体
 *                       赋值）与读取侧（**版本守卫 + 元素上界**）⇒ 步长变化不会
 *                       越界写 / 越界读。
 *============================================================================*/
#ifndef XGUI_WIDGET_STYLE_H
#define XGUI_WIDGET_STYLE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 长度单位（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgLengthUnit {
    XG_UNIT_PX = 0,  ///< 设备像素
    XG_UNIT_DP = 1,  ///< 密度无关像素（默认；等价于 widget 单位）
    XG_UNIT_SP = 2   ///< 缩放无关像素（随用户字体缩放）
} XgLengthUnit;

/// 样式属性标识（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgStylePropId {
    XG_STYLE_PROP_NONE            = 0,  ///< 零值哨兵
    XG_STYLE_PROP_COLOR           = 1,  ///< 可继承
    XG_STYLE_PROP_BACKGROUND      = 2,  ///< 不可继承
    XG_STYLE_PROP_BACKGROUND_COLOR= 3,  ///< 不可继承
    XG_STYLE_PROP_BORDER          = 4,  ///< 不可继承
    XG_STYLE_PROP_BORDER_RADIUS   = 5,  ///< 不可继承
    XG_STYLE_PROP_PADDING         = 6,  ///< 几何类
    XG_STYLE_PROP_MARGIN          = 7,  ///< 几何类
    XG_STYLE_PROP_WIDTH           = 8,  ///< 几何类
    XG_STYLE_PROP_HEIGHT          = 9,  ///< 几何类
    XG_STYLE_PROP_MIN_WIDTH       = 10, ///< 几何类
    XG_STYLE_PROP_MAX_WIDTH       = 11, ///< 几何类
    XG_STYLE_PROP_FONT            = 12, ///< 可继承
    XG_STYLE_PROP_FONT_SIZE       = 13, ///< 可继承
    XG_STYLE_PROP_LINE_HEIGHT     = 14, ///< 可继承
    XG_STYLE_PROP_TEXT_ALIGN      = 15, ///< 可继承
    XG_STYLE_PROP_OPACITY         = 16, ///< 不可继承
    XG_STYLE_PROP_TRANSFORM       = 17, ///< 不可继承
    XG_STYLE_PROP_CARET_COLOR     = 18, ///< 可继承
    XG_STYLE_PROP_ROW_HEIGHT_PX   = 19, ///< 行高（**像素**；与 LINE_HEIGHT 的**倍数**语义并存）
    XG_STYLE_PROP_COUNT           = 20  ///< 属性总数（**不是**合法属性 id）
} XgStylePropId;

/// 样式值类型（tagged union 的判别值）[STABLE]
typedef enum XgStyleValueType {
    XG_STYLE_VALUE_NONE   = 0,  ///< 无值（零值哨兵）
    XG_STYLE_VALUE_COLOR  = 1,  ///< 颜色
    XG_STYLE_VALUE_LENGTH = 2,  ///< 长度（带单位）
    XG_STYLE_VALUE_FONT   = 3,  ///< 字体（族名 + 字号）
    XG_STYLE_VALUE_ENUM   = 4,  ///< 枚举（关键字）
    XG_STYLE_VALUE_NUMBER = 5   ///< 无单位数值
} XgStyleValueType;

/// 样式颜色（RGBA，各分量 0..1）[STABLE]
typedef struct XgStyleColor {
    float r;  ///< 红
    float g;  ///< 绿
    float b;  ///< 蓝
    float a;  ///< 透明度
} XgStyleColor;

/// 样式值（定长 tagged 联合体；可按字节比较）[STABLE]
typedef struct XgStyleValue {
    XgStyleValueType type;   ///< 值类型（tag）
    XgStyleColor     color;  ///< type == COLOR 时有效
    float            length; ///< type == LENGTH 时为数值；type == NUMBER 时为数值
    float            fontSize;///< type == FONT 时有效
    int32_t          enumValue;///< type == ENUM 时有效
    char             fontFamily[32]; ///< type == FONT 时有效（NUL 结尾）
} XgStyleValue;

/// 编译后的属性表条目 [STABLE]
typedef struct XgStyleEntry {
    XgStylePropId prop;   ///< 属性标识
    XgStyleValue  value;  ///< 属性值
} XgStyleEntry;

/// 编译后的控件属性表（借用视图；由样式系统持有）[STABLE]
typedef struct XgStyleTable {
    int32_t              structSize; ///< 结构大小（向前兼容守卫）
    int32_t              count;     ///< 条目数
    const XgStyleEntry*  entries;   ///< 条目数组（借用；按 prop 升序）
} XgStyleTable;

/// 样式统计（可观测性）[STABLE]
typedef struct XgStyleStats {
    int64_t compileCount;    ///< 累计编译次数
    int64_t recompileCount;  ///< 累计重编译次数（样式变更触发）
    int64_t skippedCount;    ///< 累计因指纹一致而跳过的重编译次数
    int64_t lookupCount;     ///< 累计绘制期查表次数
    int64_t invalidGeomCount;///< 累计几何类失效次数
    int64_t invalidVisualCount;///< 累计外观类失效次数
} XgStyleStats;

/**
 * @brief 解析样式表文本。[STABLE]
 * @param[in]  arena 作用域分配器（样式表文本的解析产物在作用域内有效）。
 * @param[in]  text  样式表文本（UTF-8）。
 * @param[in]  bytes 文本字节数。
 * @param[out] out   样式表句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   out 为空或 text 为空。
 * @retval XG_OOM         内存不足或超出 Arena 配额。
 * @retval XG_WIDGET_STYLE_INVALID 语法非法或选择器/属性/值非法。
 * @retval XG_RANGE       超出限额（深度 64 / 规则 1e5 / 字节 16 MiB）。
 * @note **无递归**（显式栈）；超限**前置拒绝**——限额检查在任何按输入值
 *       决定的分配之前（12 篇 §2.2）。
 * @note 失败的解析**不留下半成品**（拒绝而非截断，12 篇 §3）。
 * @see XgStyleSheet_LoadApp()
 */
XgStatus XgStyleSheet_Parse(XgArena* arena, const char* text, int32_t bytes,
                             XgStyleSheet* out);

/**
 * @brief 载入应用层样式表（优先级 100，最高）。[STABLE]
 * @param[in]  arena 作用域分配器。
 * @param[in]  text  样式表文本（UTF-8）。
 * @param[in]  bytes 文本字节数。
 * @param[out] out   样式表句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   out 为空或 text 为空。
 * @retval XG_OOM         内存不足或超出 Arena 配额。
 * @retval XG_WIDGET_STYLE_INVALID 语法非法。
 * @retval XG_RANGE       超出限额。
 * @note 优先级链：应用(100) > 用户(90) > 主题(80) > 控件默认(0)。
 * @see XgStyleSheet_Parse()
 */
XgStatus XgStyleSheet_LoadApp(XgArena* arena, const char* text, int32_t bytes,
                              XgStyleSheet* out);

/**
 * @brief 载入用户层样式表（优先级 90）。[STABLE]
 * @param[in]  arena 作用域分配器。
 * @param[in]  text  样式表文本（UTF-8）。
 * @param[in]  bytes 文本字节数。
 * @param[out] out   样式表句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   out 为空或 text 为空。
 * @retval XG_OOM         内存不足或超出 Arena 配额。
 * @retval XG_WIDGET_STYLE_INVALID 语法非法。
 * @retval XG_RANGE       超出限额。
 * @note 内核**不读文件**——用户样式表由宿主（L9）读取后传入（12 篇 §7）。
 * @see XgStyleSheet_LoadApp()
 */
XgStatus XgStyleSheet_LoadUser(XgArena* arena, const char* text, int32_t bytes,
                               XgStyleSheet* out);

/**
 * @brief 为控件编译扁平属性表（绑定期解析）。[STABLE]
 * @param[in]  sheet  样式表句柄。
 * @param[in]  widget 控件句柄。
 * @param[out] out    编译产物（借用视图；生命周期由样式系统管理）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   sheet/widget 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 成本 O(规则数)，**一次性**；绘制期不再匹配选择器。
 * @note 可继承属性已沿祖先链烘焙进结果（09 篇 §5.3）。
 * @see XgStyleTable_Get()
 */
XgStatus XgStyleSheet_Compile(XgStyleSheet sheet, XgHandle widget, XgStyleTable* out);

/**
 * @brief 从属性表取属性值（绘制期 O(1) 查表）。[STABLE]
 * @param[in]  t    属性表（借用视图）。
 * @param[in]  prop 属性标识。
 * @param[out] out  属性值（属性不存在时**不写**并返回 XG_NOT_FOUND）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM t 为空。
 * @retval XG_NOT_FOUND 属性表中无此属性。
 * @note 纯查询，无分配；这是 QSS 与 GTK4 都缺的能力（GTK4 的
 *       `GtkStyleContext` 4.10 起弃用后没有公开的运行时样式查询口）。
 * @see XgStyleSheet_Compile()
 */
XgStatus XgStyleTable_Get(const XgStyleTable* t, XgStylePropId prop, XgStyleValue* out);

/**
 * @brief 取样式统计信息。[STABLE]
 * @param[out] out 统计快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 纯查询，无副作用；"skippedCount / recompileCount" 是增量失效收益的直接度量。
 * @see XgStyleStats
 */
XgStatus XgStyle_AskStats(XgStyleStats* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_STYLE_H */
