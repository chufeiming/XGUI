/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ImageStore.h
 *  模块:   draw（L2 绘制与几何） / internal（图像句柄表）
 *  职责:   L2 图像句柄表的分区号、槽位布局与层内创建/解析/销毁接口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么 L2 要自持句柄表**：L0 公共面只有只读查询（`XgObject_Class` /
 *      `XgObject_Affinity`），没有通用对象创建口 ⇒ L2 无法把图像挂进 L0 的
 *      对象表 ⇒ 只能自持（与 L7 控件表同构，已登记为"分层正确的必然结果"）。
 *      绘制管线是句柄 + 版本制（`XgPaintRef`：handle + version + kind），
 *      控件若只持 `const XgImageData*` 就永远发不出可被渲染层解析的 DRAW_IMAGE
 *      命令 ⇒ 缺的是生产者，不是接口该降级。
 *      分区号 5 的实测依据（2026-10-21 全仓实测，非推测）：
 *        0 = L0 Core 对象表（`src/Core/Store.cpp`）；
 *        1 = L1 Surface（`src/Platform/Internal/SurfaceImpl.h:62`）、
 *            L4 Render（`src/Render/SceneGraph.cpp:56`）、L7 Widget
 *            （`src/Widget/Internal/WidgetCore.h:64`）；
 *        2 = L1 Display、L6 Layout（`src/Layout/Internal/LayoutStore.h:66`）、
 *            L8 Shell（`src/Shell/Internal/ShellTypes.h:52`）；
 *        3 = L1 Theme、L9 App（`src/App/Internal/AppTypes.h:56`）；
 *        4 = L1 Cursor（`src/Platform/Internal/SurfaceImpl.h:65`）；
 *        20/21 = L7 样式表/主题；0xF0 = L3 字体；0xFD/0xFE = L7 菜单项/视图。
 *      ⇒ 低号段 0..4 已被占满（负责人给定的"L2 用 4"与实测冲突：4 是 L1 的
 *      光标分区）⇒ L2 取 5（全仓未占用）。取 5 的额外好处：外来句柄在
 *      分区闸门即被拒（XG_WRONG_PARTITION）；若取 4，光标句柄会通过分区闸门，
 *      只能靠 slot/gen 碰运气不命中（假命中风险）。
 *
 *      **所有权三态：借用（borrowed）**。句柄不拥有 `data` 的像素——像素由
 *      `data` 的 Arena 承载，Arena 必须活得比句柄久。本表只拥有两块堆内存：
 *      槽位数组与空闲栈。
 *
 *      **版本号恒为 1**：公共面本批没有内容替换接口 ⇒ 内容不可变 ⇒ 版本无需
 *      递增（`XgPaintRef.version` 的语义是"内容已变、需重建"，恒 1 即"未变"）。
 *      世代号在"分配时"递增（同 L0/L7/L8/L9）：槽位回收复用后 gen++ ⇒ 旧句柄
 *      必然失配（ABA 防护）；gen 回绕到 0 ⇒ 退役该槽位（不再放回空闲栈），
 *      而不是让世代号回绕（回绕会让旧句柄重新变"有效"）。
 *------------------------------------------------------------------------------
 *  依赖:   core/handle、core/status、core/thread、draw/image
 *  导出:   XG_DRAW_PARTITION、XG_DRAW_MAX_IMAGES、XG_DRAW_IMAGE_VERSION_INITIAL、
 *          XgDrawImageSlot、XgI_DrawStore_*
 *  不变量: 活槽位恰有一个句柄；句柄 (partition, slot, gen) 与槽位表一致；
 *          活句柄数 == 已用槽位数 - 空闲槽位数；每槽 gen 在 [1,255]
 *  线程:   句柄表加锁（进程级共享）；句柄内容 thread-affine（绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L2 图像句柄生产者：句柄表 + 版本号 + 退出期清扫）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/
#ifndef XGUI_DRAW_INTERNAL_IMAGESTORE_H
#define XGUI_DRAW_INTERNAL_IMAGESTORE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Image.h"

#ifdef __cplusplus
extern "C" {
#endif

/// L2 图像句柄的分区号（实测依据见文件头；全仓未占用）。
#define XG_DRAW_PARTITION 5u

/// 句柄表配额：活图像句柄数上限（超出返回 XG_OOM，响亮失败不静默丢弃）。
#define XG_DRAW_MAX_IMAGES 4096u

/// 初始内容版本号（本批内容不可变 ⇒ 版本恒为该值）。
#define XG_DRAW_IMAGE_VERSION_INITIAL 1u

/// 图像句柄槽位（布局私有）。
typedef struct XgDrawImageSlot {
    XgHandle          handle;   ///< 该槽位的句柄（partition|slot|gen）
    uint8_t           gen;      ///< 世代号（1..255；回收复用时递增）
    bool              live;     ///< 是否存活
    XgThreadId        affinity; ///< 亲和线程（创建线程）
    uint32_t          version;  ///< 内容版本号（内容变化即递增；本批恒为 1）
    const XgImageData* data;    ///< 像素数据（**borrowed**：句柄不拥有它）
} XgDrawImageSlot;

/**
 * @brief 创建一个图像句柄槽位（**自带层内互斥量**）。[INTERNAL]
 * @param[in]  data 已解码图像数据（**borrowed**：句柄不拥有其像素）。
 * @param[out] out  新句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM data 或 out 为空。
 * @retval XG_OOM       分配失败或超出句柄表配额。
 * @note 新句柄的版本号为 1，亲和线程为当前线程。
 */
XgStatus XgI_DrawStore_Create(const XgImageData* data, XgHandle* out);

/**
 * @brief 解析句柄并取回负载（**自带层内互斥量**）。[INTERNAL]
 * @param[in]  h          句柄。
 * @param[out] outData    像素数据（**borrowed**；失败时不写）。
 * @param[out] outVersion 版本号（可空；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM        句柄为空或 outData 为空。
 * @retval XG_WRONG_PARTITION  句柄不属于 L2 分区。
 * @retval XG_STALE_HANDLE     句柄悬空（世代号不匹配或槽位已死）。
 * @retval XG_WRONG_THREAD     句柄属于其它线程。
 */
XgStatus XgI_DrawStore_Ask(XgHandle h, const XgImageData** outData, uint32_t* outVersion);

/**
 * @brief 销毁一个图像句柄槽位（**自带层内互斥量**）。[INTERNAL]
 * @param[in] h 句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM        句柄为空。
 * @retval XG_WRONG_PARTITION  句柄不属于 L2 分区。
 * @retval XG_STALE_HANDLE     句柄悬空（重复销毁即此码，不崩溃）。
 * @retval XG_WRONG_THREAD     句柄属于其它线程。
 * @note 借用的像素**不释放**（所有权在 Arena 侧）。
 */
XgStatus XgI_DrawStore_Destroy(XgHandle h);

/**
 * @brief 取活图像句柄数。[INTERNAL]
 * @return 活句柄数量。
 */
uint32_t XgI_DrawStore_Count(void);

/**
 * @brief 清空句柄表（进程退出清扫与测试复位共用同一条释放路径）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 */
XgStatus XgI_DrawStore_Shutdown(void);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* XGUI_DRAW_INTERNAL_IMAGESTORE_H */
