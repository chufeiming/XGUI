/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Display.h
 *  模块:   platform（L1 平台抽象） / display（显示器、几何与坐标基元）
 *  职责:   显示器描述、逻辑像素几何基元与显示相关查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **几何基元放在 L1 而不是 L2**：逻辑像素坐标系是**平台差异的收敛点**——
 *      Win32 的设备无关单位、X11 的逻辑像素、Wayland 的 surface 逻辑坐标、
 *      Cocoa 的 point，四者只在 L1 边界处折算一次；折算之上的一切（事件坐标、
 *      窗口矩形、命中测试）统一用逻辑像素。上层若各自折算，每加一层就要重新
 *      折算一次（20 篇坑位 C3）。
 *
 *      **几何值一律用 int32_t 参数对表达，不引入几何值类型**：几何值类型
 *      （矩形/点/尺寸）归 L2 Draw 的 `Draw/Rect.h` 所有；L1 若自己定义一份，
 *      就会出现"两套同名不同形的几何类型"，且 L2 一旦 include L1 就会撞名。
 *      故 L1 用 `(x, y, width, height)` 的 **int32_t 参数组**表达矩形、
 *      `(x, y)` 浮点参数组表达点——既保持层间解耦，又让 ABI 面保持纯标量。
 *      **显示器是"热插拔对象"不是"句柄数组"**：显示器集合会变（拔掉、接上、
 *      改分辨率），故用**代次号**（generation）标识拓扑版本；上层据此判断
 *      "我缓存的屏幕信息过期了"，而不是等下一次 resize 才发现（04 篇 §9.3）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgDisplayDesc、XG_DISPLAY_CAP_*、XgDisplay、XgDisplay_AskGeometry/
 *          AskWorkArea/AskScaleFactor/AskRefreshRate/AskName/AskGeneration
 *  不变量: 宽高参数非负；XgDisplayDesc::scaleFactor > 0；
 *          同一 display 的 generation 在拓扑不变时恒定
 *  线程:   ctx-confined（显示器集合属平台线程；查询为只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L1 平台抽象）
 *      2026-10-24  rev2  「导出」字段订正：`XgDisplayCaps` → `XG_DISPLAY_CAP_*`
 *                      （本头无该类型，能力位以宏族表达）
 *============================================================================*/
#ifndef XGUI_PLATFORM_DISPLAY_H
#define XGUI_PLATFORM_DISPLAY_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 显示器能力位（值即 ABI，只追加不复用）
#define XG_DISPLAY_CAP_PRIMARY        0x00000001u  ///< 主显示器
#define XG_DISPLAY_CAP_REMOVABLE      0x00000002u  ///< 可热插拔
#define XG_DISPLAY_CAP_HDR           0x00000004u  ///< 支持 HDR
#define XG_DISPLAY_CAP_VIRTUAL       0x00000008u  ///< 虚拟显示器（软渲染/远程）
#define XG_DISPLAY_CAP_MAIN          0x00000010u  ///< 承载主窗口区（其余为扩展屏）

/// 显示器描述（一次性快照，由 XgPlatform_AskDisplay 返回）
typedef struct XgDisplayDesc {
    int32_t  structSize;    ///< **必须** = sizeof(XgDisplayDesc)（向前兼容守卫）
    uint32_t id;            ///< 显示器 id（进程内稳定，不随枚举顺序变化）
    int32_t  boundsX;       ///< 显示区域左（逻辑像素）
    int32_t  boundsY;       ///< 显示区域上（逻辑像素）
    int32_t  boundsWidth;   ///< 显示区域宽（逻辑像素）
    int32_t  boundsHeight;  ///< 显示区域高（逻辑像素）
    int32_t  workX;         ///< 工作区左（逻辑像素；去掉任务栏/面板）
    int32_t  workY;         ///< 工作区上（逻辑像素）
    int32_t  workWidth;     ///< 工作区宽（逻辑像素）
    int32_t  workHeight;    ///< 工作区高（逻辑像素）
    float    scaleFactor;   ///< 缩放因子（1.0 = 100%；> 0）
    float    refreshRate;   ///< 刷新率（Hz；0 = 未知）
    uint32_t capabilities;  ///< 能力位（XG_DISPLAY_CAP_*）
    uint32_t colorDepth;    ///< 色深（位/像素）
    char     name[64];      ///< 显示器名（UTF-8，NUL 结尾；无名字时为空串）
} XgDisplayDesc;

/// 显示器句柄（类型化别名；底层为 XgHandle，误传由运行期类校验拦截）
typedef XgHandle XgDisplay;

/**
 * @brief 查询显示器几何区域（逻辑像素）。[STABLE]
 * @param[in]  display 显示器句柄。
 * @param[out] x       区域左（失败时不写）。
 * @param[out] y       区域上（失败时不写）。
 * @param[out] width   区域宽（失败时不写）。
 * @param[out] height  区域高（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    任一出参为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 返回的是**逻辑像素**；物理像素须经 XgHiDpi_MapToPhysical 折算。
 * @see XgDisplay_AskWorkArea()
 */
XgStatus XgDisplay_AskGeometry(XgDisplay display, int32_t* x, int32_t* y,
                                int32_t* width, int32_t* height);

/**
 * @brief 查询显示器工作区（去掉任务栏/面板后的区域，逻辑像素）。[STABLE]
 * @param[in]  display 显示器句柄。
 * @param[out] x       区域左（失败时不写）。
 * @param[out] y       区域上（失败时不写）。
 * @param[out] width   区域宽（失败时不写）。
 * @param[out] height  区域高（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    任一出参为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 工作区用于放置模态窗口与通知；坐标与几何区同原点。
 * @see XgDisplay_AskGeometry()
 */
XgStatus XgDisplay_AskWorkArea(XgDisplay display, int32_t* x, int32_t* y,
                                int32_t* width, int32_t* height);

/**
 * @brief 查询显示器缩放因子。[STABLE]
 * @param[in]  display 显示器句柄。
 * @param[out] out     缩放因子（失败时不写；恒 > 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 原始 DPI 比例经取整策略归一化；见 XgHiDpi_RoundScale。
 * @see XgHiDpi_AskScaleFactor()
 */
XgStatus XgDisplay_AskScaleFactor(XgDisplay display, float* out);

/**
 * @brief 查询显示器刷新率。[STABLE]
 * @param[in]  display 显示器句柄。
 * @param[out] out     刷新率（Hz；失败时不写；未知时为 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 部分平台（X11）无可靠刷新率来源，返回 0 表示"未知"而非"0 Hz"。
 */
XgStatus XgDisplay_AskRefreshRate(XgDisplay display, float* out);

/**
 * @brief 查询显示器名称。[STABLE]
 * @param[in]  display 显示器句柄。
 * @param[out] buf    名称缓冲（可空，仅用于两段式查询）。
 * @param[in]  cap    缓冲字节数。
 * @param[out] len    实际写入长度（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    cap 为 0 且 buf 非空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_OVERFLOW     缓冲不足；*len 已写入**需求字节数**（含结尾 NUL）。
 * @note 两段式：先传 buf=NULL/cap=0 取需求长度，再传足量缓冲取值。
 */
XgStatus XgDisplay_AskName(XgDisplay display, char* buf, int32_t cap, int32_t* len);

/**
 * @brief 查询显示器拓扑代次。[STABLE]
 * @param[in]  display 显示器句柄。
 * @param[out] gen     代次号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @note 拓扑不变时代次恒定；热插拔或改分辨率后递增，上层据此作废屏幕信息缓存。
 */
XgStatus XgDisplay_AskGeneration(XgDisplay display, uint64_t* gen);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_DISPLAY_H */
