/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Handle.h
 *  模块:   core（L0 底座） / handle（对象句柄）
 *  职责:   64 位对象句柄编解码与悬空判定
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **句柄而非指针**：对象生命周期由对象表（Store）掌握，外部只持句柄。
 *      指针外泄会让"删除后仍可访问"变成未定义行为；句柄把悬空变成可判定的错误
 *      （XG_STALE_HANDLE），这是工业内核对上层最基本的诚实。
 *
 *      **世代号（gen）是 ABA 防护**：槽位回收复用后 gen++，旧句柄必然失配。
 *      没有 gen 的话，删除控件 A 再新建控件 B 复用槽位，上层持有的"A"会静默变成 B
 *      ——在 GUI 里这等价于"点击到了另一个按钮"，是极难排查的现场故障。
 *
 *      **分区号内嵌**：跨分区引用在最底层即被拦截（XG_WRONG_PARTITION），
 *      不依赖上层自律。
 *      线程号不内嵌的原因：句柄位数预算已满（24+32+8=64），且线程亲和违例
 *      是可查询的状态而非句柄有效性问题——把"对象存在"与"当前线程可否
 *      访问"混进同一个字��，会让"对象是活的但我在错的线程"无法表达。
 *      故线程亲和由对象表单独记录，访问时返回 XG_WRONG_THREAD。
 *------------------------------------------------------------------------------
 *  依赖:   core/status
 *  导出:   XgHandle、XgHandle_Make/AskSlot/AskGen/AskPartition/IsNull/Equal
 *  不变量: slot 32 位、gen 8 位、partition 24 位；0 为无效句柄
 *  线程:   immutable（纯位运算）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *      2026-10-23  rev2  「说明」4→3 段：合并「分区号内嵌」与「线程号不内嵌的原因」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_CORE_HANDLE_H
#define XGUI_CORE_HANDLE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 对象句柄：partition(24) | slot(32) | gen(8)
/// 语义：对象的稳定标识；槽位回收后 gen 递增使旧句柄失效（ABA 防护）
typedef uint64_t XgHandle;

/// 空句柄：解引用路径应先判此值
#define XG_HANDLE_NULL ((XgHandle)0)

/// 位布局常量（属 ABI：改动即破坏旧插件与存档）
#define XG_HANDLE_SLOT_BITS       32  ///< 槽位位宽（约 42 亿对象/分区）
#define XG_HANDLE_GEN_BITS         8  ///< 世代号位宽（256 次回收后强制换槽）
#define XG_HANDLE_PARTITION_BITS  24  ///< 分区号位宽（约 1600 万分区）

/// 类型化句柄别名（底层类型完全一致，编译期零开销）
/// 作用：让签名自解释（XgWidget 而非 XgHandle），并在误传时提高可读性。
/// ⚠ 别名之间**不构成类型安全**（C 的限制）；误传由运行期类校验拦截，
///    返回 XG_BAD_PARAM，不构成内存安全问题。
typedef XgHandle XgObject;     ///< 通用对象句柄
typedef XgHandle XgWidget;     ///< 控件句柄
typedef XgHandle XgWindow;     ///< 窗口句柄
typedef XgHandle XgSurface;    ///< 绘制表面句柄
typedef XgHandle XgFont;       ///< 字体句柄
typedef XgHandle XgImage;      ///< 图像句柄
typedef XgHandle XgTexture;    ///< 纹理句柄
typedef XgHandle XgPainter;    ///< 绘制器句柄
typedef XgHandle XgLayout;     ///< 布局器句柄
typedef XgHandle XgStyleSheet; ///< 样式表句柄
typedef XgHandle XgCursor;     ///< 光标句柄
typedef XgHandle XgImeContext; ///< 输入法上下文句柄
typedef XgHandle XgAccessible; ///< 可访问对象句柄
typedef XgHandle XgApplication;///< 应用实例句柄（L9；别名置于此处以免下层反向依赖 L9）

/**
 * @brief 组装对象句柄（按 partition|slot|gen 位布局）。[INTERNAL]
 * @param[in] slot      对象表槽位。
 * @param[in] gen       世代号（回收复用时递增）。
 * @param[in] partition 所属分区号。
 * @return 组装后的 XgHandle。
 * @note 不做合法性校验，仅供对象表内部使用；调用方应使用对象表提供的创建接口。
 * @warning 位布局属于 ABI，调用方禁止自行位运算（布局演进会静默破坏上层）。
 * @see XgHandle_AskSlot()
 */
XgHandle XgHandle_Make(uint32_t slot, uint8_t gen, uint32_t partition);

/**
 * @brief 取句柄槽位。[STABLE]
 * @param[in] h 句柄。
 * @return 槽位号。
 * @see XgHandle_Make()
 */
uint32_t XgHandle_AskSlot(XgHandle h);

/**
 * @brief 取句柄世代号。[STABLE]
 * @param[in] h 句柄。
 * @return 世代号（8 位）。
 * @note 世代号是 ABA 防护的关键：槽位回收复用后必然失配。
 * @see XgHandle_Equal()
 */
uint8_t XgHandle_AskGen(XgHandle h);

/**
 * @brief 取句柄所属分区号。[STABLE]
 * @param[in] h 句柄。
 * @return 分区号。
 * @note 跨分区引用在解引用路径即被判为 XG_WRONG_PARTITION。
 * @see XG_WRONG_PARTITION
 */
uint32_t XgHandle_AskPartition(XgHandle h);

/**
 * @brief 判断是否空句柄。[STABLE]
 * @param[in] h 句柄。
 * @return true 表示空句柄。
 * @see XG_HANDLE_NULL
 */
bool XgHandle_IsNull(XgHandle h);

/**
 * @brief 句柄全等比较（含世代号）。[STABLE]
 * @param[in] a 句柄甲。
 * @param[in] b 句柄乙。
 * @return true 表示同一对象的同一世代。
 * @note 含 gen 比较：删除后槽位复用产生的新句柄与旧句柄不相等。
 * @warning 禁止改用槽位比较（会丢失 ABA 防护，导致"指向了别的对象"）。
 * @see XgHandle_AskGen()
 */
bool XgHandle_Equal(XgHandle a, XgHandle b);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_CORE_HANDLE_H */
