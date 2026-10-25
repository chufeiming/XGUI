/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Decoder.h
 *  模块:   draw（L2 绘制与几何） / internal（图像解码器注册表与插件契约）
 *  职责:   L2 图像解码器注册表、**完整**的可插拔解码器契约与解码目标描述
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **旧契约不足以让第三方完成解码**（已登记的契约缺口）：公共面的
 *      `XgImageDecoderDecode` 只拿到 `XgImageData*`，而该类型在公共头里是
 *      **不透明类型**（插件拿不到布局），回调里既无输出缓冲也无 arena ⇒
 *      第三方**无法真正解出像素**，"插件解码器"只是名义上的。本文件定义
 *      **完整契约**：输入字节 + 限额 + **输出像素缓冲（指针/跨度/宽高）** +
 *      格式信息 + arena + 失败诊断 ⇒ 第三方照此即可实现一个真能用的解码器。
 *
 *      **像素语义：解码器写"直通（非预乘）RGBA8"，预乘由核心在导入侧统一
 *      完成**（与公共头"内部一律预乘 alpha"及 05 篇 §8.4 一致）。两套契约
 *      （旧/新）在这一点上**统一**，避免"有的解码器自己预乘、有的不预乘"的
 *      双重标准。核心已在调用解码器**之前**完成四道限额闸门（字节 → 头部
 *      声明尺寸 → 像素总数 → 单边长度）⇒ 插件**不得**再按未经验证的头部值
 *      分配内存，且必须自行遵守 `limits->maxTimeMs`。
 *
 *      **两套契约共存于同一张注册表**：旧契约（公共面已冻结 ⇒ 签名一字不改）
 *      保留给既有插件；新契约是**层内**实现（公共面本轮冻结 ⇒ 需要的公共面
 *      见交付报告 §3，由负责人在集成窗口纯追加落地）。宿主插件**优先于内建**
 *      （内建是最小兜底，不是天花板）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、draw/image（仅允许向下依赖）
 *  导出:   XG_I_DRAW_DECODER_ABI_VERSION、XgI_DrawDecodeTarget、XgI_DrawDecoderDiag、
 *          XgI_DrawDecoderVTable、XgI_DrawDecoderRef、XgI_DrawDecoder_*
 *  不变量: 注册表容量固定（不动态扩容——扩容会让已分发的实现指针失效）；
 *          解码输出恒为直通 RGBA8；失败不写主出参；超限路径零分配
 *  线程:   注册表加锁（进程级共享）；解码回调由核心在同一线程内串行调用
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（补全可插拔解码器契约：输出缓冲 + 格式信息 + 限额 + 诊断）
 *============================================================================*/
#ifndef XGUI_DRAW_INTERNAL_DECODER_H
#define XGUI_DRAW_INTERNAL_DECODER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Image.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 新契约的 ABI 版本号（**独立于** `XGUI_ABI_VERSION`：解码器契约自身的演进
/// 不应作废宿主 ABI；宿主接受"版本号 ≤ 当前支持上限且 ≥ 最低支持版本"的实现）。
#define XG_I_DRAW_DECODER_ABI_VERSION 1u

/// 解码输出目标（插件**写入**这块缓冲；核心已按限额分配好）。
///
/// ⚠ 语义（两套契约统一）：插件写入的是**直通（非预乘）RGBA8**；
///   预乘由核心在导入侧统一完成（公共头"内部一律预乘 alpha"；05 篇 §8.4）。
typedef struct XgI_DrawDecodeTarget {
    XgArena*        arena;        ///< 承载像素的分配器（插件可用于临时缓冲）
    uint8_t*        pixels;       ///< 输出像素缓冲（RGBA8 直通；长度 >= height*stride）
    int32_t         stride;       ///< 行跨度（字节；恒 >= width*4）
    uint32_t        width;        ///< 宽（像素；= 文件声明尺寸）
    uint32_t        height;       ///< 高（像素；= 文件声明尺寸）
    XgTextureFormat format;       ///< 像素格式（恒为 XG_TEXFMT_RGBA8）
    XgColorSpace    space;        ///< 颜色空间标注
    XgImageFormat   sourceFormat; ///< 源文件格式（公共枚举；无对应值时为 UNKNOWN）
    bool            hasAlpha;     ///< 是否含 alpha 通道
} XgI_DrawDecodeTarget;

/// 解码诊断（失败时给出**字节偏移**；12 篇 §3）。
typedef struct XgI_DrawDecoderDiag {
    XgStatus status;     ///< 失败状态（成功时为 XG_OK）
    size_t   fileOffset; ///< 文件内**绝对**偏移（失败位置；未知时为 0）
} XgI_DrawDecoderDiag;

/// 解码器探测回调：识别输入字节的格式。
///
/// @param[in]  self       解码器自身上下文（注册时给定）。
/// @param[in]  data       输入字节（borrowed）。
/// @param[in]  size       输入字节数。
/// @param[out] outFormat 探测到的格式（失败时不写）。
/// @return XgStatus 成功返回 XG_OK；"认得但不支持"返回 XG_UNSUPPORTED。
typedef XgStatus (*XgI_DrawDecoderProbe)(void* self, const void* data, size_t size,
                                         XgImageFormat* outFormat);

/// 解码器头部解析回调：解析尺寸/格式/颜色空间，**不解码像素**。
///
/// @param[in]  self     解码器自身上下文。
/// @param[in]  data     输入字节（borrowed）。
/// @param[in]  size     输入字节数。
/// @param[out] outInfo  头部信息（失败时不写）。
/// @return XgStatus 成功返回 XG_OK。
typedef XgStatus (*XgI_DrawDecoderHeader)(void* self, const void* data, size_t size,
                                          XgImageInfo* outInfo);

/// 解码器解码回调：把像素写进 `target->pixels`。
///
/// @param[in]  self     解码器自身上下文。
/// @param[in]  data     输入字节（borrowed）。
/// @param[in]  size     输入字节数。
/// @param[in]  limits   限额（核心已过完四道闸门；插件仍须遵守 maxTimeMs）。
/// @param[in]  target   输出目标（像素缓冲 + 尺寸 + 格式信息 + arena）。
/// @param[out] outDiag  失败诊断（可空；失败时写出状态与字节偏移）。
/// @return XgStatus 成功返回 XG_OK。
/// @note 写入的是**直通（非预乘）RGBA8**；失败**不得**写出参。
typedef XgStatus (*XgI_DrawDecoderDecode)(void* self, const void* data, size_t size,
                                          const XgDecodeLimits* limits,
                                          const XgI_DrawDecodeTarget* target,
                                          XgI_DrawDecoderDiag* outDiag);

/// 解码器析构回调：释放解码器自身上下文。
///
/// @param[in] self 解码器自身上下文。
typedef void (*XgI_DrawDecoderDestroy)(void* self);

/// 新契约的解码器函数表（纯 C 函数指针表；层内实现）。
typedef struct XgI_DrawDecoderVTable {
    uint32_t               abiVersion;   ///< 必填：XG_I_DRAW_DECODER_ABI_VERSION（供对账）
    const char*            name;         ///< 解码器名（诊断用；同名 ⇒ XG_ALREADY_EXISTS）
    XgI_DrawDecoderProbe   probe;        ///< 格式探测
    XgI_DrawDecoderHeader  decodeHeader; ///< 头部解析
    XgI_DrawDecoderDecode  decode;       ///< 像素解码
    XgI_DrawDecoderDestroy destroy;       ///< 析构（注册表不卸载 ⇒ 正常路径不调用）
} XgI_DrawDecoderVTable;

/// 选中的解码器引用（层内句柄）：`legacy` 与 `modern` **二选一**非空。
typedef struct XgI_DrawDecoderRef {
    const XgImageDecoderVTable*  legacy;  ///< 旧契约解码器（非空 ⇒ 走旧回调）
    const XgI_DrawDecoderVTable* modern;  ///< 新契约解码器（非空 ⇒ 走新回调）
    void*                         self;    ///< 解码器自身上下文
    bool                          builtin; ///< 是否内建（宿主插件优先于内建）
} XgI_DrawDecoderRef;

/**
 * @brief 注册**新契约**图像解码器。[INTERNAL]
 * @param[in] vtable 解码器函数表（**静态存储期**：注册表只存指针）。
 * @param[in] self   解码器自身上下文（可为空；随回调透传）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      vtable 为空、必填成员为 NULL 或 ABI 版本不匹配。
 * @retval XG_ALREADY_EXISTS 同名解码器已注册（**跨新旧契约**查重）。
 * @retval XG_QUEUE_FULL     注册表已满。
 * @note 进程级注册表；注册后**不得卸载**（避免并发使用中的悬空）。
 */
XgStatus XgI_DrawDecoder_Register(const XgI_DrawDecoderVTable* vtable, void* self);

/**
 * @brief 注册**旧契约**图像解码器（公共面 `XgImage_RegisterDecoder` 的实现）。[INTERNAL]
 * @param[in] vtable 解码器函数表（**静态存储期**：注册表只存指针）。
 * @param[in] self   解码器自身上下文（可为空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      vtable 为空、必填成员为 NULL 或 ABI 版本不匹配。
 * @retval XG_ALREADY_EXISTS 同名解码器已注册。
 * @retval XG_QUEUE_FULL     注册表已满。
 * @note ABI 版本必须等于 `XGUI_ABI_VERSION`（与公共面的既有语义一致）。
 */
XgStatus XgI_DrawDecoder_RegisterLegacy(const XgImageDecoderVTable* vtable, void* self);

/**
 * @brief 取注册表中的解码器数量。[INTERNAL]
 * @return 已注册的解码器数量（含内建）。
 */
uint32_t XgI_DrawDecoder_Count(void);

/**
 * @brief 幂等地注册内建解码器（BMP / PNG）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @note 内建解码器**同名让位**给宿主插件（宿主自带实现 ⇒ 覆盖内建最小实现）。
 */
XgStatus XgI_DrawDecoder_EnsureBuiltins(void);

/**
 * @brief 为输入字节挑选解码器（**宿主插件优先于内建**）。[INTERNAL]
 * @param[in]  data   输入字节（borrowed）。
 * @param[in]  size   输入字节数。
 * @param[out] outRef 选中的解码器（**失败时不写** ⇒ 失败时保持调用方原值）。
 * @return XgStatus 成功返回 XG_OK（outRef 有效）。
 * @retval XG_BAD_PARAM         outRef 为空。
 * @retval XG_UNSUPPORTED       认得该格式但无实现支持（如 JPEG、CgBI）。
 * @retval XG_DRAW_IMAGE_DECODE 无任何解码器认领该字节。
 * @note **失败不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则）：失败出口一律
 *       不碰 outRef。
 */
XgStatus XgI_DrawDecoder_Select(const void* data, size_t size, XgI_DrawDecoderRef* outRef);

/**
 * @brief 就地把直通 RGBA8 预乘（导入侧统一预乘；05 篇 §8.4）。[INTERNAL]
 * @param[in,out] pixels 像素缓冲（直通 RGBA8）。
 * @param[in]     stride  行跨度（字节）。
 * @param[in]     width   宽（像素）。
 * @param[in]     height  高（像素）。
 * @note pixels 为空时**什么都不做**（不崩溃、不写）。
 */
void XgI_DrawDecoder_Premultiply(uint8_t* pixels, int32_t stride, uint32_t width, uint32_t height);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* XGUI_DRAW_INTERNAL_DECODER_H */
