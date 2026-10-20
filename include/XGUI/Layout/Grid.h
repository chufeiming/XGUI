/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Grid.h
 *  模块:   layout（L6 布局） / grid（网格管理器与行列轨道）
 *  职责:   Grid 布局管理器的行列轨道定义、单元格占位与间隔
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **Grid = 行轨道 + 列轨道 + 单元格占位**（08 篇 §4.3）：行高计算本身是
 *      一个"一维 Flex 分配"问题（min / preferred / grow 三值决定轨道尺寸），
 *      因此**复用同一套约束求解器**，而不是另写一套网格布局算法。
 *
 *      **单元格内的对齐用锚定约束表达**：Grid 只负责"给单元格划定矩形"，
 *      单元格内部（子控件如何贴合单元格）由 Anchor 形状的约束描述。
 *      这让"跨行跨列 + 单元格内对齐"不需要 Grid 自己理解对齐语义。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、layout/layoutmgr（仅允许向下依赖）
 *  导出:   XgGridTrack、XgGridSpan、XgGrid_*
 *  不变量: 行列索引均 >= 0 且 < 轨道数；rowSpan/colSpan >= 1
 *  线程:   thread-affine（Grid 管理器绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件）
 *============================================================================*/
#ifndef XGUI_LAYOUT_GRID_H
#define XGUI_LAYOUT_GRID_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 网格轨道尺寸（三值模型，与 Flex 同构）[STABLE]
typedef struct XgGridTrack {
    float min;       ///< 轨道最小尺寸（不可再压缩的下界）
    float preferred; ///< 轨道首选尺寸
    float grow;      ///< 剩余空间的分配权重（>= 0）
} XgGridTrack;

/// 单元格占位（行/列与跨度）[STABLE]
typedef struct XgGridSpan {
    int32_t row;     ///< 起始行索引
    int32_t col;     ///< 起始列索引
    int32_t rowSpan; ///< 跨行数（>= 1）
    int32_t colSpan; ///< 跨列数（>= 1）
} XgGridSpan;

/**
 * @brief 设置网格的列数。[STABLE]
 * @param[in] layout Grid 布局管理器句柄。
 * @param[in] count  列数（>= 0；0 表示无显式列，轨道由占位自动推导）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 count 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 减少列数时，超出范围的单元格占位被**丢弃**（不报错）。
 * @see XgGrid_SetColumnTrack()
 */
XgStatus XgGrid_SetColumnCount(XgLayout layout, int32_t count);

/**
 * @brief 设置网格的行数。[STABLE]
 * @param[in] layout Grid 布局管理器句柄。
 * @param[in] count  行数（>= 0；0 表示无显式行，轨道由占位自动推导）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 count 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgGrid_SetColumnCount()
 */
XgStatus XgGrid_SetRowCount(XgLayout layout, int32_t count);

/**
 * @brief 设置某一列的轨道尺寸。[STABLE]
 * @param[in] layout Grid 布局管理器句柄。
 * @param[in] col    列索引。
 * @param[in] track  轨道尺寸（min/preferred 负值按 0 处理）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 col 越界。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgGrid_SetRowTrack()
 */
XgStatus XgGrid_SetColumnTrack(XgLayout layout, int32_t col, const XgGridTrack* track);

/**
 * @brief 设置某一行的轨道尺寸。[STABLE]
 * @param[in] layout Grid 布局管理器句柄。
 * @param[in] row    行索引。
 * @param[in] track  轨道尺寸（min/preferred 负值按 0 处理）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效或 row 越界。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgGrid_SetColumnTrack()
 */
XgStatus XgGrid_SetRowTrack(XgLayout layout, int32_t row, const XgGridTrack* track);

/**
 * @brief 把子节点放入网格单元格。[STABLE]
 * @param[in] layout Grid 布局管理器句柄。
 * @param[in] child  子节点控件句柄。
 * @param[in] span   单元格占位。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout/child/span 无效，或跨度 < 1。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_ALREADY_EXISTS 该子节点已有占位。
 * @note 单元格内部的对齐由锚定约束表达，Grid 不解释对齐语义。
 * @see XgGrid_SetRowTrack()
 */
XgStatus XgGrid_Attach(XgLayout layout, XgHandle child, const XgGridSpan* span);

/**
 * @brief 移除子节点的网格占位。[STABLE]
 * @param[in] layout Grid 布局管理器句柄。
 * @param[in] child  子节点控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout/child 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   该子节点没有占位。
 * @see XgGrid_Attach()
 */
XgStatus XgGrid_Detach(XgLayout layout, XgHandle child);

/**
 * @brief 设置行列之间的间隙。[STABLE]
 * @param[in] layout Grid 布局管理器句柄。
 * @param[in] gapX   列间距（逻辑像素；负值按 0 处理）。
 * @param[in] gapY   行间距（逻辑像素；负值按 0 处理）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   layout 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgGrid_SetRowCount()
 */
XgStatus XgGrid_SetGap(XgLayout layout, float gapX, float gapY);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_LAYOUT_GRID_H */
