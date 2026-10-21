/*==============================================================================
 *  XGUI — 控件画廊验收器（gallery）
 *------------------------------------------------------------------------------
 *  文件:   Gallery.h
 *  模块:   tools/devtools（引擎配套工具） / gallery（控件自检台）
 *  职责:   画廊的公共类型：交互状态、控件目录、格子结果与画布操作
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **它是 L7 的验收器**：13 个行为型控件的默认绘制刚落地，但没有任何工具
 *      能一眼看全它们 ⇒ 控件的默认外观只能靠读代码想象。本台把每个控件的每个
 *      交互状态排开画成一张大图，并给出**机器可判**的断言（空白格 = 失败）。
 *
 *      **它不伪造状态**：交互状态由**引擎自己的状态机**驱动（与 L5 输入层调
 *      用的是同一条路径：InteractionPointerEnter / PointerDown / FocusIn），
 *      不是自己画一个"看起来像悬停"的矩形。状态位用公开的
 *      `XgInteraction_AskState` 回读并写进清单 ⇒ 状态是**量出来的**，不是声称的。
 *
 *      **它不依赖文字渲染**：L3 文本层尚未落地（`src/Text` 不存在）⇒ 引擎画不
 *      出任何字形 ⇒ 格子里的标注由本台自带的 5x7 ASCII 点阵写（只做标注，不
 *      冒充引擎的文本渲染）。每个格子的**字形命令数**都会实测并写进清单。
 *
 *      **"有没有默认绘制器"问引擎，不在本台硬编码**：目录项的 paintable 位由
 *      `XgIWidget_DefaultPaint(kind)` 现场判定 ⇒ 引擎补上默认绘制后，画廊无需
 *      改代码就会自动把该控件从"结构缺口"升级为"必须非空"。
 *
 *      **"有意为空"是显式豁免，不是默默放过**：判据 A 要求"有默认绘制器的格子
 *      必须非空"，但有些控件**在真实语义下就是画不出像素**（例：标签已设真实
 *      文本，而控件的默认绘制器当前不渲染文本 ⇒ 无文本即无像素）。这类控件由
 *      目录项的 `blankReason` **逐控件声明**豁免理由 ⇒ 归因写作
 *      `INTENTIONAL_BLANK`，理由同时进清单与控制台豁免表 ⇒ **豁免可见、可审**。
 *      豁免**不豁免判据 B**（装配/状态/绘制状态码仍必须是 XG_OK），也不豁免
 *      "豁免过期"告警（控件后来能画了 ⇒ 豁免表必须复核）。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Core/Status.h、XGUI/Core/Mem.h、XGUI/Widget/Widget.h（公共头；
 *          本台不新增公共 API）
 *  导出:   gallery::State、gallery::Gap、gallery::ControlSpec、gallery::CellResult、
 *          gallery::Catalog、gallery::HasDefaultPainter、gallery::ApplyState
 *  不变量: 目录项数量固定；每个格子由"控件 × 状态"唯一确定；标注只含 ASCII
 *  线程:   ctx-confined（单线程工具；控件绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（控件画廊验收器落地）
 *      2026-10-21  rev2  加"有意为空"的显式豁免机制（逐控件 + 理由），
 *                       并给目录项补装配/回收钩子
 *============================================================================*/
#ifndef XGUI_TOOLS_GALLERY_GALLERY_H
#define XGUI_TOOLS_GALLERY_GALLERY_H

#include <cstdint>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Widget.h"

namespace gallery {

/// 交互状态（与 L7 的 XG_STATE_* 一一对应；名字进 PNG 标注与清单）。
enum class State : int32_t {
    Default = 0,  ///< 默认
    Hover,        ///< 悬停
    Press,        ///< 按下
    Focus,        ///< 焦点
    Selected,     ///< 选中
    Disabled,     ///< 禁用
    Expanded      ///< 展开
};

/// 状态总数（笛卡尔积的列数）。
constexpr int32_t kStateCount = 7;

/// 状态名（ASCII；写进 PNG 标注与清单）。
const char* StateName(State s);

/// 空白格子的归因分类。
enum class Gap : int32_t {
    None = 0,           ///< 非空白
    NoPainter,          ///< 该 kind 没有默认绘制器 ⇒ 结构缺口（引擎侧未实现）
    Blank,              ///< 有默认绘制器却一个像素都没画 ⇒ 真缺口（判红）
    IntentionalBlank    ///< **显式豁免**：该控件"有意为空"（理由见目录项）
};

/// 归因的稳定文本。
const char* GapName(Gap g);

/// 控件装配的辅助槽位（控件自用；例如菜单的首项句柄）。
///
/// **为什么需要它**：菜单没有"按序号取条目"的公开接口 ⇒ "把第一个菜单项勾上"
/// 这件事只能在**装配时**记住首项句柄 ⇒ 装配与状态驱动之间必须能传递数据。
struct CellAux {
    XgHandle h0 = XG_HANDLE_NULL;  ///< 控件自用槽位 0
    XgHandle h1 = XG_HANDLE_NULL;  ///< 控件自用槽位 1
    XgArena* arena = nullptr;      ///< 装配期分配器（装配创建、绘制后销毁）
};

/// 控件目录项（静态、不可变）。
struct ControlSpec {
    XgWidgetKind kind;                                   ///< 控件种类
    const char* name;                                    ///< ASCII 名（标注用）
    XgStatus (*build)(XgWidget w, CellAux* aux);          ///< 填充内容（可空 ⇒ 空控件）
    XgStatus (*applyState)(XgWidget w, State s, const CellAux* aux);  ///< 状态驱动（可空）
    XgStatus (*teardown)(XgWidget w, CellAux* aux);       ///< 回收装配期资源（可空）
    /// **"有意为空"的显式豁免理由**（可空）。
    ///
    /// 非空 ⇒ 该控件的空白格归因为 `INTENTIONAL_BLANK`（不判红，但**必须**在
    /// 清单与控制台豁免表里带出这条理由）。为空 ⇒ 判据 A 照常适用
    /// （有默认绘制器却空白 ⇒ 判红）。
    const char* blankReason;
};

/// 控件目录（静态数组；顺序即画廊行序）。
const ControlSpec* Catalog();

/// 控件目录长度。
int32_t CatalogCount();

/// 该 kind 是否有默认绘制器（**问引擎**，不在本台硬编码）。
bool HasDefaultPainter(XgWidgetKind kind);

/// 通用状态驱动：公开 API 能设的语义位走公开 API；瞬时视觉位走引擎状态机。
XgStatus ApplyState(XgWidget w, State s);

/// 装宿主样式（应用层样式表；给表面型控件一个真实表面）。
///
/// 样式是**宿主**的职责（公共 API `XgStyleSheet_LoadApp`）⇒ 画廊以宿主身份
/// 装一张表，让"表面型"控件（面板）在真实宿主下有真实外观。
/// @param[in] demoStaleExemption true = 额外给"标签"一条背景规则（**自检用**：
///        构造"声明了豁免的控件后来能画了"的真实场景 ⇒ 验证"豁免过期"告警
///        真的会报出来，而不是靠打印一句文字自证）。
/// @return XGStatus 成功返回 XG_OK（幂等：重复调用直接返回 XG_OK）。
XgStatus InstallHostStyles(bool demoStaleExemption);

/// 拆宿主样式（进程收尾；**必须在样式引擎关闭之后**调用）。
void UninstallHostStyles();

/// 单格结果（一格 = 一个控件 × 一个状态）。
struct CellResult {
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;  ///< 控件种类
    State state = State::Default;              ///< 交互状态
    int64_t contentPixels = 0;                 ///< 非背景像素数（实测）
    int64_t commandCount = 0;                  ///< 绘制命令数（实测）
    int64_t glyphCommands = 0;                 ///< 字形命令数（实测；L3 未落地 ⇒ 0）
    uint32_t stateBits = 0;                    ///< 回读到的交互状态位（实测）
    Gap gap = Gap::None;                       ///< 空白归因
    XgStatus buildStatus = XG_OK;              ///< 内容装配状态码
    XgStatus stateStatus = XG_OK;              ///< 状态驱动状态码
    XgStatus paintStatus = XG_OK;              ///< 绘制状态码
    const char* blankReason = nullptr;         ///< 豁免理由（借用目录项；无则空）
};

/// 画布（直通 alpha 的 RGBA，行优先，行距 = width*4）。
struct Canvas {
    int32_t width = 0;                ///< 宽（像素）
    int32_t height = 0;               ///< 高（像素）
    std::vector<uint8_t> rgba;        ///< 像素数据

    /// 分配并铺满底色。
    void Init(int32_t w, int32_t h, uint8_t r, uint8_t g, uint8_t b);
    /// 填矩形（裁剪到画布内）。
    void FillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t r, uint8_t g, uint8_t b);
    /// 描矩形边框（1 像素）。
    void StrokeRect(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t r, uint8_t g, uint8_t b);
    /// 把源块按**预乘 source-over** 合成到画布（源块尺寸 = w×h）。
    void Composite(int32_t x, int32_t y, int32_t w, int32_t h, const uint8_t* src);
    /// 写一个像素（直通 alpha；越界忽略）。
    void SetPixel(int32_t x, int32_t y, uint8_t r, uint8_t g, uint8_t b);
};

/// 渲染一个格子：创建控件 → 装配内容 → 驱动状态 → 布置 → 绘制 → CPU 光栅。
///
/// @param[in]  spec   控件目录项。
/// @param[in]  state  交互状态。
/// @param[in]  cellW  格子宽（像素）。
/// @param[in]  cellH  格子高（像素）。
/// @param[out] out    格子像素（RGBA 直通 alpha；长度 = cellW*cellH*4）。
/// @param[out] result 格子结果（内容像素数 / 命令数 / 状态码 / 空白归因）。
/// @return 绘制链路的状态码（装配与状态驱动的状态码在 result 里分别记录）。
XgStatus RenderCell(const ControlSpec& spec, State state, int32_t cellW, int32_t cellH,
                    std::vector<uint8_t>& out, CellResult& result);

}  // namespace gallery

#endif /* XGUI_TOOLS_GALLERY_GALLERY_H */
