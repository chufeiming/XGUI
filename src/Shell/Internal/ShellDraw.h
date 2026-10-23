/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   ShellDraw.h
 *  模块:   shell（L8 窗口外壳） / internal（外壳绘制意图）
 *  职责:   把外壳策略（标题栏/菜单栏）翻译成语义化绘制意图
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Internal 私有头**：只在本层（Shell）内可见。
 *      **绘制交接点（本层的明确边界）**：L8 产出**语义化绘制意图**
 *      （`XgShellDrawOp`），**不直接产出 L4 的 `XgPaintCmd`**。理由：
 *        ① L4 的 `XgPaintCmd` 文本载荷是**字形批**（图集引用 + 字形实例），
 *           字形必须先经 L3 排版整形——而 L3 文本层与本层并行开发中，本层
 *           **不得依赖它**；
 *        ② L2 的画刷由 **Arena** 承载（arena-scoped），本层若要直接发
 *           `XgPaintCmd` 就得引入 L2/L4 依赖并替调用方管理 Arena；
 *        ③ 冻结的公共头（Shell 目录下的五个头）**没有绘制入口**⇒ 绘制面属
 *           层内面，其消费方是上层（把外壳意图并入帧命令流的那一层）。
 *      ⇒ 上层拿到的文本意图是**码点串 + 字体描述**，实际排版/字形生成在 L3。
 *
 *      **意图是值语义**：不含指针 ⇒ 两次构建**逐字节相同**（确定性验收的
 *      证据来源）。码点串由调用方提供的缓冲承载，意图只带下标与个数。
 *
 *      **度量由上层给**：本层没有字体引擎，无法知道文本宽度 ⇒ 文本推进宽度
 *      （advance）由调用方提供；缺失即参数非法（不猜、不近似）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、shell/menu、shell/shell（仅本层可见）
 *  导出:   XgShellDrawKind、XgShellDrawOp、XgShellTitleBarArgs、
 *          XgShellMenuBarArgs、XgI_ShellBuildTitleBarOps、
 *          XgI_ShellBuildMenuBarOps
 *  不变量: 意图条目只引用本次构建产出的码点缓冲；同输入 ⇒ 同输出（逐位相同）
 *  线程:   与所属窗口/菜单同线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L8 窗口外壳真实实现：外壳绘制意图）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#ifndef XGUI_SHELL_INTERNAL_SHELLDRAW_H
#define XGUI_SHELL_INTERNAL_SHELLDRAW_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Menu.h"
#include "XGUI/Shell/Shell.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 外壳绘制意图的种类
typedef enum XgShellDrawKind {
    XG_SHELL_DRAW_FILL_RECT   = 0,  ///< 填充矩形
    XG_SHELL_DRAW_STROKE_RECT = 1,  ///< 描边矩形
    XG_SHELL_DRAW_TEXT_RUN    = 2   ///< 文本运行（码点串 + 字体描述）
} XgShellDrawKind;

/// 外壳绘制意图（**值语义**：不含指针 ⇒ 可逐字节比较）
typedef struct XgShellDrawOp {
    XgShellDrawKind kind;         ///< 意图种类
    int32_t         x;            ///< 左（逻辑像素）
    int32_t         y;            ///< 上（逻辑像素）
    int32_t         w;            ///< 宽（逻辑像素）
    int32_t         h;            ///< 高（逻辑像素）
    uint32_t        color;        ///< 预乘颜色
    uint32_t        lineWidth;    ///< 描边宽度（仅描边有意义）
    uint32_t        fontId;       ///< 字体描述标识（宿主/L3 解析）
    uint32_t        firstCodePoint;///< 码点串起始下标（相对本次的码点缓冲）
    uint32_t        codePointCount;///< 码点个数
} XgShellDrawOp;

/// 自绘标题栏的构建参数
typedef struct XgShellTitleBarArgs {
    XgWindow          window;            ///< 窗口句柄（取其策略：布局与按钮可见性）
    int32_t           x;                 ///< 标题栏左（逻辑像素）
    int32_t           y;                 ///< 标题栏上（逻辑像素）
    int32_t           w;                 ///< 标题栏宽（逻辑像素）
    int32_t           h;                 ///< 标题栏高（逻辑像素）
    uint32_t          backgroundColor;   ///< 背景色
    uint32_t          buttonColor;       ///< 按钮色
    uint32_t          titleColor;        ///< 标题文字色
    uint32_t          fontId;            ///< 字体描述标识
    const uint32_t*   titleCodePoints;   ///< 标题码点串（**borrowed**；可空）
    uint32_t          titleCodePointCount;///< 标题码点个数
    int32_t           titleAdvance;      ///< 标题推进宽度（宿主给的度量；< 0 = 未知）
} XgShellTitleBarArgs;

/// 菜单栏的构建参数
typedef struct XgShellMenuBarArgs {
    XgMenu            menu;            ///< 菜单模型（**根级项** = 菜单栏各项）
    int32_t           x;               ///< 菜单栏左（逻辑像素）
    int32_t           y;               ///< 菜单栏上（逻辑像素）
    int32_t           w;               ///< 菜单栏宽（逻辑像素）
    int32_t           h;               ///< 菜单栏高（逻辑像素）
    uint32_t          backgroundColor; ///< 背景色
    uint32_t          textColor;       ///< 文字色
    uint32_t          fontId;          ///< 字体描述标识
    const int32_t*    advances;        ///< 每个根级项的推进宽度（**borrowed**）
    uint32_t          advanceCount;    ///< advances 的条目数
} XgShellMenuBarArgs;

/**
 * @brief 构建自绘标题栏的绘制意图。[INTERNAL]
 * @param[in]  args       构建参数。
 * @param[out] ops        意图缓冲（调用方拥有；可空 ⇒ 只算数量）。
 * @param[in]  opCap      意图缓冲容量。
 * @param[out] opCount    意图条目数（失败时不写）。
 * @param[out] codePoints 码点缓冲（调用方拥有；可空 ⇒ 只算数量）。
 * @param[in]  cpCap      码点缓冲容量。
 * @param[out] cpCount    码点个数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    参数非法（如 advance 缺失）。
 * @retval XG_STALE_HANDLE 窗口句柄悬空。
 * @retval XG_WRONG_THREAD 窗口/菜单不属于当前线程。
 * @retval XG_OVERFLOW     缓冲容量不足（不截断）。
 * @note 按钮组**右对齐**：`buttonOrder` 的首项在组内最左；标题文本自左缘起排。
 */
XgStatus XgI_ShellBuildTitleBarOps(const XgShellTitleBarArgs* args,
                                   XgShellDrawOp* ops, uint32_t opCap, uint32_t* opCount,
                                   uint32_t* codePoints, uint32_t cpCap, uint32_t* cpCount);

/**
 * @brief 构建菜单栏的绘制意图。[INTERNAL]
 * @param[in]  args       构建参数。
 * @param[out] ops        意图缓冲（调用方拥有；可空 ⇒ 只算数量）。
 * @param[in]  opCap      意图缓冲容量。
 * @param[out] opCount    意图条目数（失败时不写）。
 * @param[out] codePoints 码点缓冲（调用方拥有；可空 ⇒ 只算数量）。
 * @param[in]  cpCap      码点缓冲容量。
 * @param[out] cpCount    码点个数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    参数非法（advance 缺失或不足）。
 * @retval XG_STALE_HANDLE 菜单句柄悬空。
 * @retval XG_WRONG_THREAD 菜单不属于当前线程。
 * @retval XG_OVERFLOW     缓冲容量不足（不截断）。
 * @note 菜单项**自左向右**排列，宽度取自调用方给的 advance。
 */
XgStatus XgI_ShellBuildMenuBarOps(const XgShellMenuBarArgs* args,
                                  XgShellDrawOp* ops, uint32_t opCap, uint32_t* opCount,
                                  uint32_t* codePoints, uint32_t cpCap, uint32_t* cpCount);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_SHELL_INTERNAL_SHELLDRAW_H */
