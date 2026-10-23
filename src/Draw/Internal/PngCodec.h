/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PngCodec.h
 *  模块:   draw（L2 绘制与几何） / internal（PNG 编解码）
 *  职责:   L2 内置 PNG 编解码器的层内接口：探测 / 头部解析 / 解码 / 编码 + 失败诊断
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **全仓唯一的 PNG 编解码实现住在 L2**：自研 inflate（RFC 1951 的 stored /
 *      fixed-Huffman / dynamic-Huffman 三种块）+ CRC32 + PNG 五种行滤波 + Adam7
 *      隔行；**零第三方依赖**（禁 zlib/libpng——核心层"零第三方运行时依赖"是
 *      01 篇 §1 的硬约束）。示例层的 ImageIO 已收敛为**薄转发器**（同一份实现）。
 *
 *      **限额必须前置**（12 篇 §2.2）：本接口的检查顺序固定为 字节数 → 头部声明
 *      尺寸 → 像素总数 → 单边长度 → 才分配。"声明 1e9×1e9 的 PNG"只有几十 KB，
 *      字节限额拦不住 ⇒ 头部闸门必须先于任何按声明尺寸的分配生效，否则 4 EiB
 *      缓冲在检查之前就已经 OOM。
 *
 *      **失败必须给出字节偏移**（12 篇 §3）：chunk 级错误给**文件内绝对偏移**；
 *      压缩流内错误给**流内偏移**（相对首个 IDAT 数据区起点）并同时换算出文件内
 *      位置——两个口径都给出，调用方不必猜。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、draw/image（仅允许向下依赖）
 *  导出:   XgI_DrawPngError、XgI_DrawPngDiag、XgI_DrawPng_*
 *  不变量: 解码输出恒为**直通（非预乘）** RGBA8、stride >= width*4；
 *          超限路径**零分配**；失败时主出参不写
 *  线程:   reentrant（无共享可变状态；缓冲由调用方持有）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（把 examples/Support/ImageIO.cpp 的 PNG 实现收敛进 L2）
 *============================================================================*/
#ifndef XGUI_DRAW_INTERNAL_PNGCODEC_H
#define XGUI_DRAW_INTERNAL_PNGCODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Image.h"

#ifdef __cplusplus
extern "C" {
#endif

/// PNG 解码失败分类（**层内**分类；到公共错误码的映射由调用方决定）。
typedef enum XgI_DrawPngError {
    XG_I_DRAW_PNG_OK = 0,              ///< 成功
    XG_I_DRAW_PNG_BAD_SIGNATURE = 1,   ///< 不是 PNG（签名不符）
    XG_I_DRAW_PNG_BAD_CHUNK = 2,       ///< chunk 结构非法（长度越界 / 类型非法）
    XG_I_DRAW_PNG_BAD_HEADER = 3,      ///< IHDR 非法（长度 / 尺寸 / 缺 PLTE）
    XG_I_DRAW_PNG_UNSUPPORTED = 4,     ///< 合法但本实现不支持（位深/色彩类型/APNG/CgBI）
    XG_I_DRAW_PNG_BAD_DATA = 5,        ///< IDAT 的 zlib 流损坏 / 调色板索引越界
    XG_I_DRAW_PNG_LIMIT = 6,           ///< 超出限额（**分配前**拒绝）
    XG_I_DRAW_PNG_TRUNCATED = 7,       ///< 数据被截断（含 IEND 缺失）
    XG_I_DRAW_PNG_CRC_MISMATCH = 8     ///< chunk 的 CRC32 与内容不符
} XgI_DrawPngError;

/// 解码诊断（失败时给出**字节偏移**；12 篇 §3）。
typedef struct XgI_DrawPngDiag {
    XgI_DrawPngError error;        ///< 失败分类（成功时为 XG_I_DRAW_PNG_OK）
    size_t           fileOffset;   ///< 文件内**绝对**偏移（chunk 级错误的位置）
    size_t           streamOffset; ///< 压缩流内偏移（仅 inStream 为真时有意义）
    bool             inStream;     ///< 真 ⇒ 错误发生在压缩流内（streamOffset 有效）
} XgI_DrawPngDiag;

/**
 * @brief 探测输入字节是否为 PNG。[INTERNAL]
 * @param[in]  data      输入字节（borrowed）。
 * @param[in]  size      输入字节数。
 * @param[out] outFormat 探测到的格式（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM         data/outFormat 为空。
 * @retval XG_DRAW_IMAGE_DECODE 不是 PNG（签名不符 / 长度不足）。
 * @note CgBI（Apple 变体）返回 XG_UNSUPPORTED（**明确不支持**，不伪成功）。
 */
XgStatus XgI_DrawPng_Probe(const void* data, size_t size, XgImageFormat* outFormat);

/**
 * @brief 解析 PNG 头部（IHDR）：尺寸 / 色彩类型 / 有无 alpha。[INTERNAL]
 * @param[in]  data    输入字节（borrowed）。
 * @param[in]  size    输入字节数。
 * @param[out] outInfo 头部信息（失败时不写）。
 * @param[out] outDiag 失败诊断（可空；失败时写出错误分类与字节偏移）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM         data/outInfo 为空。
 * @retval XG_DRAW_IMAGE_DECODE 结构非法（签名 / chunk / IHDR / 截断 / CRC）。
 * @retval XG_UNSUPPORTED       合法但不支持（位深 / 色彩类型 / APNG / CgBI）。
 * @note **零分配**：本函数只读头部，不做任何按输入值决定的分配。
 */
XgStatus XgI_DrawPng_DecodeHeader(const void* data, size_t size, XgImageInfo* outInfo,
                                   XgI_DrawPngDiag* outDiag);

/**
 * @brief 解码 PNG 像素到**直通（非预乘）** RGBA8 缓冲。[INTERNAL]
 * @param[in]  data    输入字节（borrowed）。
 * @param[in]  size    输入字节数。
 * @param[in]  limits  限额（为空表示用默认值）。
 * @param[out] outPixels 像素缓冲（RGBA8；stride 字节一行）。
 * @param[in]  stride  像素缓冲的行跨度（字节；必须 >= width*4）。
 * @param[in]  width   缓冲宽度（必须与文件声明一致）。
 * @param[in]  height  缓冲高度（必须与文件声明一致）。
 * @param[out] outDiag 失败诊断（可空；失败时写出错误分类与字节偏移）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM         参数非法（空指针 / stride 不足 / 尺寸不符）。
 * @retval XG_DRAW_IMAGE_LIMIT  超出限额（**分配之前**拒绝，零分配）。
 * @retval XG_DRAW_IMAGE_DECODE 解码失败（结构非法 / 数据损坏 / 截断 / CRC 不符）。
 * @retval XG_UNSUPPORTED       合法但不支持（位深 / 色彩类型 / APNG / CgBI）。
 * @retval XG_OOM               内存不足。
 * @note **限额检查顺序固定**：字节数 → 头部声明尺寸 → 像素总数 → 单边长度 → 分配。
 * @note 输出为**直通**（非预乘）RGBA8；预乘由导入侧完成（05 篇 §8.4）。
 */
XgStatus XgI_DrawPng_Decode(const void* data, size_t size, const XgDecodeLimits* limits,
                             uint8_t* outPixels, int32_t stride, uint32_t width, uint32_t height,
                             XgI_DrawPngDiag* outDiag);

/**
 * @brief 计算 PNG 编码产物的**精确**长度。[INTERNAL]
 * @param[in]  width   宽（像素，> 0）。
 * @param[in]  height  高（像素，> 0）。
 * @param[out] outSize 产物字节数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM 参数非法（宽高非正 / outSize 为空）。
 * @retval XG_OVERFLOW 尺寸过大（长度溢出）。
 */
XgStatus XgI_DrawPng_EncodedSize(int32_t width, int32_t height, size_t* outSize);

/**
 * @brief 编码为 PNG（8 位 RGBA、非隔行、stored deflate）。[INTERNAL]
 * @param[in]  width       宽（像素，> 0）。
 * @param[in]  height      高（像素，> 0）。
 * @param[in]  rgba        像素数据（长度 = width*height*4，直通 RGBA）。
 * @param[out] outBytes    产物缓冲（容量必须 >= XgI_DrawPng_EncodedSize 的结果）。
 * @param[in]  outCapacity outBytes 的容量（字节）。
 * @param[out] outLen      实际写入长度（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM 参数非法。
 * @retval XG_OOM       容量不足。
 * @note 产物**逐字节可复现**（stored deflate ⇒ 编码器不会算错 CRC）。
 */
XgStatus XgI_DrawPng_Encode(int32_t width, int32_t height, const uint8_t* rgba,
                             uint8_t* outBytes, size_t outCapacity, size_t* outLen);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* XGUI_DRAW_INTERNAL_PNGCODEC_H */
