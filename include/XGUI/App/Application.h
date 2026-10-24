/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Application.h
 *  模块:   app（L9 应用与扩展） / application（应用实例）
 *  职责:   应用实例的创建、生命周期、配置与全局服务入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **应用实例是 GUI 对象的根**：所有窗口、控件、字体、绘制器都由某个
 *      应用实例拥有，句柄的分区号即应用实例序号。理由与 XK 的 Session
 *      模型同构——GUI 对象天然属于"应用"而非"会话"（一个进程里同时存在
 *      两个互不相干的应用实例没有意义）。
 *
 *      **应用实例持有事件循环与平台集成**：上层只经 `XgApplication` 拿
 *      循环、平台能力、资源与本地化，**不直接触碰** `XgLoop`/`XgPlatform`
 *      的内部——这保证"一个应用 = 一套确定的平台后端 + 一个确定的循环"。
 *
 *      **单实例约束**：同一进程内只允许一个活动应用实例。第二次创建返回
 *      `XG_ALREADY_EXISTS` 而非默默替换——默默替换会让旧实例的窗口全部
 *      变成悬空，而症状出现在很晚之后。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、app/loop
 *  导出:   XgApplication、XgAppConfig、XgApplication_Create/Destroy、
 *          AskLoop/SetConfig/AskConfig/ProcessEvents
 *  不变量: 进程内至多一个活动应用实例；应用实例的亲和线程恒为创建线程
 *  线程:   thread-affine（对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L9 应用与扩展）
 *      2026-10-24  rev2  「导出」字段订正：删除不存在的 `Platform`（本头没有
 *                      `XgApplication_AskPlatform`；平台能力走 `XgPlatform_AskCaps`）
 *============================================================================*/
#ifndef XGUI_APP_APPLICATION_H
#define XGUI_APP_APPLICATION_H

#include <stdint.h>

#include "XGUI/App/Loop.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 应用配置（版本化结构体）[STABLE]
typedef struct XgAppConfig {
    int32_t  structSize;      ///< **必须** = sizeof(XgAppConfig)（向前兼容守卫）
    const char* appName;      ///< 应用名（显示于任务栏/窗口标题，UTF-8）
    const char* orgName;      ///< 组织名（用于窗口图标与数据目录，UTF-8）
    const char* platformName; ///< 首选平台后端名；NULL = 自动探测
    int32_t  argc;            ///< 命令行参数个数；< 0 表示"不接管命令行"
    int32_t  reserved;        ///< 保留字段（必须为 0）
} XgAppConfig;

/**
 * @brief 创建应用实例。[STABLE]
 * @param[in]  config 应用配置；NULL 表示使用默认配置。
 * @param[out] out    新建的应用实例句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM     out 为空，或 config 的 structSize 不匹配。
 * @retval XG_ALREADY_EXISTS 进程内已存在活动应用实例。
 * @retval XG_OOM           分配失败。
 * @note 配置里的字符串由调用方持有，须在 `XgApplication_Destroy` 之前保持有效。
 * @see XgApplication_Destroy()
 */
XgStatus XgApplication_Create(const XgAppConfig* config, XgApplication* out);

/**
 * @brief 销毁应用实例。[STABLE]
 * @param[in] app 应用实例句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_IN_USE       仍有窗口存活（须先销毁全部窗口）。
 * @warning 销毁后该实例创建的全部对象句柄均失效。
 */
XgStatus XgApplication_Destroy(XgApplication app);

/**
 * @brief 取应用实例的事件循环。[STABLE]
 * @param[in]  app  应用实例句柄。
 * @param[out] out 事件循环指针（**借用视图**，不转移所有权；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 返回的指针随应用实例销毁而失效——**禁止释放**。
 */
XgStatus XgApplication_AskLoop(XgApplication app, XgLoop** out);

/**
 * @brief 取应用实例的配置。[STABLE]
 * @param[in]  app   应用实例句柄。
 * @param[out] out   配置输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @note 返回的是**内部配置的副本**（字符串指针仍为借用视图）。
 */
XgStatus XgApplication_AskConfig(XgApplication app, XgAppConfig* out);

/**
 * @brief 更新应用实例的配置。[STABLE]
 * @param[in] app    应用实例句柄。
 * @param[in] config 新配置。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    config 为空或 structSize 不匹配。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_READONLY 应用已启动，配置已冻结（运行期修改被**拒绝**，而非"无效果"）。
 * @note 仅**可在应用启动前**调用；运行期调用返回 XG_READONLY，
 *       **不返回 XG_OK**（返回成功却不做任何事就是伪成功）。
 */
XgStatus XgApplication_SetConfig(XgApplication app, const XgAppConfig* config);

/**
 * @brief 驱动应用事件循环一轮。[STABLE]
 * @param[in] app 应用实例句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 当前线程不是应用实例的亲和线程。
 * @note 等价于对 `XgApplication_AskLoop` 取到的循环调用 `XgLoop_ProcessOnce`
 *       的便捷封装；上层通常直接用 `XgLoop_Run`。
 */
XgStatus XgApplication_ProcessEvents(XgApplication app);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_APPLICATION_H */
