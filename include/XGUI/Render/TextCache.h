/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TextCache.h
 *  模块:   render（L4 渲染与合成） / textcache（字形图集缓存）
 *  职责:   GPU 字形图集的槽位分配、条目失效与查询契约
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **两级缓存分层**：L1 是字形覆盖率位图（L3 负责，按 (字体, 字号, 字形 ID,
 *      AA 模式, 亚像素相位) 缓存），L2 是本头的图集（把覆盖率位图放进图集
 *      纹理）。分层的原因：字形覆盖率在**多个图集**之间通用（不同图集可来自
 *      不同上下文），而图集槽位是**上下文特定**的——把两者混在一起会让"字形
 *      缓存"随图集淘汰而丢失。
 *
 *      **条目键必须含亚像素相位**：LCD 模式需按 3 个水平相位分别烘焙（05 篇
 *      §7.3），相位不同则覆盖率不同、图集内容不同。键漏掉相位 ⇒ 字形被错误
 *      复用 ⇒ 出现彩色边或异常粗细。
 *
 *      **图集分配用 Shelf（按行）**：实现简单、碎片率中等，对 UI 图标集足够。
 *      Skyline 碎片更少但实现复杂，Buddy 对非 2 幂尺寸浪费大（07 篇 §6.2）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/rect（仅允许向下依赖）
 *  导出:   XgAtlasStrategy、XgAtlasEntry、XgTextAtlas、XgTextAtlas_*
 *  不变量: 同一条目键在图集中至多出现一次；图集边长为 2 的幂且 <= 上限；
 *          失效后的槽位可被重新分配
 *  线程:   ctx-confined（一个图集同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L4 渲染与合成）
 *============================================================================*/
#ifndef XGUI_RENDER_TEXTCACHE_H
#define XGUI_RENDER_TEXTCACHE_H

#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 图集分配策略 [STABLE]
typedef enum XgAtlasStrategy {
    XG_ATLAS_SHELF   = 0,  ///< 按行（shelf）分配，行满开新行（**默认**）
    XG_ATLAS_SKYLINE = 1,  ///< 天际线分配，填空隙（碎片更少，实现更复杂）
    XG_ATLAS_BUDDY   = 2   ///< 按 2 的幂分配（对非 2 幂尺寸浪费大）
} XgAtlasStrategy;

/// 图集条目 [STABLE]
typedef struct XgAtlasEntry {
    uint32_t x;        ///< 在图集纹理中的左边界（像素）
    uint32_t y;        ///< 在图集纹理中的上边界（像素）
    uint32_t w;        ///< 宽（像素）
    uint32_t h;        ///< 高（像素）
    uint32_t padding;  ///< 边缘留白（防止采样串色）
    uint32_t key;      ///< 条目内容键（字形 + 尺寸 + AA 模式 + 亚像素相位）
} XgAtlasEntry;

/// 字形图集（不透明类型）：纹理槽位的分配器
/// 布局私有（src/Render/TextCache.cpp）；由 Arena 承载，**arena-scoped** 所有权
typedef struct XgTextAtlas XgTextAtlas;

/// 单个图集的最大条目数
#define XG_RENDER_MAX_ATLAS_ENTRIES 4096
/// 图集边长上限（像素）
#define XG_RENDER_MAX_ATLAS_SIZE 2048

/**
 * @brief 创建字形图集。[STABLE]
 * @param[in]  arena    作用域分配器（**arena-scoped** 所有权）。
 * @param[in]  size     图集边长（像素；须为 2 的幂且 <= XG_RENDER_MAX_ATLAS_SIZE）。
 * @param[in]  strategy 分配策略。
 * @param[out] out      新建的图集。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM arena/out 为空。
 * @retval XG_RANGE     size 非 2 的幂或超出上限。
 * @retval XG_OOM       超出 arena 配额。
 */
XgStatus XgTextAtlas_Create(XgArena* arena, uint32_t size, XgAtlasStrategy strategy,
                             XgTextAtlas** out);

/**
 * @brief 预留字形图集槽位。[STABLE]
 * @param[in,out] atlas 图集。
 * @param[in]     w     字形宽（像素，> 0）。
 * @param[in]     h     字形高（像素，> 0）。
 * @param[in]     key   条目内容键（字形 + 尺寸 + AA 模式 + 亚像素相位）。
 * @param[out]    rect  分配的图集矩形。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM             atlas/rect 为空或尺寸非法。
 * @retval XG_RENDER_TEXTURE_LIMIT  图集已满（须先 LRU 淘汰）。
 * @note 相位分量必须参与键：LCD 模式需按 3 个水平相位分别烘焙。
 */
XgStatus XgTextAtlas_Reserve(XgTextAtlas* atlas, uint32_t w, uint32_t h,
                              uint32_t key, XgAtlasEntry* rect);

/**
 * @brief 查询图集条目。[STABLE]
 * @param[in]  atlas 图集。
 * @param[in]  key   条目键。
 * @param[out] entry 条目信息。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM  atlas/entry 为空。
 * @retval XG_NOT_FOUND 键不存在。
 */
XgStatus XgTextAtlas_AskEntry(const XgTextAtlas* atlas, uint32_t key, XgAtlasEntry* entry);

/**
 * @brief 失效字形图集条目。[STABLE]
 * @param[in,out] atlas 图集。
 * @param[in]     key   条目键。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM  atlas 为空。
 * @retval XG_NOT_FOUND 键不存在。
 * @note 失效后槽位归还分配器；同键的后续请求会重新烘焙。
 */
XgStatus XgTextAtlas_Invalidate(XgTextAtlas* atlas, uint32_t key);

/**
 * @brief 清空字形图集（全部条目失效）。[STABLE]
 * @param[in,out] atlas 图集。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM atlas 为空。
 * @note 设备丢失后重建图集时调用（11 篇 §5.1：GPU 纹理随整个后端资源集失效）。
 */
XgStatus XgTextAtlas_Clear(XgTextAtlas* atlas);

/**
 * @brief 查询图集条目数。[STABLE]
 * @param[in]  atlas 图集。
 * @param[out] count 当前条目数。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM atlas/count 为空。
 */
XgStatus XgTextAtlas_AskCount(const XgTextAtlas* atlas, uint32_t* count);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_TEXTCACHE_H */
