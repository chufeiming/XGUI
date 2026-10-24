/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestBackendE0OutParam.cpp
 *  模块:   tests（单元测试） / render（E0 失败契约）
 *  职责:   L4 渲染层「失败不写出参（E0 通则）」的契约钉子测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      本文件钉住的是 **E0 通则**（AGENTS §3.2 / 01 篇 §6）：**普通失败必须不写
 *      出参** —— 失败时出参**逐字节**保持调用方传入的原样。E0 的判据是「逐字节
 *      未变」，**不是**「出参等于某个默认值」：后者正是缺陷本身的形态（把出参置
 *      0 来冒充"不写出参"）⇒ 用它当判据会让**缺陷自己满足判据**（AGENTS §3.3）
 *      ⇒ 判据必须用出参的**原始字节**与调用前逐字节 memcmp 比对。
 *
 *      **覆盖的入口**：`XgBackend_QueryCaps`。它的失败触发点是 `resolveBackend`
 *      （句柄解析）⇒ 三条失败路径都要钉住：XG_BAD_PARAM（空句柄）、
 *      XG_WRONG_PARTITION（分区不符）、XG_STALE_HANDLE（后端已销毁 ⇒ 句柄悬空）。
 *      缺陷形态正是"入口 `*caps = 0u;` 写在解析之前" ⇒ 解析失败时出参已被置 0。
 *
 *      **每个用例都是"负例 ＋ 同形正例"**：负例断言失败后出参逐字节未变；正例用
 *      同一入口、同一参数形状走成功路径并断言**出参确实被写了**（写前/写后两份
 *      字节快照 memcmp）。正例是判据的**鉴别力证明** —— 没有它，"出参未变"可能
 *      只是因为函数压根不写（恒真）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（render 层公共头 ＋ core/handle、core/mem、core/status ＋
 *                     render/internal/rasterizer（后端创建入口为层内入口））
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-P0：E0 族 4 处 P0 遗漏中的渲染侧 1 处钉子
 *                       ＋ 逐字节量具自检）
 *      2026-10-24  rev2  **用例改名**（去重名）：`ByteCompareDetectsChange` ⇒
 *                       `BackendCapsByteCompareDetectsChange`——本例的自证对象是
 *                       **`XgBackendCaps`（8 字节结构体）**的出参快照，与 Widget 侧
 *                       uint32 快照那条**不是同一条用例**（断言对象与取值都不同）
 *                       ⇒ 改名，不删断言、不改语义
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Render/Internal/Rasterizer.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/Backend.h"

namespace {

/// 出参快照：保存出参的**原始字节**（不复制结构体 ⇒ 逐字节精确）。
template <typename T>
class OutSnapshot {
public:
    explicit OutSnapshot(const T& value) { memcpy(bytes_, &value, sizeof(T)); }
    /// 失败后调用：出参是否与调用前**逐字节相同**。
    bool unchanged(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) == 0;
    }
    /// 成功路径后调用：出参是否与调用前**逐字节不同**（证明"确实被写了"）。
    bool changed(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) != 0;
    }

private:
    unsigned char bytes_[sizeof(T)];
};

/// 哨兵值（**必须不是**缺陷实现会写的那个值：缺陷实现失败时写 `*caps = 0u`）
/// ⇒ 哨兵取全 1 字节，任何"写 0"都会被逐字节比对抓住。
const XgBackendCaps kCapsSentinel = 0xDEADBEEFDEADBEEFull;

/// 分区号不是渲染分区 ⇒ 解析即 XG_WRONG_PARTITION（第二条失败路径）。
XgHandle wrongPartitionHandle() { return XgHandle_Make(1u, 1u, 0x00FFu); }

}  // namespace

XG_TEST(FailContractE0, BackendQueryCapsKeepsOutParamOnBadHandle) {
    /* 失败路径 ①：空句柄 ⇒ 解析失败 ⇒ XG_BAD_PARAM。 */
    XgBackendCaps caps = kCapsSentinel;
    const OutSnapshot<XgBackendCaps> snap(caps);
    CHECK_EQ(XgBackend_QueryCaps(XG_HANDLE_NULL, &caps), XG_BAD_PARAM);
    CHECK(snap.unchanged(caps));

    /* 失败路径 ②：分区不符 ⇒ 解析失败 ⇒ XG_WRONG_PARTITION。 */
    XgBackendCaps caps2 = kCapsSentinel;
    const OutSnapshot<XgBackendCaps> snap2(caps2);
    CHECK_EQ(XgBackend_QueryCaps(wrongPartitionHandle(), &caps2), XG_WRONG_PARTITION);
    CHECK(snap2.unchanged(caps2));

    /* 失败路径 ③：后端已销毁 ⇒ 句柄悬空 ⇒ XG_STALE_HANDLE。 */
    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
    XgBackendCaps caps3 = kCapsSentinel;
    const OutSnapshot<XgBackendCaps> snap3(caps3);
    CHECK_EQ(XgBackend_QueryCaps(backend, &caps3), XG_STALE_HANDLE);
    CHECK(snap3.unchanged(caps3));
}

XG_TEST(FailContractE0, BackendQueryCapsWritesOutParamOnSuccess) {
    /* 正例：有效后端 ⇒ 成功路径确实写出能力位（逐字节对比 ⇒ 不依赖具体取值）。 */
    XgHandle backend = XG_HANDLE_NULL;
    CHECK_EQ(XgRenderBackend_Create(&backend), XG_OK);
    XgBackendCaps caps = kCapsSentinel;
    const OutSnapshot<XgBackendCaps> snapOk(caps);
    CHECK_EQ(XgBackend_QueryCaps(backend, &caps), XG_OK);
    CHECK(snapOk.changed(caps));
    CHECK((caps & XG_BACKEND_CAP_BLEND_ALL) != 0u);
    CHECK_EQ(XgRenderBackend_Destroy(backend), XG_OK);
}

/* ── 量具自检：逐字节比对本身必须能分辨"写了 / 没写" ────────────────────── */

XG_TEST(FailContractE0, BackendCapsByteCompareDetectsChange) {
    /* ★ 没有这一条，"出参未变"可能只是**量具恒真**（比对器坏了也判绿）⇒
     *   这里对**已改**的缓冲区做一次比对，必须报告"变了" ⇒ 量具有鉴别力。 */
    XgBackendCaps buf = kCapsSentinel;
    const OutSnapshot<XgBackendCaps> snap(buf);
    CHECK(snap.unchanged(buf));       /* 没动 ⇒ 报"未变" */
    CHECK(!snap.changed(buf));        /* 没动 ⇒ 不得报"变了" */
    buf = 0xDEADBEEFDEADBEEEull;      /* 改一个字节 */
    CHECK(!snap.unchanged(buf));      /* 动了 ⇒ 必须报"变了"（量具有鉴别力） */
    CHECK(snap.changed(buf));
}
