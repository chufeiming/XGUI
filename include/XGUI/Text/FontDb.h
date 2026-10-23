/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FontDb.h
 *  模块:   text（L3 文本与字体） / fontdb（字体库、匹配与回退链）
 *  职责:   系统字体库的枚举、族内匹配与按 Unicode 脚本分链的回退链构造
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **回退链按脚本分链，不是一条长链**：不同脚本的最优回退源不同（拉丁用
 *      拉丁字体、CJK 用 CJK 字体、阿拉伯用带连写支持的字体），单链会把一行文本
 *      逼成"逐字符换字体"的碎片（06 篇 §3.3）。分链还让"语言切换"只需重建
 *      首选族部分，脚本链可复用（21 篇 §7.2）。
 *
 *      **匹配必须确定性**：同分候选按"字体加入顺序 + face 下标"取第一个。
 *      否则"同一描述两次调用返回不同字体"会让排版缓存键与实际渲染错位——
 *      这类 bug 只在字体数量多、用户换主题时才显形。
 *
 *      **字体库是长生命周期对象**：由宿主创建、持有并关闭；关闭后所有由它
 *      派生的字体句柄失效（返回 `XG_STALE_HANDLE`），不做"隐式重建"。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、text/font
 *  导出:   XgFontDb、XgFontFallbackChain、XgFontDb_Open/Close/Scan/Match/
 *          BuildFallbackChain/AskFamily/AddSource/AddSourcePath
 *  不变量: 链的 fontCount 不小于 chainCount；chainOffsets[0] == 0；
 *          同一 localeHash + desc 的链在字体库代次不变时可复用
 *  线程:   thread-affine（字体库绑定创建线程；链快照为 immutable 数据）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L3 文本与字体）
 *      2026-10-23  rev2  **注释级订正**（零 ABI 改动）：实现落位注释
 *                      `src/Text/Font/FontDb.cpp` → `src/Text/FontDb.cpp`
 *                      （`src/Text/Font/` 目录不存在；设计资料/公共头注释
 *                      不得指向不存在的路径）
 *      2026-10-23  rev3  **纯追加**（批次 6 议题一：宿主注入字体源）：
 *                      `XgFontDb_AddSource`（把宿主提供的字体字节**加入本库**，
 *                      参与匹配/回退链/族列举）与 `XgFontDb_AddSourcePath`
 *                      （**本波不支持** ⇒ 恒返回 `XG_UNSUPPORTED`，内核不做
 *                      文件系统 IO，01 篇 §8 最小权限）
 *      2026-10-23  rev4  **注释级订正**（零 ABI 改动）：「内核不执行文件系统
 *                      IO」的出处由「12 篇 §7」（实为「隐私」章）改为
 *                      **01 篇 §8**（最小权限：内核不执行文件系统/网络操作）。
 *============================================================================*/
#ifndef XGUI_TEXT_FONTDB_H
#define XGUI_TEXT_FONTDB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Text/Font.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 每条脚本链的最大候选字体数
#define XG_FONT_FALLBACK_CHAIN_MAX 8  ///< 单条链的候选上限
/// 单个字体对一段文本的最低覆盖率（低于此值则下探下一候选）
#define XG_FONT_COVERAGE_MIN 0.98f    ///< 覆盖率阈值（0..1）

/// 字体库（不透明类型）：系统字体源的系统化视图
/// 布局与实现细节私有（src/Text/FontDb.cpp），只经 `XgFontDb_*` 访问
typedef struct XgFontDb XgFontDb;

/// 字体回退链快照 [STABLE]
/// 说明：数组均为 **arena-scoped**（随 Arena 整体释放）
typedef struct XgFontFallbackChain {
    uint32_t        generation;   ///< 字体库代次（库变更即失效）
    uint32_t        chainCount;   ///< 链数量（按脚本分）
    uint32_t        localeHash;   ///< 语言快照哈希（语言切换即失效）
    uint32_t        fontCount;    ///< 展平后的字体句柄总数
    const XgHandle* fonts;        ///< arena-scoped：展平的字体句柄
    const uint32_t* chainOffsets; ///< arena-scoped：每条链在 fonts 中的起始下标
    const uint8_t*  chainCounts;  ///< arena-scoped：每条链的候选数
    const uint8_t*  chainScripts; ///< arena-scoped：每条链对应的脚本
} XgFontFallbackChain;

/**
 * @brief 打开字体库（扫描系统字体源）。[STABLE]
 * @param[out] out 字体库（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       无法分配控制结构或扫描所需内存。
 * @note 打开时只解析字体元数据（家族/样式/权重/cmap 概要），轮廓与布局表
 *       **惰性解析**（06 篇 §2.1）。
 * @warning 字体库绑定创建线程；跨线程访问返回 `XG_WRONG_THREAD`。
 * @see XgFontDb_Close
 */
XgStatus XgFontDb_Open(XgFontDb** out);

/**
 * @brief 关闭字体库并释放全部 face。[STABLE]
 * @param[in] db 字体库；NULL 时无操作。
 * @note 关闭后由该库派生的字体句柄全部失效（后续访问返回 `XG_STALE_HANDLE`）。
 * @see XgFontDb_Open
 */
void XgFontDb_Close(XgFontDb* db);

/**
 * @brief 重扫字体源（热插拔或用户安装字体后调用）。[STABLE]
 * @param[in]  db           字体库。
 * @param[out] outGeneration 扫描后的字体库代次（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM db 或 outGeneration 为空。
 * @retval XG_OOM       扫描期间内存不足（字体库保持上一代可用状态）。
 * @note 代次变化会使**回退链缓存整体失效**（链键含代次）。
 * @see XgFontDb_BuildFallbackChain
 */
XgStatus XgFontDb_Scan(XgFontDb* db, uint32_t* outGeneration);

/**
 * @brief 族内匹配：按描述选出最佳字体。[STABLE]
 * @param[in]  db    字体库。
 * @param[in]  desc  字体描述（不可空；`sizePx` 参与变体与度量选择）。
 * @param[out] outFont 命中的字体句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM db/desc/outFont 为空，或 desc->sizePx <= 0。
 * @retval XG_TEXT_NO_FONT 无任何字体命中该描述（调用方应改走回退链）。
 * @note 同分候选按"字体加入顺序 + face 下标"取第一个，结果**确定**。
 * @see XgFontDb_BuildFallbackChain
 */
XgStatus XgFontDb_Match(XgFontDb* db, const XgFontDesc* desc, XgHandle* outFont);

/**
 * @brief 构造按 Unicode 脚本分链的回退链。[STABLE]
 * @param[in]  db         字体库。
 * @param[in]  localeHash 语言快照哈希（语言或方向变化即改变链的排序）。
 * @param[in]  desc       首选字体描述（不可空）。
 * @param[in]  arena      链数组的分配域（不可空）。
 * @param[out] out        链快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM db/desc/arena/out 为空，或 desc->sizePx <= 0。
 * @retval XG_OOM       Arena 配额不足。
 * @note 链按脚本分叉，每条链的候选数不超过 `XG_FONT_FALLBACK_CHAIN_MAX`。
 * @warning 输出中的所有数组为 **arena-scoped**，Arena 释放后即失效。
 * @see XgFontFallbackChain
 */
XgStatus XgFontDb_BuildFallbackChain(XgFontDb* db, uint32_t localeHash,
                                      const XgFontDesc* desc, XgArena* arena,
                                      XgFontFallbackChain* out);

/**
 * @brief 列举某家族的字体（两段式）。[STABLE]
 * @param[in]  db       字体库。
 * @param[in]  family   家族名（UTF-8，不可空）。
 * @param[out] outFonts 字体句柄数组（失败时不写）。
 * @param[in]  capacity 数组容量（元素个数）。
 * @param[out] outCount 实际数量（失败时不写；容量不足时写入需求数）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM db/family/outFonts/outCount 为空。
 * @retval XG_OVERFLOW   容量不足（*outCount 写入需求数；内容不可依赖）。
 * @note 家族名比较大小写不敏感；未找到时返回成功且 *outCount == 0。
 */
XgStatus XgFontDb_AskFamily(XgFontDb* db, const char* family, XgHandle* outFonts,
                             int32_t capacity, int32_t* outCount);

/**
 * @brief 把宿主提供的字体源**加入本字体库**。[STABLE]
 * @param[in]  db       字体库。
 * @param[in]  bytes    字体字节（不可空；内核**拷贝持有**，调用方可立即释放）。
 * @param[in]  size     字节数（> 0 且不超过 `XG_FONT_MAX_FILE_BYTES`）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM        db/bytes 为空，或 size == 0。
 * @retval XG_TEXT_FONT_PARSE  字节不是可解析的字体（结构非法/损坏/非字体）。
 * @retval XG_TEXT_FONT_LIMIT  触及解析限额（字节数/字形数/轮廓点数）。
 * @retval XG_TEXT_FONT_UNSUPPORTED 格式本波不支持（如 'OTTO' 即 CFF/CFF2）。
 * @retval XG_TEXT_TOO_LONG    注入源数量已达上限。
 * @note 注入的字体参与 `XgFontDb_Match` / `XgFontDb_BuildFallbackChain` /
 *       `XgFontDb_AskFamily`（与系统字体同池匹配）。
 * @note **注入源独立于系统字体源**：`XgFontDb_Scan`（重扫系统字体）**不移除**
 *       它们——它们由宿主持有生命周期，不是系统视图的一部分。
 * @note 库代次递增 ⇒ 依赖代次的回退链缓存整体失效。
 * @note 同一份字节重复注入**不产生重复 face**（按内容哈希去重）。
 * @note **失败不写出参**：失败时库状态**不变**；失败细节经
 *       `XgFont_AskLastOpenError` 取回。
 * @note ⚠ **排版管线的 Interim 限制**：注入的是 TrueType 字体，而**排版/整形
 *       管线当前只认库内位图字体** ⇒ 正文族名若命中注入字体，排版返回
 *       `XG_TEXT_NO_FONT`（**明确失败**，不是静默错渲）；回退链里的注入字体
 *       会被排版层**跳过**（解析不到 face）⇒ 既有排版行为不受影响。
 *       把排版管线接到 TrueType 是**下一批**的工作。
 * @see XgFont_OpenMemory
 */
XgStatus XgFontDb_AddSource(XgFontDb* db, const uint8_t* bytes, size_t size);

/**
 * @brief 从路径把字体源加入字体库（**本波不支持**）。[STABLE]
 * @param[in]  db       字体库。
 * @param[in]  path     字体文件路径（UTF-8；本波仅用于校验参数）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   db/path 为空。
 * @retval XG_UNSUPPORTED 内核最小权限、**不做文件系统 IO**（01 篇 §8）：
 *                      宿主读出字节后调用 `XgFontDb_AddSource`。
 * @see XgFontDb_AddSource
 */
XgStatus XgFontDb_AddSourcePath(XgFontDb* db, const char* path);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_TEXT_FONTDB_H */
