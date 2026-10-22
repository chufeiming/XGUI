/*==============================================================================
 *  XGUI — 像素快照台（xsnapshot）/ 渲染桥与快照模型
 *------------------------------------------------------------------------------
 *  文件:   Snapshot.h
 *  模块:   tools（引擎配套工具） / xsnapshot（示例层像素黄金快照台） / snapshot
 *  职责:   把控件树离屏渲染成像素，并给出**可入库的文本快照**
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **这是"控件树 → 像素"的唯一公共入口的使用方**：`XgWidget_PaintTree`
 *      （`include/XGUI/Widget/Widget.h:397`）是 26 篇 §1"界面进黄金快照"落到
 *      公共面的那一步；本台是它的**第一个真实使用者**。
 *
 *      **渲染桥：为什么必须"一格一块"**：引擎的控件默认绘制**按控件局部坐标
 *      作画**（命令里不含父级偏移）——引擎侧"按控件原点平移"的渲染桥尚未落地
 *      （与 `tools/gallery/README.md` 记录的同一条缺口）。⇒ 本台的做法是：
 *        ① 逐控件取**绝对矩形**（布局层的几何）；
 *        ② 把该控件的 bounds 置成**局部盒**（0,0,w,h），把它的**后代**置成
 *           **空盒**（0,0,0,0）——所有控件的默认绘制器都以"未完成布局"为由
 *           跳过 ⇒ 这一格只含该控件自己的内容；
 *        ③ 把这一格合成到总画布的**绝对位置**（父先子后 ⇒ z 序正确）。
 *      ⇒ 结果是一张**按真实几何摆放**的界面图，而不是"所有控件叠在原点"。
 *
 *      **基线是文本**：逐像素哈希 + 尺寸 + 关键区域统计 ⇒ **纯文本** ⇒ 不走
 *      Git LFS ⇒ 本机（无 git-lfs）可入库、可 diff、可评审、可进 ctest。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI 公共面（widget/layout/render）+ 白盒内部头
 *          （Layout/Internal、Widget/Internal——**仅本台可见**，与 gallery 同例）
 *  导出:   xsnap::Snapshot、xsnap::WidgetRecord、xsnap::RenderTree、
 *          xsnap::Serialize、xsnap::KindName
 *  不变量: 同一输入 ⇒ 同一快照（逐字节一致）
 *  线程:   单线程（台内一次性完成）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *============================================================================*/
#ifndef XGUI_TOOLS_XSNAPSHOT_SNAPSHOT_H
#define XGUI_TOOLS_XSNAPSHOT_SNAPSHOT_H

#include <stdint.h>

#include <string>
#include <vector>

#include "XGUI/Core/Status.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/Widget.h"

namespace xsnap {

/// 一个控件在快照里的记录（**逐控件**）。
struct WidgetRecord {
    int32_t index = 0;          ///< 绘制顺序序号（0 = 根）
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    int32_t x = 0;              ///< 绝对矩形左上角（设备像素）
    int32_t y = 0;
    int32_t width = 0;          ///< 绝对矩形尺寸（设备像素）
    int32_t height = 0;
    int64_t contentPixels = 0;  ///< 该控件"自己那一块"的非透明像素数（实测）
    uint32_t commandCount = 0;  ///< 绘制命令数（实测）
    std::string hash;           ///< 该控件"自己那一块"的像素 sha256（十六进制）
};

/// 一个示例界面的像素快照（**文本基线的数据模型**）。
struct Snapshot {
    std::string app;                          ///< 示例名
    int32_t width = 0;                        ///< 画布宽（根控件的矩形宽）
    int32_t height = 0;                       ///< 画布高
    std::vector<WidgetRecord> widgets;        ///< 逐控件记录（绘制顺序）
    std::vector<std::string> skipped;         ///< 未参与快照的控件（带原因）
    int64_t contentPixels = 0;                ///< 画布上的非透明像素数（实测）
    std::string hash;                         ///< 画布的 sha256（十六进制）
    int32_t blockCols = 0;                    ///< 关键区域统计的列数
    int32_t blockRows = 0;                    ///< 关键区域统计的行数
    std::vector<int32_t> blockCounts;         ///< 每块（64×64）的非透明像素数
};

/// 关键区域统计的块边长（像素）。
constexpr int32_t kBlockSize = 64;

/**
 * @brief 把控件树离屏渲染成像素快照。
 *
 * @param[in]  root   控件树的根。
 * @param[in]  app    示例名（进快照文本，便于人工定位）。
 * @param[out] out    快照（失败时不写）。
 * @param[in]  faultX **负例验证用**：人为改动的像素 X（< 0 = 不改动）。
 * @param[in]  faultY **负例验证用**：人为改动的像素 Y（< 0 = 不改动）。
 * @param[in]  faultWidget **负例验证用**：故障打在**哪个控件**那一块上
 *                  （< 0 = 打在最终画布上）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    root 无效或 out 为空。
 * @retval XG_NOT_FOUND    根控件**没有几何**（布局层不知道它）⇒ 无从拍起。
 * @retval XG_RANGE        根控件的矩形退化（宽或高 <= 0）。
 * @note **故障注入改的是"渲染结果"而不是"基线"**：改一个像素 ⇒ 哈希必变 ⇒
 *       与真实回归（引擎画错了）的形态一致 ⇒ 门禁必须判红。
 */
XgStatus RenderTree(XgWidget root, const std::string& app, Snapshot* out, int32_t faultX = -1,
                     int32_t faultY = -1, int32_t faultWidget = -1);

/**
 * @brief 把快照序列化成**文本**基线。
 *
 * 文本基线是本仓**不进 Git LFS**的那一种基线：可入库、可 diff、可评审，
 * 且在本机（没装 git-lfs）也能真正比对 ⇒ 门禁不会恒为 SKIPPED。
 *
 * @param[in] snapshot 快照。
 * @return 文本（以 '\n' 结尾）。
 */
std::string Serialize(const Snapshot& snapshot);

/// 控件种类的稳定名字（快照文本里用；**不依赖引擎内部表**）。
const char* KindName(XgWidgetKind kind);

}  // namespace xsnap

#endif /* XGUI_TOOLS_XSNAPSHOT_SNAPSHOT_H */
