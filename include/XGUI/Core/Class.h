/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Class.h
 *  模块:   core（L0 底座） / class（对象类枚举与亲和）
 *  职责:   全内核对象类枚举、类层次查询、对象亲和线程查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **枚举代替 RTTI**：对象类型是数据而非类型系统特性，枚举可序列化、可跨 ABI、
 *      可在 switch 里被编译器检查覆盖度（lint L009 强制全覆盖）。这与 XK 的
 *      `XkClass` 同源，是跨项目沉淀下来的纪律。
 *
 *      **枚举值即 ABI**：值固定不重排，新增类只能追加到末尾——否则旧插件按旧枚举
 *      解释新对象类型时语义全错（例如把新对象当字体去访问）。
 *
 *      **亲和线程随对象创建而固定**：对象在哪个线程创建，就只能在哪个线程访问。
 *      跨线程迁移不是"不支持"，而是**必须显式走投递 API**（在目标线程的队列里
 *      执行变更），否则内部缓存与布局状态会出现撕裂。
 *------------------------------------------------------------------------------
 *  依赖:   core/handle、core/thread
 *  导出:   XgClass、XgClass_IsWidget/XgClass_Text、XgObject_Affinity、
 *          XgObject_Class
 *  不变量: 枚举值单调递增追加；XG_CLASS_INVALID == 0；
 *          每个非 immutable 对象的亲和线程恒等于创建线程
 *  线程:   immutable（纯查表与查询）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#ifndef XGUI_CORE_CLASS_H
#define XGUI_CORE_CLASS_H

#include <stdbool.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Thread.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 内核对象类（值固定，只追加） [STABLE]
typedef enum XgClass {
    XG_CLASS_INVALID    = 0,  ///< 无效类（零值哨兵，用于错误与未初始化）
    XG_CLASS_OBJECT     = 1,  ///< 通用对象基类（句柄表中的根类型）
    XG_CLASS_WIDGET     = 2,  ///< 控件：可视化可交互元素（L7）
    XG_CLASS_ITEM       = 3,  ///< 绘制项：无交互的视觉元素（L7）
    XG_CLASS_WINDOW     = 4,  ///< 顶层窗口（L8）
    XG_CLASS_SURFACE    = 5,  ///< 绘制表面/渲染目标（L1/L4）
    XG_CLASS_LAYOUT     = 6,  ///< 布局器（L6）
    XG_CLASS_STYLESHEET = 7,  ///< 样式表（L7）
    XG_CLASS_FONT       = 8,  ///< 字体（L3）
    XG_CLASS_IMAGE      = 9,  ///< 图像（L2）
    XG_CLASS_TEXTURE    = 10, ///< 纹理（L4）
    XG_CLASS_PAINTER    = 11, ///< 绘制器（L2/L4）
    XG_CLASS_CURSOR     = 12, ///< 光标（L1）
    XG_CLASS_IME_CTX    = 13, ///< 输入法上下文（L5）
    XG_CLASS_ACCESSIBLE = 14, ///< 可访问对象（L8/a11y）
    XG_CLASS_TIMER      = 15, ///< 定时器（L5）
    XG_CLASS_APPLICATION= 16, ///< 应用实例（L9）
    XG_CLASS_ACCESSIBLE_ROLE = 17, ///< 可访问角色定义（无实例，仅注册表）
    XG_CLASS_VIEW             = 18  ///< 虚拟化视图（对象类：有独立回收池与池化策略）
} XgClass;

/**
 * @brief 判断对象类是否为控件（可交互、可聚焦）。[STABLE]
 * @param[in] cls 对象类。
 * @return true 表示控件类。
 * @note 用于遍历时的域分流与无障碍树的构建范围判定。
 * @see XgClass
 */
bool XgClass_IsWidget(XgClass cls);

/**
 * @brief 对象类稳定文本（诊断与转储用）。[STABLE]
 * @param[in] cls 对象类。
 * @return 静态字符串，调用方禁止释放。
 * @retval 未登记的类 → 返回 `XG_CLASS_` 族名 + `UNKNOWN` 拼成的哨兵文本
 *         （**该串是字面量、不是符号**，恒非 NULL）。
 * @note 文本只服务诊断，不承担语义；缺失文本不影响任何逻辑分支。
 * @see XgClass
 */
const char* XgClass_Text(XgClass cls);

/**
 * @brief 取对象所属类。[STABLE]
 * @param[in]  obj 对象句柄。
 * @param[out] out 所属类（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @see XgClass
 */
XgStatus XgObject_Class(XgObject obj, XgClass* out);

/**
 * @brief 取对象的亲和线程。[STABLE]
 * @param[in]  obj 对象句柄。
 * @param[out] out 亲和线程标识（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 对标记为 immutable 的对象（字体度量表、图像像素等只读数据）返回
 *       XG_THREAD_INVALID，表示**无亲和限制**、可跨线程只读访问。
 * @see XgThread_AssertAffinity()
 */
XgStatus XgObject_Affinity(XgObject obj, XgThreadId* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_CORE_CLASS_H */
