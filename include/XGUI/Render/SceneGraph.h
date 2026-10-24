/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   SceneGraph.h
 *  模块:   render（L4 渲染与合成） / scenegraph（场景图节点与脏标记）
 *  职责:   场景图节点的变换/裁剪/不透明度层级、脏标记传播与合成层划分
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **裁剪表示按需特化，不存四种指针**：Qt 的 QPainterClipInfo 同时存了
 *      矩形/路径/区域/图像遮罩四种裁剪类型的指针，无论实际用哪种，每个绘制
 *      调用都要付这份结构体的体积与分支代价（22 篇 §2.1）。XGUI 的裁剪表项
 *      是"种类 + 最小载荷"的定长结构（XgClipEntry），且各层裁剪在**录制期**
 *      求交集：交集为空则整棵子树跳过，交集为矩形则特化为快路径。
 *
 *      **裁剪是视觉效果，不是优化**：Qt 官方明确指出裁剪会阻止渲染器自由重排
 *      绘制顺序，导致次优的场景图遍历（研究篇 §4.3）。XGUI 把"能不能不画"这个
 *      判断**提前到录制期**，比在渲染期才发现被裁空便宜得多。
 *
 *      **区分"内容脏"与"区域脏"**：内容脏 = 需要重录命令；区域脏 = 只需重放
 *      已有命令。两者的传播规则不同（前者向上传播为子树脏，后者只标脏区）。
 *      Qt Quick 只有"节点更新"一种粒度，局部重绘必须由控件自行实现 update()。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、draw/rect、draw/transform、
 *          render/damage、render/paintcmd（仅允许向下依赖）
 *  导出:   XgSceneNodeType、XgClipKind、XgClipEntry、XgLayerDesc、
 *          XgSceneGraph_*
 *  不变量: 裁剪表项的 kind 与其载荷一一对应；层描述的包围盒互不相交
 *          （兄弟层合并后）；脏标记向上传播到根
 *  线程:   thread-affine（场景图与节点绑定创建线程；跨线程访问返回
 *          XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L4 渲染与合成）
 *      2026-10-24  rev2  「导出」字段订正：删除不存在的 `XgSceneGraph`（场景图走
 *                      `XgHandle` 句柄，函数族 `XgSceneGraph_*` 已在列）
 *============================================================================*/
#ifndef XGUI_RENDER_SCENEGRAPH_H
#define XGUI_RENDER_SCENEGRAPH_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Draw/Transform.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintCmd.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 场景图节点类型 [STABLE]
typedef enum XgSceneNodeType {
    XG_SCENE_NODE_ROOT    = 0,  ///< 根节点（对应窗口）
    XG_SCENE_NODE_CONTENT = 1,  ///< 内容节点（控件的绘制产物）
    XG_SCENE_NODE_LAYER   = 2,  ///< 合成层节点（独立离屏 + 合成）
    XG_SCENE_NODE_CLIP    = 3,  ///< 裁剪节点（矩形裁剪）
    XG_SCENE_NODE_EFFECT  = 4   ///< 效果节点（滤镜/混合模式隔离）
} XgSceneNodeType;

/// 裁剪种类（按需特化）[STABLE]
typedef enum XgClipKind {
    XG_CLIP_NONE = 0,  ///< 无裁剪
    XG_CLIP_RECT = 1,  ///< 轴对齐矩形裁剪（快路径）
    XG_CLIP_PATH = 2,  ///< 路径裁剪（通用）
    XG_CLIP_MASK = 3   ///< 蒙版裁剪（A8 覆盖率图）
} XgClipKind;

/// 裁剪表项（种类 + 最小载荷）[STABLE]
typedef struct XgClipEntry {
    XgClipKind kind;      ///< 裁剪种类
    uint32_t   reserved;  ///< 保留（必须为 0）
    XgRectI    rect;      ///< kind 为 XG_CLIP_RECT 时有效
    uint32_t   refId;     ///< kind 为 PATH/MASK 时有效（路径表/蒙版表索引）
} XgClipEntry;

/// 合成层描述 [STABLE]
typedef struct XgLayerDesc {
    XgRectI  bounds;  ///< 层的设备空间包围盒
    uint32_t flags;   ///< 层标志位（预留，当前必须为 0）
} XgLayerDesc;

/**
 * @brief 创建场景图（根节点）。[STABLE]
 * @param[out] out  新建的场景图句柄（owned；由对象表持有）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       无法分配对象。
 * @note 场景图绑定**创建线程**为亲和线程；跨线程访问返回 XG_WRONG_THREAD。
 */
XgStatus XgSceneGraph_Create(XgHandle* out);

/**
 * @brief 销毁场景图。[STABLE]
 * @param[in] graph 场景图句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note 子节点随父节点一并销毁。
 */
XgStatus XgSceneGraph_Destroy(XgHandle graph);

/**
 * @brief 追加子节点。[STABLE]
 * @param[in]  parent 父节点句柄。
 * @param[in]  type   子节点类型。
 * @param[out] child  新子节点句柄（owned；由对象表持有）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM       parent/child 为空，或 type 越界。
 * @retval XG_STALE_HANDLE    句柄悬空。
 * @retval XG_WRONG_PARTITION 跨分区引用。
 * @retval XG_WRONG_THREAD    跨线程访问。
 * @note 节点句柄走对象表（11 篇 §6），悬空返回 XG_STALE_HANDLE。
 */
XgStatus XgSceneGraph_AppendChild(XgHandle parent, XgSceneNodeType type, XgHandle* child);

/**
 * @brief 设置节点的局部变换。[STABLE]
 * @param[in] node      节点句柄。
 * @param[in] transform 局部变换矩阵（相对父节点）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note 变换变化导致子树全部命令失效（子树级失效，07 篇 §3.3）。
 */
XgStatus XgSceneGraph_SetTransform(XgHandle node, const XgMatrix3* transform);

/**
 * @brief 设置节点的不透明度。[STABLE]
 * @param[in] node    节点句柄。
 * @param[in] opacity 不透明度（0..1；超出被钳位）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 */
XgStatus XgSceneGraph_SetOpacity(XgHandle node, float opacity);

/**
 * @brief 设置节点的裁剪。[STABLE]
 * @param[in] node  节点句柄。
 * @param[in] clip  裁剪表项（kind 为 XG_CLIP_NONE 表示清除裁剪）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 */
XgStatus XgSceneGraph_SetClip(XgHandle node, const XgClipEntry* clip);

/**
 * @brief 设置节点的可见性。[STABLE]
 * @param[in] node    节点句柄。
 * @param[in] visible 是否可见。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note 不可见节点**整棵子树跳过**（录制期剪枝）。
 */
XgStatus XgSceneGraph_SetVisible(XgHandle node, bool visible);

/**
 * @brief 标记节点子树为脏（内容失效）。[STABLE]
 * @param[in] node 节点句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note 脏标记向上传播到根（祖先的绘制可能依赖它）。
 */
XgStatus XgSceneGraph_MarkDirty(XgHandle node);

/**
 * @brief 标记局部损伤区域（仅区域脏，不向上传播为整棵子树脏）。[STABLE]
 * @param[in] node 节点句柄。
 * @param[in] rect 设备空间损伤矩形。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note 局部损伤不触发命令重录，只影响重放范围。
 */
XgStatus XgSceneGraph_AddDamage(XgHandle node, const XgDamageRect* rect);

/**
 * @brief 求解节点的有效裁剪（各层裁剪交集）。[STABLE]
 * @param[in]  node 节点句柄。
 * @param[out] out  裁剪表项（kind 可能为 XG_CLIP_NONE）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_STALE_HANDLE 句柄悬空。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note 交集为空时 out->kind = XG_CLIP_NONE，调用方应整棵子树跳过。
 */
XgStatus XgSceneGraph_ResolveClip(XgHandle node, XgClipEntry* out);

/**
 * @brief 求场景树的合成层划分。[STABLE]
 * @param[in]  graph 场景图句柄。
 * @param[out] out   层描述数组（调用方提供缓冲）。
 * @param[in]  cap   缓冲容量。
 * @param[out] count 实际层数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM graph/out/count 为空。
 * @retval XG_OVERFLOW 层数超出 cap（*count 写入需求数）。
 * @retval XG_WRONG_THREAD 跨线程访问。
 * @note 兄弟层包围盒不相交时合并为一个离屏目标（07 篇 §3.5）。
 */
XgStatus XgSceneGraph_ResolveLayers(XgHandle graph, XgLayerDesc* out,
                                     uint32_t cap, uint32_t* count);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_SCENEGRAPH_H */
