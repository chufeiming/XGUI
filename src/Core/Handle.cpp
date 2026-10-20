/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Handle.cpp
 *  模块:   core（L0 底座） / handle（对象句柄）
 *  职责:   64 位对象句柄的编解码与比较
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      位布局：partition(24) | slot(32) | gen(8)，见 Handle.h。
 *      全部操作是**纯位运算**，无查表、无分配、无锁——句柄是内核最热的值类型，
 *      它出现在每一个 API 签名里，任何额外开销都会被放大到全内核。
 *
 *      世代号占 8 位 ⇒ 同一槽位连续回收 256 次后必须换槽（或强制提升 gen 到 9 位
 *      并重编 ABI）。这条限制写在 Handle.h 的不变量里，不是理论洁癖——
 *      它决定了对象表在极端 churn 下的正确性边界。
 *------------------------------------------------------------------------------
 *  依赖:   core/handle
 *  导出:   XgHandle_Make/AskSlot/AskGen/AskPartition/IsNull/Equal
 *  不变量: 位布局与 Handle.h 的 XG_HANDLE_*_BITS 一致
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#include "XGUI/Core/Handle.h"

namespace {

constexpr uint64_t kSlotMask       = (1ull << XG_HANDLE_SLOT_BITS) - 1ull;
constexpr uint64_t kGenMask        = (1ull << XG_HANDLE_GEN_BITS) - 1ull;
constexpr uint64_t kPartitionMask  = (1ull << XG_HANDLE_PARTITION_BITS) - 1ull;

} // namespace

XgHandle XgHandle_Make(uint32_t slot, uint8_t gen, uint32_t partition) {
    /* 位序（自低位向高位）：gen(0..7) | slot(8..39) | partition(40..63)
     * ⚠ partition 的移位量是 SLOT_BITS + GEN_BITS（=40）而不是 SLOT_BITS——
     *   写成 32 会让分区号压在 slot 的高 8 位上，slot 的低 32 位不再可逆。
     *   本次实测踩中：AskSlot 读回的值被分区号污染。
     *   教训：多字段位打包的移位量必须写成**累加式**（前面的字段宽度之和），
     *   不要写成"下一个字段的宽度"——那只有在前一个字段宽度为 0 时才等价。 */
    const uint64_t h = (static_cast<uint64_t>(partition) & kPartitionMask)
                           << (XG_HANDLE_SLOT_BITS + XG_HANDLE_GEN_BITS) |
                       (static_cast<uint64_t>(slot) & kSlotMask) << XG_HANDLE_GEN_BITS |
                       (static_cast<uint64_t>(gen) & kGenMask);
    return h;
}

uint32_t XgHandle_AskSlot(XgHandle h) {
    return static_cast<uint32_t>((h >> XG_HANDLE_GEN_BITS) & kSlotMask);
}

uint8_t XgHandle_AskGen(XgHandle h) {
    return static_cast<uint8_t>(h & kGenMask);
}

uint32_t XgHandle_AskPartition(XgHandle h) {
    return static_cast<uint32_t>((h >> (XG_HANDLE_SLOT_BITS + XG_HANDLE_GEN_BITS)) & kPartitionMask);
}

bool XgHandle_IsNull(XgHandle h) {
    return h == XG_HANDLE_NULL;
}

bool XgHandle_Equal(XgHandle a, XgHandle b) {
    return a == b;
}
