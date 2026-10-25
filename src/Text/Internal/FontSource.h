/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FontSource.h
 *  模块:   text（L3 文本与字体） / internal（内部数据模型）
 *  职责:   注入字体表（宿主提供的 TrueType 字体）、字体字节解析入口与轮廓转路径
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **注入字体与库内字体是两套生命周期**：库内字体（XGBF1 位图）随字体库
 *      创建/销毁；注入字体是宿主递给引擎的**独立实例**，由宿主显式关闭。
 *      故两者用**两套互不相交的槽位空间**、但共用 L3 字体分区
 *      （`kFontPartition`，与 FontStore 同分区）：注入表的槽位从
 *      `kInjectedSlotBase` 起 ⇒ 解引用时"槽位段"先分流 ⇒ 不会假命中
 *      （11 篇 §6.4 的分区闸门精神：闸门认错号，闸门就没有了）。
 *
 *      **失败必须可定位**：解析失败回报**字节偏移 + 表名 + 错误类别**
 *      （12 篇 §3「失败可定位」）；公共面用 `XgTextErrorInfo` 承载，内部用
 *      `FontEngineError` 承载 ⇒ 两者的类别枚举同源（`XgTextErrorKind`）。
 *
 *      **轮廓转 L2 路径而不是自有点序列**：06 篇 §0 把"字形轮廓转路径"归 L2
 *      ⇒ 复用 `XgPath`（二次贝塞尔段），**不另立与 Path 平行的格式**。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、core/thread、draw/path、
 *          text/font、text/internal/fontengine、text/internal/fontstore
 *  导出:   xgui::text 的注入字体表与字体字节解析入口（内部）
 *  不变量: 注入表槽位 >= kInjectedSlotBase（与 FontStore 槽位空间不相交）；
 *          每个注入字体的字节**拷贝持有**（宿主可立即释放）；轮廓转换
 *          失败时**不写**调用方的出参
 *  线程:   ctx-confined（注入表由创建线程独占访问；解析结果只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 6 议题一：宿主注入字体源）
 *      2026-10-23  rev2  注入字体新增「**库持有**」标记（`markDbOwned`）＋
 *                      失败记录槽改为**线程局部**（公共面承诺兑现）。
 *      2026-10-25  rev3  新增 `resolveFontAny`（两种字体实现的**统一解析入口**）：
 *                      原先只有 `Font.cpp` 内部有 ⇒ 彩色字形查询（Glyph.cpp）
 *                      需要同一套分流与线程亲和校验 ⇒ 上收到本内部头。
 *============================================================================*/
#ifndef XGUI_TEXT_INTERNAL_FONTSOURCE_H
#define XGUI_TEXT_INTERNAL_FONTSOURCE_H

#include <stddef.h>
#include <stdint.h>

#include <deque>
#include <string>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Draw/Path.h"
#include "XGUI/Text/Font.h"

#include "Text/Internal/FontEngine.h"
#include "Text/Internal/FontStore.h"

namespace xgui {
namespace text {

/// 注入字体表的槽位基址（与 FontStore 的槽位空间**互不相交**）。
/// ⚠ 取值必须落在 `XgHandle_AskSlot` 的 32 位槽位域内，且**不得**与
///   FontStore 的槽位段（0 起）重叠 ⇒ 两者可以共用同一个分区号而互不假命中。
constexpr uint32_t kInjectedSlotBase = 0x01000000u;

/// 注入字体（内部模型：宿主提供的一个字体实例）。
///
/// 说明：`face` 是解析产物，**借用** `InjectedFontTable::byteStore_` 里的字节
/// ⇒ 字节区一旦登记就**不得再改动**（否则 face 的指针会指向旧内容）。
struct InjectedFont {
    XgHandle    handle = XG_HANDLE_NULL;      ///< 本字体的句柄
    uint8_t     gen = 1u;                     ///< 世代号（槽位回收即递增）
    XgThreadId  owner = XG_THREAD_INVALID;    ///< 亲和线程
    bool        alive = false;                ///< 是否存活
    bool        dbOwned = false;              ///< 由**字体库**持有（`XgFontDb_AddSource`）
                                               ///<   ⇒ 宿主不得单独 `XgFont_Close`
    float       sizePx = 16.0f;               ///< face 绑定的字号（整形按它换算）
    uint32_t    sourceHash = 0u;              ///< 来源内容哈希（去重与诊断）
    TrueTypeFace face;                        ///< 解析产物（借用字节区的字节）
};

/// 注入字体表（**按句柄索引的对象状态**：函数内 static，全局唯一例外）。
///
/// 说明：与 `FontRegistry` 同为"L3 字体句柄表"，但**槽位空间不相交** ⇒
/// 两表的句柄不会互相假命中。
class InjectedFontTable {
public:
    /// 解析并登记一个注入字体（TrueType）。
    /// @param[in]  bytes     字体字节（调用方持有；本表**拷贝持有**）。
    /// @param[in]  size      字节数（> 0）。
    /// @param[out] outHandle 新建字体句柄（失败时不写）。
    /// @param[out] outErr    失败定位信息（可为 nullptr；表名**内联**在记录里
    ///                      ⇒ 不产生悬垂指针）。
    /// @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_TEXT_FONT_PARSE 字节不是
    ///         可解析的字体；XG_TEXT_FONT_LIMIT 触及限额；
    ///         XG_TEXT_FONT_UNSUPPORTED 格式本波不支持。
    XgStatus open(const uint8_t* bytes, size_t size, XgHandle* outHandle,
                  FontEngineError* outErr);

    /// 解析句柄（分区/槽位段/世代号/存活标志全部相符才命中）。
    /// @return 命中的字体；未命中返回 nullptr。
    InjectedFont* resolve(XgHandle handle);

    /// 失效一个句柄（世代号递增 ⇒ 旧句柄必然失配）。
    void invalidate(XgHandle handle);

    /// 标记一个注入字体为「**由字体库持有**」（`XgFontDb_AddSource` 注入的那些）。
    /// @param[in] handle 字体句柄。
    /// @note 未命中时**不做事**（幂等）；标记后宿主单独 `XgFont_Close` 该字体
    ///       会被拒（`XG_UNSUPPORTED`）——公共头已承诺"由字体库管理的字体
    ///       应由 `XgFontDb_Close` 释放"。
    void markDbOwned(XgHandle handle);

private:
    std::deque<std::vector<uint8_t>> byteStore_;  ///< 字体字节（稳定地址：face 借用它）
    std::deque<InjectedFont>        fonts_;       ///< 字体槽位（deque ⇒ 引用稳定）
    std::vector<uint32_t>           freeSlots_;   ///< 空闲槽位（后进先出）
    std::vector<uint8_t>            gens_;        ///< 各槽位的世代号
};

/// 取全局注入字体表（**函数内 static**：按句柄索引的对象状态，全局唯一例外）。
InjectedFontTable& injectedFonts();

/// "最近一次打开失败"的记录（**每线程一份**；表名**拷贝**进内核存储）。
struct LastOpenError {
    XgThreadId owner = XG_THREAD_INVALID;  ///< 记录归属线程（别的线程查不到）
    uint32_t    kind = XG_TEXT_ERROR_NONE;  ///< XgTextErrorKind
    int32_t     byteOffset = -1;            ///< 失败处字节偏移
    int32_t     codepoint = -1;             ///< 相关码点
    char        tableTag[5] = {0};          ///< 出错表名（4 字符 + NUL）
};

/// 取"最近一次打开失败"的记录槽（**线程局部**：每线程一份，见 FontSource.cpp 的理由）。
LastOpenError& lastOpenError();

/// 记录"最近一次字体打开**失败**"的定位信息（**线程亲和**）。
///
/// 说明：两段式失败契约要求"失败的调用不写出参"⇒ 失败细节（字节偏移/表名）
/// 不能随失败调用一起返回，只能**另辟一条查询通道**（12 篇 §3「失败可定位」
/// 与「失败不写出参」并存 ⇒ 必须有第二条通路）。
/// @param[in] err 失败定位信息（表名会被**拷贝**进内核存储 ⇒ 无悬垂指针）。
void recordOpenFailure(const FontEngineError& err);

/// face 的统一描述视图（跨字体实现：注入的 TrueType 字体 / 库内的位图字体）。
struct FaceView {
    const char*  family = nullptr;               ///< borrowed：家族名（UTF-8）
    XgFontStyle  style = XG_FONT_STYLE_NORMAL;    ///< 样式
    XgFontWeight weight = XG_FONT_WEIGHT_NORMAL;  ///< 权重度
    XgFontStretch stretch = XG_FONT_STRETCH_NORMAL;///< 拉伸度
};

/// 解析字体句柄（**两种字体实现统一入口**）。
///
/// 说明：注入字体与库内字体的**槽位空间不相交** ⇒ `resolve` 互不命中 ⇒
///       这里按"先注入表、后库表"的顺序分流即可，不会出现"两处都能解析"的歧义。
/// @param[in]  font        字体句柄。
/// @param[out] outInjected 注入的 TrueType 字体（可为 nullptr ⇒ 未命中）。
/// @param[out] outFace     库内位图字体（可为 nullptr ⇒ 未命中）。
/// @return XG_OK 成功；XG_STALE_HANDLE 悬空；XG_WRONG_THREAD 跨线程。
XgStatus resolveFontAny(XgHandle font, InjectedFont** outInjected, FontFace** outFace);

/// 取 face 的描述视图（两种字体实现的统一入口）。
/// @param[in]  handle face 句柄。
/// @param[out] out    描述视图（失败时不写）。
/// @return true 命中；false 句柄无效或不是字体句柄。
bool describeFace(XgHandle handle, FaceView* out);

/// 权重度（usWeightClass）映射到枚举值（就近取整到百位，钳到 100..900）。
/// @param[in] weightClass OpenType OS/2 表的 usWeightClass。
/// @return 对应的 `XgFontWeight` 枚举值。
XgFontWeight weightFromClass(uint32_t weightClass);

/// face 是否覆盖某码点（用于脚本覆盖率估算）。
/// @return true 覆盖；false 不覆盖或句柄无效。
bool faceCoversCodepoint(XgHandle handle, uint32_t codepoint);

/// 把字形轮廓转换成 L2 路径（**字体单位**；失败时不写出参）。
/// @param[in]  face    TrueType face（惰性解析 glyf+loca）。
/// @param[in]  glyphId 字形编号。
/// @param[in]  arena   路径的分配域（不可空）。
/// @param[out] out     新建的路径（失败时不写）。
/// @return XG_OK 成功；XG_RANGE 字形号越界；XG_TEXT_FONT_LIMIT 轮廓超限；
///         XG_TEXT_FONT_PARSE 字形数据非法。
XgStatus outlineToPath(TrueTypeFace* face, uint32_t glyphId, XgArena* arena, XgPath** out);

}  // namespace text
}  // namespace xgui

#endif /* XGUI_TEXT_INTERNAL_FONTSOURCE_H */
