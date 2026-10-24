/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   InputDevice.h
 *  模块:   platform（L1 平台抽象） / inputdevice（输入设备描述与热插拔）
 *  职责:   原始输入设备的枚举、描述与热插拔代次
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L1 回答"这台机器有什么"，L5 回答"这些设备在做什么"**：L1 枚举键鼠、
 *      触摸屏、笔等**原始设备**并给出稳定设备号与热插拔代次；L5（03 篇 §8.1）
 *      负责把原始事件翻译成平台无关语义（键位映射、按键状态机、触摸点身份、
 *      手势）。把两者混在一层，会让 L5 依赖 L1 的具体实现，违反"差异只在一处"
 *      （00 篇 §3 判据 2）。
 *
 *      **设备号不复用**：与线程号同理（10 篇 §2），OS 的设备标识会被复用；
 *      若内核用平台原生 id 记录设备，上一个设备拔出后新设备拿到同一 id，就会
 *      "继承"旧设备的状态。内核的 id 由单调计数器分配。
 *
 *      **热插拔靠代次号而非事件**：设备集合变化时递增 generation；上层比对
 *      代次即可作废缓存的设备表，不必逐个比对设备列表。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   XgDeviceType、XG_DEVICE_*、XG_INPUT_DEVICE_CAP_*、
 *          XgInputDeviceInfo、XgInputDevice、XgInputDevice_AskCount/AskInfo/
 *          AskGeneration
 *  不变量: 设备号在进程生命周期内不复用；设备类型不超出 XgDeviceType 取值域
 *  线程:   ctx-confined（设备表属平台线程；查询为只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L1 平台抽象）
 *      2026-10-24  rev2  「导出」字段订正：删除冗余虚构类型 `XgInputDeviceCaps`
 *                      （真实能力位宏族 `XG_INPUT_DEVICE_CAP_*` 已在列）
 *============================================================================*/
#ifndef XGUI_PLATFORM_INPUTDEVICE_H
#define XGUI_PLATFORM_INPUTDEVICE_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 设备类型（值即 ABI，只追加不复用） ─────────────────────────────────── */
#define XG_DEVICE_UNKNOWN  0u  ///< 未知设备
#define XG_DEVICE_KEYBOARD 1u  ///< 键盘
#define XG_DEVICE_POINTER  2u  ///< 指针设备（鼠标/触控板/轨迹球）
#define XG_DEVICE_TOUCH    3u  ///< 触摸屏
#define XG_DEVICE_PEN      4u  ///< 数位笔
#define XG_DEVICE_TABLET   5u  ///< 数位板（无指针语义）
#define XG_DEVICE_IME      6u  ///< 输入法上下文（非物理设备）

/// 输入设备类型（值即 ABI，只追加不复用）
typedef enum XgDeviceType {
    XG_DEV_UNKNOWN  = XG_DEVICE_UNKNOWN,  ///< 未知设备
    XG_DEV_KEYBOARD = XG_DEVICE_KEYBOARD, ///< 键盘
    XG_DEV_POINTER  = XG_DEVICE_POINTER,  ///< 指针设备
    XG_DEV_TOUCH    = XG_DEVICE_TOUCH,    ///< 触摸屏
    XG_DEV_PEN      = XG_DEVICE_PEN,      ///< 数位笔
    XG_DEV_TABLET   = XG_DEVICE_TABLET,   ///< 数位板
    XG_DEV_IME      = XG_DEVICE_IME       ///< 输入法上下文
} XgDeviceType;

/* ── 设备能力位（值即 ABI，只追加不复用） ───────────────────────────────── */
#define XG_INPUT_DEVICE_CAP_HOTPLUG    0x00000001u  ///< 支持热插拔
#define XG_INPUT_DEVICE_CAP_PRESSURE   0x00000002u  ///< 支持压感
#define XG_INPUT_DEVICE_CAP_TILT       0x00000004u  ///< 支持倾斜
#define XG_INPUT_DEVICE_CAP_MULTITOUCH 0x00000008u  ///< 支持多点触控
#define XG_INPUT_DEVICE_CAP_WHEEL      0x00000010u  ///< 支持滚轮
#define XG_INPUT_DEVICE_CAP_REPEAT     0x00000020u  ///< 支持按键自动重复
#define XG_INPUT_DEVICE_CAP_SLEEP      0x00000040u  ///< 设备可休眠

/// 输入设备描述（一次性快照）
typedef struct XgInputDeviceInfo {
    uint32_t id;             ///< 设备号（进程内唯一且不复用）
    uint32_t type;           ///< 设备类型（XgDeviceType 之一）
    uint32_t capabilities;   ///< 能力位（XG_INPUT_DEVICE_CAP_*）
    uint8_t  isHotPluggable; ///< 是否支持热插拔（0/1）
    uint8_t  _pad[3];        ///< 显式填充（保持 8 字节对齐）
    char     name[64];       ///< 设备名（UTF-8，NUL 结尾；无名字时为空串）
} XgInputDeviceInfo;

/// 输入设备句柄（类型化别名；底层为 XgHandle，误传由运行期类校验拦截）
typedef XgHandle XgInputDevice;

/**
 * @brief 查询输入设备数量。[STABLE]
 * @param[out] n 设备数量（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM n 为空。
 * @note 数量随热插拔变化；配合 XgInputDevice_AskGeneration 判断是否过期。
 */
XgStatus XgInputDevice_AskCount(int32_t* n);

/**
 * @brief 查询第 index 个输入设备的信息。[STABLE]
 * @param[in]  index 设备序号（0 起）。
 * @param[out] out   设备信息（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_RANGE     index 越界。
 * @note 返回的是**快照**；热插拔后须重新查询。
 */
XgStatus XgInputDevice_AskInfo(int32_t index, XgInputDeviceInfo* out);

/**
 * @brief 查询输入设备表代次。[STABLE]
 * @param[out] gen 代次号（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 设备集合不变时代次恒定；热插拔后递增，上层据此作废设备表缓存。
 */
XgStatus XgInputDevice_AskGeneration(uint64_t* gen);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_PLATFORM_INPUTDEVICE_H */
