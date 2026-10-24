/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestShellE0OutParam.cpp
 *  模块:   tests（单元测试） / shell（L8 窗口外壳）/ E0 失败契约
 *  职责:   L8「失败不写出参（E0 通则）」的契约钉子测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      本文件钉住 **E0 通则**（AGENTS §3.2 / 01 篇 §6）：**普通失败必须不写出参**
 *      —— 失败时出参**逐字节**保持调用方传入的原样。判据是「逐字节未变」，**不是**
 *      「出参等于某个默认值」：后者正是缺陷本身的形态（把出参置 0 / 置哨兵来冒充
 *      "不写出参"）⇒ 用它当判据会让**缺陷自己满足判据**（AGENTS §3.3）
 *      ⇒ 判据必须用出参的**原始字节**与调用前逐字节 memcmp 比对。
 *
 *      **覆盖的入口**：`XgI_ShellPolicy_ApplyLayout`（层内导出）—— 自绘标题栏布局
 *      协商。平台不允许自绘时它返回 `XG_UNSUPPORTED`（MILD 级降级：**已降级为原生
 *      装饰**）⇒ 失败路径**不得**写 `*effective`；降级结果只落在**内部**策略状态
 *      上（`effectiveDecor` / `hasLayout`），由成功出口对外报。
 *      ⚠ 私有头 `Shell/Internal/ShellPolicy.h` 已明写 `@param[out] effective …
 *      （失败时不写）` ⇒ 旧实现与头冲突 ⇒ 按 E0 修实现（头不动）。
 *
 *      **每个用例都是"负例 ＋ 同形正例"**：负例断言失败后出参逐字节未变；正例用同一
 *      入口、同一参数形状走成功路径并断言**出参确实被写了**。正例是判据的**鉴别力
 *      证明** —— 没有它，"出参未变"可能只是因为函数压根不写（恒真）。哨兵值刻意
 *      **不等于**缺陷会写的值（否则"未变"恒真 ⇒ 判据无牙）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（shell 层公共头 ＋ shell/internal 白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-E0-2B：外壳层 1 处的 E0 契约钉子 ＋ 逐字节量具自检）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Shell/Internal/ShellBackend.h"
#include "Shell/Internal/ShellPolicy.h"
#include "Shell/Internal/ShellStore.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Shell/Shell.h"
#include "XGUI/Shell/TitleBar.h"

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

/* ── 哨兵值（**必须不是**缺陷实现会写的那个值） ─────────────────────────── */

/// 缺陷实现（降级路径）在失败时写 `XG_SHELL_DECOR_NATIVE`；成功路径写
/// `XG_SHELL_DECOR_NONE` ⇒ 哨兵取 `XG_SHELL_DECOR_DEFAULT`（与两者皆不同）。
const XgShellDecor kEffectiveSentinel = XG_SHELL_DECOR_DEFAULT;

/// 复位 L8 进程级状态（用例之间必须隔离）。
void resetShell() {
    XgI_Shell_ResetAll();
}

/// 造一个"平台窗口"句柄（L1 的窗口 API 尚为桩 ⇒ 句柄是不透明令牌）。
XgWindow makeWindow(uint32_t token) {
    return XgHandle_Make(token, 1u, 3u);
}

/// 造一份合法的自绘标题栏布局。
XgTitleBarLayout makeLayout() {
    XgTitleBarLayout layout;
    memset(&layout, 0, sizeof(layout));
    layout.structSize = static_cast<int32_t>(sizeof(XgTitleBarLayout));
    layout.buttonOrder[0] = XG_TITLEBAR_MINIMIZE;
    layout.buttonOrder[1] = XG_TITLEBAR_MAXIMIZE;
    layout.buttonOrder[2] = XG_TITLEBAR_CLOSE;
    layout.buttonSize = 30;
    layout.reserved = 0;
    return layout;
}

/// 装饰能力提供者：**恒拒绝**自绘标题栏（模拟 Wayland 这类平台）。
bool denySelfDraw(void* user) {
    (void)user;
    return false;
}

/// 装饰能力提供者：**允许**自绘标题栏。
bool allowSelfDraw(void* user) {
    (void)user;
    return true;
}

}  // namespace

/* ── XgI_ShellPolicy_ApplyLayout ───────────────────────────────────────── */

XG_TEST(ShellE0, ApplyLayoutKeepsEffectiveOnUnsupported) {
    resetShell();
    XgI_Shell_SetDecorProvider(denySelfDraw, nullptr);

    const XgWindow window = makeWindow(61u);
    const XgTitleBarLayout layout = makeLayout();

    /* 负例：平台不允许自绘 ⇒ XG_UNSUPPORTED ⇒ **不写** `*effective`。 */
    XgShellDecor effective = kEffectiveSentinel;
    const OutSnapshot<XgShellDecor> snap(effective);
    CHECK_EQ(XgI_ShellPolicy_ApplyLayout(window, &layout, &effective),
             static_cast<long long>(XG_UNSUPPORTED));
    CHECK(snap.unchanged(effective));  /* 逐字节未变（缺陷实现会写 NATIVE） */
    CHECK_EQ(effective, static_cast<long long>(kEffectiveSentinel));

    resetShell();
}

XG_TEST(ShellE0, ApplyLayoutWritesEffectiveOnSuccess) {
    resetShell();
    XgI_Shell_SetDecorProvider(allowSelfDraw, nullptr);

    const XgWindow window = makeWindow(62u);
    const XgTitleBarLayout layout = makeLayout();

    /* 同形正例：平台允许自绘 ⇒ 成功路径**确实写出**协商结果。 */
    XgShellDecor effective = kEffectiveSentinel;
    const OutSnapshot<XgShellDecor> snap(effective);
    CHECK_EQ(XgI_ShellPolicy_ApplyLayout(window, &layout, &effective),
             static_cast<long long>(XG_OK));
    CHECK(snap.changed(effective));  /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK_EQ(effective, static_cast<long long>(XG_SHELL_DECOR_NONE));

    resetShell();
}

/* ── 量具自检：逐字节比对本身必须能分辨"写了 / 没写" ────────────────────── */

XG_TEST(ShellE0, ByteCompareDetectsChange) {
    /* ★ 没有这一条，"出参未变"可能只是**量具恒真**（比对器坏了也判绿）⇒
     *   这里对**已改**的缓冲区做一次比对，必须报告"变了" ⇒ 量具有鉴别力。 */
    XgShellDecor value = kEffectiveSentinel;
    const OutSnapshot<XgShellDecor> snap(value);
    CHECK(snap.unchanged(value));   /* 没动 ⇒ 报"未变" */
    CHECK(!snap.changed(value));    /* 没动 ⇒ 不得报"变了" */
    value = XG_SHELL_DECOR_NATIVE;  /* 改成缺陷实现会写的那个值 */
    CHECK(!snap.unchanged(value));  /* 动了 ⇒ 必须报"变了" */
    CHECK(snap.changed(value));
}
