/*==============================================================================
 *  XGUI — 像素快照台（xsnapshot）/ 自足 SHA-256
 *------------------------------------------------------------------------------
 *  文件:   Sha256.cpp
 *  模块:   tools（引擎配套工具） / xsnapshot（示例层像素黄金快照台） / sha256
 *  职责:   SHA-256 的最小实现（FIPS 180-4）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      标准算法逐条实现，**不做任何"聪明"优化**——快照基线的哈希必须与
 *      任何标准实现逐位一致，否则基线无法与外部工具对拍。
 *------------------------------------------------------------------------------
 *  依赖:   Sha256.h
 *  导出:   xsnap::Sha256
 *  不变量: 同输入 ⇒ 同摘要（无随机性、无时间、无地址依赖）
 *  线程:   纯函数（无共享状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *============================================================================*/
#include "Sha256.h"

#include <string.h>

namespace xsnap {
namespace {

/// 轮常量（FIPS 180-4 §4.2.2）。
const uint32_t kK[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

/// 右循环。
uint32_t rotr(uint32_t value, uint32_t bits) {
    return (value >> bits) | (value << (32u - bits));
}

}  // namespace

Sha256::Sha256() : length_(0u), buffered_(0u) {
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
    memset(buffer_, 0, sizeof(buffer_));
}

void Sha256::Compress(const uint8_t block[64]) {
    uint32_t w[64];
    for (uint32_t i = 0u; i < 16u; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4u + 0u]) << 24) |
               (static_cast<uint32_t>(block[i * 4u + 1u]) << 16) |
               (static_cast<uint32_t>(block[i * 4u + 2u]) << 8) |
               static_cast<uint32_t>(block[i * 4u + 3u]);
    }
    for (uint32_t i = 16u; i < 64u; ++i) {
        const uint32_t s0 = rotr(w[i - 15u], 7u) ^ rotr(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        const uint32_t s1 = rotr(w[i - 2u], 17u) ^ rotr(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];
    for (uint32_t i = 0u; i < 64u; ++i) {
        const uint32_t s1 = rotr(e, 6u) ^ rotr(e, 11u) ^ rotr(e, 25u);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + s1 + ch + kK[i] + w[i];
        const uint32_t s0 = rotr(a, 2u) ^ rotr(a, 13u) ^ rotr(a, 22u);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::Update(const void* data, size_t bytes) {
    const uint8_t* input = static_cast<const uint8_t*>(data);
    length_ += static_cast<uint64_t>(bytes);
    while (bytes > 0u) {
        const size_t room = 64u - buffered_;
        const size_t take = (bytes < room) ? bytes : room;
        memcpy(buffer_ + buffered_, input, take);
        buffered_ += take;
        input += take;
        bytes -= take;
        if (buffered_ == 64u) {
            Compress(buffer_);
            buffered_ = 0u;
        }
    }
}

void Sha256::Finish(uint8_t out[32]) {
    const uint64_t bits = length_ * 8u;
    uint8_t pad = 0x80u;
    Update(&pad, 1u);
    pad = 0x00u;
    while (buffered_ != 56u) {
        Update(&pad, 1u);
    }
    uint8_t tail[8];
    for (uint32_t i = 0u; i < 8u; ++i) {
        tail[i] = static_cast<uint8_t>((bits >> (56u - 8u * i)) & 0xFFu);
    }
    /* ⚠ 长度字段不能再计入 length_ ⇒ 直接写进缓冲区并压缩。 */
    memcpy(buffer_ + 56u, tail, 8u);
    Compress(buffer_);
    buffered_ = 0u;
    for (uint32_t i = 0u; i < 8u; ++i) {
        out[i * 4u + 0u] = static_cast<uint8_t>((state_[i] >> 24) & 0xFFu);
        out[i * 4u + 1u] = static_cast<uint8_t>((state_[i] >> 16) & 0xFFu);
        out[i * 4u + 2u] = static_cast<uint8_t>((state_[i] >> 8) & 0xFFu);
        out[i * 4u + 3u] = static_cast<uint8_t>(state_[i] & 0xFFu);
    }
}

std::string Sha256::Hex() {
    uint8_t digest[32];
    Finish(digest);
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64u);
    for (uint32_t i = 0u; i < 32u; ++i) {
        out.push_back(kHex[(digest[i] >> 4) & 0x0Fu]);
        out.push_back(kHex[digest[i] & 0x0Fu]);
    }
    return out;
}

}  // namespace xsnap
