/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Application.cpp
 *  模块:   app（L9 应用与扩展） / application（应用实例）
 *  职责:   App/Application.h 全部导出：应用实例的创建/销毁、配置、循环与事件泵
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **应用实例是 GUI 对象的根**：实例持有事件循环与资源表（25 篇 §6.1），
 *      上层只经 `XgApplication` 拿循环、配置与资源，不直接触碰 `XgLoop` 的
 *      内部——这保证"一个应用 = 一个确定的循环"。单实例约束：同一进程内只
 *      允许一个活动应用实例。第二次创建返回 `XG_ALREADY_EXISTS` 而非默默替换
 *      ——默默替换会让旧实例的窗口全部变成悬空，而症状出现在很晚之后。
 *      **作用域登记通道在实例建成之后绑定**（`XgI_AppScope_BindPublicScope`）：**本进程内
 *      首次创建**的应用实例是根对象，不参与作用域失效；此后创建的实例若在活动作用域内
 *      创建，**参与**作用域失效（残差已登记：作用域退出时其槽位与事件循环一并释放，
 *      宿主句柄随即悬空 ⇒ 宿主**不得**在活动作用域内创建第二个应用实例）。
 *
 *      **不代劳平台初始化**：`XgApplication_Create` 的契约错误码里没有任何
 *      平台段错误码（只有 XG_BAD_PARAM / XG_ALREADY_EXISTS / XG_OOM）⇒ 平台
 *      初始化不是本导出的职责。L1 的 `XgPlatform_Initialize` 是进程级单例，
 *      由宿主在创建应用实例之前调用；应用实例只记录首选后端名
 *      （`XgAppConfig.platformName`）并在 `XgApplication_AskConfig` 中回显。
 *      "仍有窗口存活"的落点：窗口是 L1 平台的对象，而 L1 公共面没有"枚举活
 *      窗口"的导出 ⇒ L9 看不到窗口。本层改用它自己真的拥有的子对象判据：
 *      已挂载的资源包（应用实例拥有资源表，25 篇 §6.1）⇒ 还有资源包挂着时
 *      销毁应用实例返回 `XG_IN_USE`。窗口侧的缺口见交付报告。
 *
 *      **配置在启动后冻结**：`XgApplication_SetConfig` 只在应用启动前有效；
 *      启动后（事件循环进入过 `XgLoop_Run`）修改被拒绝（`XG_READONLY`），
 *      而不是"返回成功但无效果"——后者是伪成功。线程亲和：应用实例绑定创建
 *      线程；其它线程访问其接口返回 `XG_WRONG_THREAD`（公共头的不变量行：
 *      亲和线程恒为创建线程）。**实例持有事件循环，循环空闲时驱动应用帧循环**：
 *      创建实例时给循环挂上层内帧钩子（`XgI_AppFrame_Hook`）⇒ 循环空闲的那一轮
 *      会跑一帧（求解 → 回写 → 绘制，见 AppFrame.cpp）⇒ "布局求解 → 几何回写 →
 *      绘制"第一次有了**生产调用方**（缺口 D-16）；未挂载帧图时钩子空转。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/appscope、app/internal/appstore、app/internal/apptypes、
 *          app/application、app/loop、core/handle、core/thread
 *  导出:   XgApplication_Create/Destroy/AskLoop/AskConfig/SetConfig/ProcessEvents
 *  不变量: 进程内至多一个活动应用实例；应用实例的亲和线程恒为创建线程；
 *          应用实例持有且只持有一个事件循环
 *  线程:   thread-affine（对象绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：应用实例）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-23  rev3  创建实例时给事件循环挂上层内帧钩子 ⇒ 循环空闲时驱动
 *                      应用帧循环（求解→回写→绘制；缺口 D-16 的生产调用方）
 *      2026-10-24  rev4  **作用域登记通道的生产接线**：应用实例建成之后调用
 *                      `XgI_AppScope_BindPublicScope()`（零转型绑公共面
 *                      `XgScope_Register`）⇒ L9 对象参与作用域失效
 *      2026-10-24  rev5  **措辞限定**（T4 整改 C2）：两处"根对象"表述改成**有条件**
 *                      陈述——只对**本进程内首次创建**的实例成立；此后创建的实例若在
 *                      活动作用域内创建则**参与**作用域失效（残差已登记）。
 *                      ⚠ **仅注释**；逻辑未动。
 *============================================================================*/
#include "App/Internal/AppScope.h"
#include "App/Internal/AppStore.h"
#include "App/Internal/AppTypes.h"

#include <string.h>

#include "XGUI/App/Application.h"
#include "XGUI/App/Loop.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Thread.h"

namespace {

/// 解析应用实例并校验线程亲和（**调用方须已持有层内互斥量**）。
XgStatus resolveApp(XgHandle app, XgAppSlot** out) {
    const XgStatus st = XgI_AppStore_Resolve(app, XG_APP_OBJ_APPLICATION, out);
    if (st != XG_OK) {
        return st;
    }
    if ((*out)->affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    return XG_OK;
}

}  // namespace

XgStatus XgApplication_Create(const XgAppConfig* config, XgApplication* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (config != nullptr && config->structSize != static_cast<int32_t>(sizeof(XgAppConfig))) {
        return XG_BAD_PARAM;
    }

    XgI_App_Lock();
    XgStatus st = XG_OK;
    if (XgI_AppStore_CountKind(XG_APP_OBJ_APPLICATION) > 0u) {
        st = XG_ALREADY_EXISTS;  /* 单实例约束：不默默替换 */
        XgI_App_Unlock();
        return st;
    }

    XgHandle handle = XG_HANDLE_NULL;
    st = XgI_AppStore_Create(XG_APP_OBJ_APPLICATION, &handle);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    XgAppSlot* slot = nullptr;
    st = XgI_AppStore_Resolve(handle, XG_APP_OBJ_APPLICATION, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }

    XgLoop* loop = nullptr;
    st = XgLoop_Create(&loop);
    if (st != XG_OK) {
        XgI_AppStore_Destroy(handle);
        XgI_App_Unlock();
        return st;
    }
    slot->loop = loop;
    /* 挂上**层内帧钩子** ⇒ 事件循环空闲时会驱动应用帧循环（求解→回写→绘制）。
     * 钩子的上下文是应用实例句柄；未挂载帧图时钩子返回 XG_NOT_FOUND（空转）。 */
    loop->frameHook = XgI_AppFrame_Hook;
    loop->frameUser = handle;

    if (config != nullptr) {
        slot->config = *config;
    } else {
        memset(&slot->config, 0, sizeof(slot->config));
    }
    slot->config.structSize = static_cast<int32_t>(sizeof(XgAppConfig));
    slot->config.reserved = 0;

    /* ★ **生产接线**（L9 与 L7 的唯一差异）：把作用域登记通道绑到**公共面**
     *   `XgScope_Register`（**零转型**：通道类型与公共面逐字同签名）。
     *   绑定放在**实例建成之后** ⇒ **本进程内首次创建**的应用实例是根对象，不参与作用域
     *   失效（否则宿主会拿到一个悬空的应用句柄且无处销账）；此后创建的实例若在**活动
     *   作用域**内创建，则**参与**作用域失效（作用域退出 ⇒ 对象被销毁 ⇒ 句柄解析返回
     *   `XG_STALE_HANDLE`，见 10 篇 §4.2 / F-17）。⚠ **残差已登记**：作用域退出时其槽位
     *   与事件循环一并释放 ⇒ 宿主句柄随即悬空 ⇒ 宿主**不得**在活动作用域内创建第二个
     *   应用实例。 */
    XgI_AppScope_BindPublicScope();

    *out = handle;
    XgI_App_Unlock();
    return XG_OK;
}

XgStatus XgApplication_Destroy(XgApplication app) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveApp(app, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    /* 资源表里还有挂载中的包 ⇒ 应用实例不能销毁（先卸载） */
    if (XgI_AppMount_Count() > 0u) {
        XgI_App_Unlock();
        return XG_IN_USE;
    }
    /* 销毁槽位会连带释放实例持有的事件循环与配置副本 */
    const XgStatus dst = XgI_AppStore_Destroy(app);
    XgI_App_Unlock();
    return dst;
}

XgStatus XgApplication_AskLoop(XgApplication app, XgLoop** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK && slot->loop == nullptr) {
        st = XG_NOT_FOUND;  /* 实例没有循环（理论上不可达：创建时必建） */
    }
    if (st == XG_OK) {
        *out = slot->loop;
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgApplication_AskConfig(XgApplication app, XgAppConfig* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK) {
        *out = slot->config;
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgApplication_SetConfig(XgApplication app, const XgAppConfig* config) {
    if (config == nullptr) {
        return XG_BAD_PARAM;
    }
    if (config->structSize != static_cast<int32_t>(sizeof(XgAppConfig))) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK) {
        if (slot->loop != nullptr && slot->loop->started) {
            st = XG_READONLY;  /* 启动后配置冻结：拒绝而不是"无效果" */
        } else {
            slot->config = *config;
            slot->config.structSize = static_cast<int32_t>(sizeof(XgAppConfig));
            slot->config.reserved = 0;
        }
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgApplication_ProcessEvents(XgApplication app) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK && slot->loop == nullptr) {
        st = XG_NOT_FOUND;
    }
    if (st == XG_OK) {
        /* 等价于对 AskLoop 取到的循环调用 XgLoop_ProcessOnce（不等待） */
        st = XgLoop_ProcessOnce(slot->loop, 0, nullptr);
    }
    XgI_App_Unlock();
    return st;
}

/* ── 层内：区域变更通知（把变更事件投进应用实例的事件循环） ─────────────── */
XgStatus XgI_App_NotifyLocaleChanged(XgLocale locale, uint64_t generation) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = XgI_AppStore_FindKind(XG_APP_OBJ_APPLICATION, &slot);
    if (st == XG_OK) {
        XgEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = XG_EVENT_PROPERTY_CHANGED;
        ev.flags = XG_EVENT_FLAG_SYNTHETIC;
        ev.target = slot->handle;
        ev.origin = locale;
        ev.serial = slot->eventSerial + 1u;
        slot->eventSerial = ev.serial;
        ev.u.bytes[0] = static_cast<uint8_t>(generation & 0xFFu);
        st = XgI_Loop_Post(slot->loop, &ev);
    }
    XgI_App_Unlock();
    return st;
}
