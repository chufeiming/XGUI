/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PropertyGrid.h
 *  模块:   component（可选高级控件库） / propertygrid（属性表机制）
 *  职责:   属性表机制：分类、动态值、描述、只读与过滤
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Component 层的公共头**：它不进 include/XGUI/ 目录（核心冻结
 *      面不得被可选库撑大）。使用者自行把 `src/` 加入 include 路径，然后
 *      `#include "Component/PropertyGrid/PropertyGrid.h"`。
 *
 *      **只含机制，不含业务语义**（26 篇 §0.1 的推论 1）：属性表不知道"颜色"
 *      "字号"是什么，它只知道"有条目、条目属于某个分类、条目有一个带类型的
 *      值、一段描述、可只读"。属性的业务含义由使用者定义。
 *      不自行实现基础控件（推论 2）：本组件不造输入框、不造表格。它提供
 *      属性模型 + 分类 + 只读裁决 + 过滤这四样机制；"怎么编辑"由宿主决定
 *      （宿主可用 L7 的既有控件，或自绘）。
 *
 *      **所有权三态**：
 *        · `XgPropertyGrid*` 实例：调用方拥有（Create/Destroy 配对）；
 *        · 实例内部的属性池：组件自有（随 Destroy 整体释放）；
 *        · 名称 / 分类 / 描述 / 文本值：组件自有（调用时拷贝进实例）；
 *        · `XgPropertyValue` 里的文本：调用方传入的缓冲不被保留（组件
 *          在写入前拷贝）。
 *      线程亲和：实例绑定创建线程；跨线程访问返回 XG_WRONG_THREAD。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget（仅向下依赖；不引用任何 Internal 私有头）
 *  导出:   XgPropertyGrid、XgPropertyValueType、XgPropertyValue、XgPropertyInfo、
 *          XgPropertyGridCounts、XgPropertyGrid_*
 *  不变量: 属性名全局唯一；分类名全局唯一；属性的值类型与其声明类型一致；
 *          只读属性的值不可被改写；过滤结果只含名称匹配的条目
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/
#ifndef XGUI_COMPONENT_PROPERTYGRID_PROPERTYGRID_H
#define XGUI_COMPONENT_PROPERTYGRID_PROPERTYGRID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 属性名最大长度（含结尾 NUL）。
#define XG_PROPERTY_GRID_NAME_MAX 48

/// 分类名最大长度（含结尾 NUL）。
#define XG_PROPERTY_GRID_CATEGORY_MAX 40

/// 属性描述最大长度（含结尾 NUL）。
#define XG_PROPERTY_GRID_DESCRIPTION_MAX 96

/// 文本值最大长度（含结尾 NUL）。
#define XG_PROPERTY_GRID_TEXT_VALUE_MAX 64

/// 属性表容量上限（超限返回 XG_OVERFLOW，不静默扩容）。
#define XG_PROPERTY_GRID_MAX_CATEGORIES 16
#define XG_PROPERTY_GRID_MAX_PROPERTIES 128

/// 属性值的类型（枚举值只追加不复用）。
typedef enum XgPropertyValueType {
    XG_PROPERTY_VALUE_NONE   = 0,  ///< 未设置
    XG_PROPERTY_VALUE_BOOL   = 1,  ///< 布尔
    XG_PROPERTY_VALUE_INT    = 2,  ///< 64 位整数
    XG_PROPERTY_VALUE_DOUBLE = 3,  ///< 双精度浮点
    XG_PROPERTY_VALUE_TEXT   = 4   ///< 文本
} XgPropertyValueType;

/// 属性值（带类型标签的变体）。
typedef struct XgPropertyValue {
    XgPropertyValueType type;                             ///< 值类型
    bool                boolValue;                        ///< 布尔值（type == BOOL 时有效）
    int64_t             intValue;                         ///< 整数值（type == INT 时有效）
    double              doubleValue;                      ///< 浮点值（type == DOUBLE 时有效）
    char                textValue[XG_PROPERTY_GRID_TEXT_VALUE_MAX]; ///< 文本值
} XgPropertyValue;

/// 属性条目（名字 + 分类 + 描述 + 只读 + 值）。
typedef struct XgPropertyInfo {
    char             name[XG_PROPERTY_GRID_NAME_MAX];               ///< 属性名
    char             category[XG_PROPERTY_GRID_CATEGORY_MAX];       ///< 所属分类名
    char             description[XG_PROPERTY_GRID_DESCRIPTION_MAX]; ///< 属性描述
    bool             readOnly;                                     ///< 是否只读
    XgPropertyValue value;                                        ///< 当前值
} XgPropertyInfo;

/// 属性表规模计数。
typedef struct XgPropertyGridCounts {
    int32_t categoryCount;  ///< 分类数
    int32_t propertyCount;  ///< 属性数
} XgPropertyGridCounts;

/// 属性表实例（不透明类型）。
typedef struct XgPropertyGrid XgPropertyGrid;

/**
 * @brief 创建一个属性表实例。[STABLE]
 * @param[out] out 新建实例（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       内存不足。
 * @see XgPropertyGrid_Destroy()
 */
XgStatus XgPropertyGrid_Create(XgPropertyGrid** out);

/**
 * @brief 销毁属性表实例。[STABLE]
 * @param[in] grid 目标实例；NULL 时无操作。
 * @note 幂等：重复销毁安全。
 * @see XgPropertyGrid_Create()
 */
void XgPropertyGrid_Destroy(XgPropertyGrid* grid);

/**
 * @brief 新增一个分类。[STABLE]
 * @param[in] grid      属性表实例。
 * @param[in] category  分类名（不可空、不可重复；属性以它归类）。
 * @param[in] label     分类显示名（可空 ⇒ 取 category）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      grid 或 category 为空。
 * @retval XG_ALREADY_EXISTS 同名分类已存在（**分类数不变**）。
 * @retval XG_OVERFLOW      分类数超上限（**分类数不变**）。
 * @retval XG_RANGE          显示名超出长度上限。
 * @see XgPropertyGrid_AddProperty()
 */
XgStatus XgPropertyGrid_AddCategory(XgPropertyGrid* grid, const char* category,
                                     const char* label);

/**
 * @brief 在指定分类下新增一个属性。[STABLE]
 * @param[in] grid        属性表实例。
 * @param[in] category    所属分类名（必须已存在）。
 * @param[in] name        属性名（不可空、全局唯一）。
 * @param[in] description 属性描述（可空）。
 * @param[in] type        值的类型（决定后续 SetValue 的类型约束）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      grid / category / name 为空，或类型非法。
 * @retval XG_NOT_FOUND      分类不存在（**属性数不变**）。
 * @retval XG_ALREADY_EXISTS 同名属性已存在（**属性数不变**）。
 * @retval XG_OVERFLOW      属性数超上限（**属性数不变**）。
 * @retval XG_RANGE          描述超出长度上限。
 * @see XgPropertyGrid_SetValue()
 */
XgStatus XgPropertyGrid_AddProperty(XgPropertyGrid* grid, const char* category,
                                     const char* name, const char* description,
                                     XgPropertyValueType type);

/**
 * @brief 写入属性值。[STABLE]
 * @param[in] grid  属性表实例。
 * @param[in] name  属性名。
 * @param[in] value 新值（不可空；类型须与属性声明类型一致）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid / name / value 为空。
 * @retval XG_NOT_FOUND 属性不存在（**值不变**）。
 * @retval XG_READONLY 属性只读（**值不变**）。
 * @retval XG_BAD_PARAM 值类型与声明类型不符（**值不变**）。
 * @see XgPropertyGrid_AskValue()
 */
XgStatus XgPropertyGrid_SetValue(XgPropertyGrid* grid, const char* name,
                                   const XgPropertyValue* value);

/**
 * @brief 查询属性值。[STABLE]
 * @param[in]  grid  属性表实例。
 * @param[in]  name  属性名。
 * @param[out] out   值输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid / name / out 为空。
 * @retval XG_NOT_FOUND 属性不存在。
 * @see XgPropertyGrid_SetValue()
 */
XgStatus XgPropertyGrid_AskValue(XgPropertyGrid* grid, const char* name,
                                  XgPropertyValue* out);

/**
 * @brief 查询属性条目（名字 + 分类 + 描述 + 只读 + 值）。[STABLE]
 * @param[in]  grid  属性表实例。
 * @param[in]  name  属性名。
 * @param[out] out   条目输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid / name / out 为空。
 * @retval XG_NOT_FOUND 属性不存在。
 * @see XgPropertyGrid_AddProperty()
 */
XgStatus XgPropertyGrid_AskProperty(XgPropertyGrid* grid, const char* name,
                                     XgPropertyInfo* out);

/**
 * @brief 设置属性的只读标志。[STABLE]
 * @param[in] grid     属性表实例。
 * @param[in] name     属性名。
 * @param[in] readOnly true 为只读。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid 或 name 为空。
 * @retval XG_NOT_FOUND 属性不存在（**只读标志不变**）。
 * @see XgPropertyGrid_SetValue()
 */
XgStatus XgPropertyGrid_SetReadOnly(XgPropertyGrid* grid, const char* name, bool readOnly);

/**
 * @brief 改写属性描述。[STABLE]
 * @param[in] grid        属性表实例。
 * @param[in] name        属性名。
 * @param[in] description 新描述（可空 ⇒ 置空串）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid 或 name 为空。
 * @retval XG_NOT_FOUND 属性不存在（**描述不变**）。
 * @retval XG_RANGE     描述超出长度上限（**描述不变**）。
 * @see XgPropertyGrid_AskProperty()
 */
XgStatus XgPropertyGrid_SetDescription(XgPropertyGrid* grid, const char* name,
                                        const char* description);

/**
 * @brief 查询规模计数。[STABLE]
 * @param[in]  grid 属性表实例。
 * @param[out] out  计数输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid 或 out 为空。
 * @see XgPropertyGrid_AddProperty()
 */
XgStatus XgPropertyGrid_AskCounts(XgPropertyGrid* grid, XgPropertyGridCounts* out);

/**
 * @brief 列出某分类下的属性名（两段式查询）。[STABLE]
 * @param[in]  grid     属性表实例。
 * @param[in]  category 分类名。
 * @param[out] buf      接收缓冲（每个名字占 XG_PROPERTY_GRID_NAME_MAX 字节；可空）。
 * @param[in]  cap      缓冲容量（**以名字个数计**）。
 * @param[out] count    属性个数（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid / category / count 为空。
 * @retval XG_NOT_FOUND 分类不存在。
 * @retval XG_OVERFLOW  容量不足（已写入需求数；buf 内容不可依赖）。
 * @see XgPropertyGrid_AddProperty()
 */
XgStatus XgPropertyGrid_AskCategoryProperties(XgPropertyGrid* grid, const char* category,
                                               char* buf, int32_t cap, int32_t* count);

/**
 * @brief 按名称子串过滤属性（大小写不敏感）。[STABLE]
 * @param[in]  grid   属性表实例。
 * @param[in]  filter 过滤串（可空或空串 ⇒ 不过滤，返回全部）。
 * @param[out] buf    接收缓冲（每个名字占 XG_PROPERTY_GRID_NAME_MAX 字节；可空）。
 * @param[in]  cap    缓冲容量（**以名字个数计**）。
 * @param[out] count  命中个数（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid 或 count 为空。
 * @retval XG_OVERFLOW  容量不足（已写入需求数；buf 内容不可依赖）。
 * @note 过滤是**纯查询**：不改属性表内容。
 * @see XgPropertyGrid_AskCategoryProperties()
 */
XgStatus XgPropertyGrid_AskFiltered(XgPropertyGrid* grid, const char* filter, char* buf,
                                     int32_t cap, int32_t* count);

/**
 * @brief 把属性表挂到宿主控件上（安装绘制回调）。[STABLE]
 * @param[in] grid 属性表实例。
 * @param[in] host 宿主控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid 为空。
 * @retval XG_STALE_HANDLE 宿主句柄悬空。
 * @retval XG_WRONG_THREAD 宿主控件不属于当前线程。
 * @retval XG_BUSY       已挂到别的宿主控件（先 Detach）。
 * @note 绘制**只出几何骨架**（分类块 + 行色块）；文字由宿主经 L3 文本管线叠加。
 * @see XgPropertyGrid_Detach()
 */
XgStatus XgPropertyGrid_Attach(XgPropertyGrid* grid, XgWidget host);

/**
 * @brief 解除宿主控件挂载（移除绘制回调）。[STABLE]
 * @param[in] grid 属性表实例。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM grid 为空。
 * @note 幂等：未挂载时无操作。
 * @see XgPropertyGrid_Attach()
 */
XgStatus XgPropertyGrid_Detach(XgPropertyGrid* grid);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_COMPONENT_PROPERTYGRID_PROPERTYGRID_H */
