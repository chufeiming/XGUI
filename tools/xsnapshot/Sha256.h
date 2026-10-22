/*==============================================================================
 *  XGUI — 像素快照台（xsnapshot）/ 自足 SHA-256
 *------------------------------------------------------------------------------
 *  文件:   Sha256.h
 *  模块:   tools（引擎配套工具） / xsnapshot（示例层像素黄金快照台） / sha256
 *  职责:   提供一份**自足**的 SHA-256（无第三方依赖）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么自带实现**：核心层的"零第三方运行时依赖"原则（01 篇 §8）同样
 *      适用于本台——快照基线要能入库、能评审、能跨机比对，就不能依赖某个
 *      机器上恰好装了的 hash 工具。SHA-256 是标准算法（FIPS 180-4），此处是
 *      一份最小实现，**输出与 `sha256sum` 逐位一致**（本台自测里有对拍）。
 *
 *      **为什么基线用文本而不是 PNG**：见 tools/xsnapshot/README.md——PNG 走
 *      Git LFS，本机没装 git-lfs ⇒ PNG 基线恒为 132 字节指针 ⇒ 门禁恒
 *      SKIPPED。文本基线不走 LFS ⇒ 可入库、可 diff、可评审、可进 ctest。
 *------------------------------------------------------------------------------
 *  依赖:   无（仅 C++ 标准库）
 *  导出:   xsnap::Sha256
 *  不变量: 输出为 32 字节摘要；Hex() 输出 64 个小写十六进制字符
 *  线程:   纯函数（无共享状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *============================================================================*/
#ifndef XGUI_TOOLS_XSNAPSHOT_SHA256_H
#define XGUI_TOOLS_XSNAPSHOT_SHA256_H

#include <stddef.h>
#include <stdint.h>

#include <string>

namespace xsnap {

/// SHA-256 摘要器（增量喂数据 ⇒ 出 32 字节摘要）。
class Sha256 {
public:
    Sha256();

    /// 喂入一段数据。
    void Update(const void* data, size_t bytes);

    /// 收尾并取摘要（**不可重复调用**；重复调用会返回同一结果）。
    void Finish(uint8_t out[32]);

    /// 收尾并取十六进制摘要（64 个小写字符）。
    std::string Hex();

private:
    void Compress(const uint8_t block[64]);

    uint32_t state_[8];
    uint64_t length_;
    uint8_t buffer_[64];
    size_t buffered_;
};

}  // namespace xsnap

#endif /* XGUI_TOOLS_XSNAPSHOT_SHA256_H */
