/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Locale.h
 *  模块:   app（L9 应用与扩展） / locale（本地化与区域设置）
 *  职责:   区域设置对象、文本方向、复数规则、格式化与变更通知
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **"当前语言"是进程级状态但必须可查询、可覆盖、可回滚**：区域设置
 *      影响排版（字体回退链）、布局（逻辑方向）、格式化（数字/日期）三处。
 *      一旦允许宿主临时覆盖（如"预览某种语言的排版"），就必须能
 *      查询当前值、清除覆盖、查询代次号——否则"临时预览"会
 *      变成"永久改坏"。
 *      代次号（generation）是变更检测的唯一机制：语言/方向切换会引发
 *      全链路失效（资源 → 布局 → 重排 → 重绘 → 缓存失效）。用计数器
 *      而不是布尔标志，是因为"切回原语言"也必须触发失效（字号/回退链变了）。
 *
 *      **方向覆盖与语言覆盖分离**：语言不决定方向（同一语言可 LTR 也可 RTL，
 *      如阿拉伯语区与阿拉伯语文的排版方向一致，但希伯来语与阿拉伯语不同）；
 *      方向也可被平台主题单独决定。故 `XgLocale_SetDirection` 独立存在。
 *
 *      **格式化不做在核心里**：数字/日期/货币的格式规则是数据（CLDR 类
 *      规则），核心里只保留查询与套用的机制与缓存；具体规则由宿主或
 *      可选组件提供，避免核心层背上完整 ICU。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread
 *  导出:   XgLocale、XG_DIRECTION_*、XgPluralCategory、XgTextStretch、
 *          XgLocaleDesc、XgLocaleChangedFn、
 *          XgLocale_Open/Close/AskCurrent/AskGeneration/SetCurrent/
 *          SetDirection/AskDirection/ClearDirectionOverride/
 *          AskCalendar/AskCaretPolicy/AskTextStretch/AskPluralCategory/
 *          AskMissing/FormatNumber/FormatDateTime/RegisterChangeCallback/
 *          AskInputProfile
 *  不变量: 同一进程内至多一个活动 XgLocale；代次号单调递增且不回绕
 *  线程:   thread-affine（对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L9 应用与扩展）
 *      2026-10-23  rev2  「说明」4→3 段：合并「当前语言可查询可覆盖可回滚」与「代次号是变更检测唯一机制」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *      2026-10-24  rev3  「导出」字段订正：`XgTextDirection` → `XG_DIRECTION_*`
 *                      （本层只提供方向值常量，类型正主在 L3）；删除不存在的
 *                      `AskDesc`（真实出口是 `XgLocale_AskCurrent`）
 *      2026-10-24  rev4  「导出」字段**补列**本头真实提供的 3 个符号
 *                      （`XgTextStretch` / `XgLocaleChangedFn` /
 *                      `XgLocale_AskInputProfile`）——「导出」字段失真有**两个方向**：
 *                      列了没有（rev3 已清）／**有而没列**（本条清）
 *                      ⇒ 并订正三处散文里对本头不可见的 `XgTextDirection` 的引用
 *                      （方向值一律写 `XG_DIRECTION_*`）
 *============================================================================*/
#ifndef XGUI_APP_LOCALE_H
#define XGUI_APP_LOCALE_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 区域设置对象句柄
typedef XgHandle XgLocale;

/// 文本方向（**本层的方向值**，非类型名）
///
/// ⚠ **为什么是常量而不是枚举**：L3 `Text/BiDi.h` 已定义 `XgTextDirection`
///   （排版的**逻辑方向**正主，LTR/RTL 两值）。本层曾**同名**再定义一份
///   （多一个 `AUTO`）⇒ **同时 include 两个头即硬编译错误**
///   （`redeclaration of 'enum XgTextDirection'`，gcc 实测），
///   且 21 篇明写"由 06 篇定义，本篇**只引用不重定义**"——本层破了自己的纪律。
/// ⇒ **裁定**：**方向的类型正主唯一在 L3**；本层只提供**方向值常量**
///   （值域比 L3 多一个 `AUTO`：由内容判定）⇒ 用常量而非枚举，
///   既消除跨层同名，又不必反向依赖 L3 的头。
/// @note 取值：`XG_DIRECTION_LTR` / `XG_DIRECTION_RTL` / `XG_DIRECTION_AUTO`。
/// @see XgLocale_SetDirection()
#define XG_DIRECTION_LTR  0  ///< 从左到右
#define XG_DIRECTION_RTL  1  ///< 从右到左
#define XG_DIRECTION_AUTO 2  ///< 由内容判定（按首强字符）

/// 复数类别（对齐 CLDR 复数规则的关键类别）[STABLE]
typedef enum XgPluralCategory {
    XG_PLURAL_ZERO      = 0,  ///< 零
    XG_PLURAL_ONE       = 1,  ///< 一
    XG_PLURAL_TWO       = 2,  ///< 二
    XG_PLURAL_FEW       = 3,  ///< 少
    XG_PLURAL_MANY      = 4,  ///< 多
    XG_PLURAL_OTHER     = 5   ///< 其余（**必须**提供）
} XgPluralCategory;

/// 文本伸缩策略（尺寸本地化：文案长度差异的吸收）[STABLE]
typedef enum XgTextStretch {
    XG_STRETCH_NONE     = 0,  ///< 不伸缩（默认）
    XG_STRETCH_EXPAND   = 1,  ///< 仅伸展
    XG_STRETCH_CONDENSE = 2,  ///< 仅压缩
    XG_STRETCH_AUTO     = 3   ///< 由内核按可用空间自动选择
} XgTextStretch;

/// 区域设置描述 [STABLE]
typedef struct XgLocaleDesc {
    int32_t structSize;      ///< **必须** = sizeof(XgLocaleDesc)
    const char* language;    ///< BCP 47 语言标签（如 "zh-Hans-CN"），UTF-8
    const char* region;      ///< ISO 3166 区域码（如 "CN"），可空
    const char* script;      ///< ISO 15924 文字名（如 "Hans"），可空
    int32_t direction;       ///< 初始方向（XG_DIRECTION_* 值，见本头 LTR/RTL/AUTO）；-1 = 由语言推断
    int32_t reserved;        ///< 保留字段（必须为 0）
} XgLocaleDesc;

/// 区域设置变更回调（宿主注册）[STABLE]
typedef void (*XgLocaleChangedFn)(XgLocale locale, uint64_t generation, void* user);

/**
 * @brief 打开区域设置对象。[STABLE]
 * @param[in] desc 区域描述；NULL 表示采用系统当前设置。
 * @param[out] out  新建的区域设置句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空，或 desc 的 structSize 不匹配。
 * @retval XG_ALREADY_EXISTS 已有活动区域设置对象。
 * @retval XG_OOM       分配失败。
 * @note 同一进程内至多一个活动区域设置；切换语言用 `XgLocale_SetCurrent`。
 * @see XgLocale_Close()
 */
XgStatus XgLocale_Open(const XgLocaleDesc* desc, XgLocale* out);

/**
 * @brief 关闭区域设置对象。[STABLE]
 * @param[in] locale 区域设置句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgLocale_Close(XgLocale locale);

/**
 * @brief 取当前生效的区域描述。[STABLE]
 * @param[in]  locale 区域设置句柄。
 * @param[out] out    描述输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 字符串指针为**借用视图**，随下一次切换而失效。
 */
XgStatus XgLocale_AskCurrent(XgLocale locale, XgLocaleDesc* out);

/**
 * @brief 切换当前语言。[STABLE]
 * @param[in] locale  区域设置句柄。
 * @param[in] language BCP 47 语言标签（UTF-8）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    language 为空或格式非法。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 切换是**原子**的：不允许出现"一半中文一半英文"的中间态；
 *       内部先解析新规则集，成功后才一次性换入并递增代次号。
 * @see XgLocale_AskGeneration()
 */
XgStatus XgLocale_SetCurrent(XgLocale locale, const char* language);

/**
 * @brief 取当前变更代次号。[STABLE]
 * @param[in]  locale     区域设置句柄。
 * @param[out] generation 代次号输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    generation 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 任何引起排版变化的状态改变（语言、方向、字体回退链）都递增代次号。
 *       缓存以代次号为键的一部分。
 */
XgStatus XgLocale_AskGeneration(XgLocale locale, uint64_t* generation);

/**
 * @brief 覆盖文本方向。[STABLE]
 * @param[in] locale    区域设置句柄。
 * @param[in] direction 方向（XG_DIRECTION_* 值）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    direction 取值非法。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 覆盖**优先于**语言推断；用于宿主临时预览。
 * @see XgLocale_ClearDirectionOverride()
 */
XgStatus XgLocale_SetDirection(XgLocale locale, int32_t direction);

/**
 * @brief 取生效的文本方向。[STABLE]
 * @param[in]  locale    区域设置句柄。
 * @param[out] direction 方向输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    direction 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 优先级：显式覆盖 > 语言推断 > 系统设置。
 */
XgStatus XgLocale_AskDirection(XgLocale locale, int32_t* direction);

/**
 * @brief 清除方向覆盖，恢复按语言推断。[STABLE]
 * @param[in] locale 区域设置句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgLocale_ClearDirectionOverride(XgLocale locale);

/**
 * @brief 查询指定语言的输入特征（键盘布局、默认文本方向等）。[STABLE]
 * @param[in]  locale  区域设置句柄。
 * @param[in]  language 语言标签（UTF-8）。
 * @param[out] out     特征输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空或 language 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_NOT_FOUND    未知语言标签。
 */
XgStatus XgLocale_AskInputProfile(XgLocale locale, const char* language,
                                   XgLocaleDesc* out);

/**
 * @brief 取语言的日历系统。[STABLE]
 * @param[in]  locale  区域设置句柄。
 * @param[in]  language 语言标签（UTF-8）。
 * @param[out] out     日历系统标识（如 "gregorian"），借用视图（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_NOT_FOUND    未知语言标签。
 */
XgStatus XgLocale_AskCalendar(XgLocale locale, const char* language, const char** out);

/**
 * @brief 取语言的插入符（光标）方向策略。[STABLE]
 * @param[in]  locale  区域设置句柄。
 * @param[in]  language 语言标签（UTF-8）。
 * @param[out] out     策略输出（XG_DIRECTION_* 值）（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_NOT_FOUND    未知语言标签。
 * @note **光标前进方向 = 语言方向**（LTR ⇒ 0，RTL ⇒ 1）：RTL 语言的插入符随书写
 *       方向反向移动，是编辑体验的关键细节。
 *       ⚠ 本值**不是**"逻辑方向"，也不是"与逻辑方向相反"——后者按字面推导会恒等于
 *       LTR（语言方向已含该信息），API 将失去意义。
 */
XgStatus XgLocale_AskCaretPolicy(XgLocale locale, const char* language, int32_t* out);

/**
 * @brief 取语言的默认文本伸缩策略。[STABLE]
 * @param[in]  locale  区域设置句柄。
 * @param[in]  language 语言标签（UTF-8）。
 * @param[out] out     策略输出（XgTextStretch 值）（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_NOT_FOUND    未知语言标签。
 */
XgStatus XgLocale_AskTextStretch(XgLocale locale, const char* language, int32_t* out);

/**
 * @brief 取指定数在指定语言下的复数类别。[STABLE]
 * @param[in]  locale   区域设置句柄。
 * @param[in]  language 语言标签（UTF-8）。
 * @param[in]  n        数量。
 * @param[out] out      复数类别输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_NOT_FOUND    未知语言标签或该语言无复数规则。
 * @note 规则集由宿主或可选组件提供；核心只保留查询机制。
 */
XgStatus XgLocale_AskPluralCategory(XgLocale locale, const char* language,
                                     double n, int32_t* out);

/**
 * @brief 查询翻译条目是否存在。[STABLE]
 * @param[in]  locale   区域设置句柄。
 * @param[in]  key      翻译键（UTF-8）。
 * @param[out] found    是否存在（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    found 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 */
XgStatus XgLocale_AskMissing(XgLocale locale, const char* key, bool* found);

/**
 * @brief 按当前区域格式化数字。[STABLE]
 * @param[in]  locale   区域设置句柄。
 * @param[in]  value    数值。
 * @param[in]  style    格式样式标识（如 "decimal" / "percent"）；NULL = 默认。
 * @param[out] buf      输出缓冲（可空）。
 * @param[in]  cap      缓冲字节数。
 * @param[out] len      实际写入长度（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM buf 与 cap 的组合非法（buf 为空但 cap 非 0，或 buf 非空但 cap 为 0）。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_OVERFLOW  缓冲不足（此时 len 写入需求字节数）。
 * @note 两段式：传 cap=0 且 buf=NULL 是**合法**的查询调用（此时 len 写入需求长度，
 *       返回 XG_OK）；除此之外 buf/cap 的其它非法组合返回 XG_BAD_PARAM。
 */
XgStatus XgLocale_FormatNumber(XgLocale locale, double value, const char* style,
                                char* buf, int32_t cap, int32_t* len);

/**
 * @brief 按当前区域格式化日期时间。[STABLE]
 * @param[in]  locale   区域设置句柄。
 * @param[in]  y/m/d/h/s 分解后的时间分量（避免内核依赖具体纪元类型）。
 * @param[in]  style    格式样式标识；NULL = 默认。
 * @param[out] buf      输出缓冲（可空）。
 * @param[in]  cap      缓冲字节数。
 * @param[out] len      实际写入长度（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM buf 与 cap 的组合非法（buf 为空但 cap 非 0，或 buf 非空但 cap 为 0）。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_OVERFLOW  缓冲不足（此时 len 写入需求字节数）。
 */
XgStatus XgLocale_FormatDateTime(XgLocale locale, int32_t y, int32_t m, int32_t d,
                                  int32_t h, int32_t mi, int32_t s, const char* style,
                                  char* buf, int32_t cap, int32_t* len);

/**
 * @brief 注册区域变更回调。[STABLE]
 * @param[in] locale 区域设置句柄。
 * @param[in] fn     回调函数；NULL 表示注销。
 * @param[in] user   透传上下文。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 回调在**发生变更的线程**上被调用（即改动方线程）；回调内不得
 *       再调用会触发区域变更的接口（会递归）。
 */
XgStatus XgLocale_RegisterChangeCallback(XgLocale locale, XgLocaleChangedFn fn, void* user);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_LOCALE_H */
