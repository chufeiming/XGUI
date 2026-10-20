/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   InputDevice.cpp
 *  模块:   platform（L1 平台抽象） / inputdevice（原始设备枚举）
 *  职责:   输入设备数量、设备信息与热插拔代次查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L1 回答"这台机器有什么"，L5 回答"这些设备在做什么"**：L1 只枚举
 *      键鼠、触摸、笔等**原始设备**并给出稳定设备号与热插拔代次；键位映射、
 *      按键状态机、触摸点身份属 L5（03 篇 §8.1）。把两者混在一层，会让 L5
 *      依赖 L1 的具体实现，违反"差异只在一处"（00 篇 §3 判据 2）。
 *
 *      **无设备是合法状态，不是错误**：离屏/无显示环境（本批次的后端）本就没有
 *      输入设备。故设备数为 0、代次为 0、按下标查询返回 `XG_RANGE`——上层
 *      据此知道"这台机器没有输入设备"，而不是"平台坏了"。
 *
 *      **设备号不复用**：OS 的设备标识会被复用；内核的 id 由单调计数器分配，
 *      避免"新设备继承旧设备状态"（03 篇 §8）。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/status
 *  导出:   XgInputDevice_AskCount/AskInfo/AskGeneration
 *  不变量: 设备号在进程生命周期内不复用；设备表代次在集合不变时恒定
 *  线程:   ctx-confined（设备表属平台线程；查询为只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：输入设备层）
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

namespace {

/* 设备表代次（设备集合变化时递增；本批次恒为 0） */
uint64_t gDeviceGeneration = 0u;

} // namespace

XgStatus XgInputDevice_AskCount(int32_t* n) {
    if (n == nullptr) {
        return XG_BAD_PARAM;
    }
    *n = 0;  /* 离屏/无显示环境没有输入设备 */
    return XG_OK;
}

XgStatus XgInputDevice_AskInfo(int32_t index, XgInputDeviceInfo* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    (void)index;
    return XG_RANGE;  /* 无设备：任何下标都越界 */
}

XgStatus XgInputDevice_AskGeneration(uint64_t* gen) {
    if (gen == nullptr) {
        return XG_BAD_PARAM;
    }
    *gen = gDeviceGeneration;
    return XG_OK;
}
