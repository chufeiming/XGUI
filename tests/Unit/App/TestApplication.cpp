/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestApplication.cpp
 *  模块:   tests（单元测试） / app/application（应用实例）
 *  职责:   App/Application.h 6 个导出的正常/错误/生命周期路径与"单实例"断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **应用实例是进程级单例**：每个用例必须自己创建、自己销毁 ⇒ 否则后面的
 *      用例会撞上 `XG_ALREADY_EXISTS`（用例之间用 `XgI_App_ResetAll` 兜底）。
 *
 *      **负例为何非空转**：每个负例都配**同入口同形状**的正例，并断言
 *      ① 正例确实改变了状态（句柄有效、配置被改写），② 负例**没有**改变状态
 *      （句柄仍无效/配置仍是旧值/代次号未动）。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/application、app/internal/apptypes
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：应用实例测试）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppStore.h"
#include "App/Internal/AppTypes.h"

#include "XGUI/App/Application.h"
#include "XGUI/Core/Status.h"

namespace {

/// 复位 L9 进程级状态（用例之间必须隔离）。
void resetApp() {
    XgI_App_ResetAll();
}

/// 造一份合法的应用配置。
XgAppConfig makeConfig(const char* name) {
    XgAppConfig config;
    memset(&config, 0, sizeof(config));
    config.structSize = static_cast<int32_t>(sizeof(XgAppConfig));
    config.appName = name;
    config.orgName = "XGGUI-Test";
    config.platformName = nullptr;
    config.argc = 0;
    config.reserved = 0;
    return config;
}

}  // namespace

XG_TEST(App, CreateOk) {
    resetApp();
    XgAppConfig config = makeConfig("demo");
    XgApplication app = XG_HANDLE_NULL;
    const XgStatus st = XgApplication_Create(&config, &app);
    CHECK_EQ(st, XG_OK);
    CHECK(app != XG_HANDLE_NULL);  /* 正例：句柄被真正创建 */
    XgAppConfig readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgApplication_AskConfig(app, &readback), XG_OK);
    CHECK(readback.appName != nullptr && strcmp(readback.appName, "demo") == 0);
    CHECK_EQ(readback.structSize, static_cast<int32_t>(sizeof(XgAppConfig)));
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(App, CreateBadStructSize) {
    resetApp();
    XgAppConfig config = makeConfig("demo");
    config.structSize = static_cast<int32_t>(sizeof(XgAppConfig)) + 1;  /* 故意不匹配 */
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_BAD_PARAM);
    CHECK_EQ(app, XG_HANDLE_NULL);  /* 负例：不写输出 */
    /* 同入口同形状的正例：修正 structSize 后同一调用成功 */
    config.structSize = static_cast<int32_t>(sizeof(XgAppConfig));
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    CHECK(app != XG_HANDLE_NULL);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(App, CreateNullOut) {
    resetApp();
    XgAppConfig config = makeConfig("demo");
    CHECK_EQ(XgApplication_Create(&config, nullptr), XG_BAD_PARAM);
    /* 同入口同形状的正例：同一配置 + 合法出参 ⇒ 成功 */
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    CHECK(app != XG_HANDLE_NULL);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(App, CreateDuplicateRejected) {
    resetApp();
    XgAppConfig config = makeConfig("first");
    XgApplication first = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &first), XG_OK);
    XgApplication second = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &second), XG_ALREADY_EXISTS);
    CHECK_EQ(second, XG_HANDLE_NULL);  /* 负例：不写输出 */
    /* 正例：首个实例仍然有效（没有被悄悄替换） */
    XgAppConfig readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgApplication_AskConfig(first, &readback), XG_OK);
    CHECK(readback.appName != nullptr && strcmp(readback.appName, "first") == 0);
    CHECK_EQ(XgApplication_Destroy(first), XG_OK);
}

XG_TEST(App, DestroyStaleHandle) {
    resetApp();
    XgAppConfig config = makeConfig("demo");
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);  /* 正例：首次销毁成功 */
    CHECK_EQ(XgApplication_Destroy(app), XG_STALE_HANDLE);  /* 负例：句柄悬空 */
    XgLoop* loop = nullptr;
    CHECK_EQ(XgApplication_AskLoop(app, &loop), XG_STALE_HANDLE);
    CHECK(loop == nullptr);  /* 负例：不写输出 */
}

XG_TEST(App, AskLoopReturnsLoop) {
    resetApp();
    XgAppConfig config = makeConfig("demo");
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    XgLoop* loop = nullptr;
    CHECK_EQ(XgApplication_AskLoop(app, &loop), XG_OK);
    CHECK(loop != nullptr);  /* 正例：循环被真正创建 */
    /* 负例：出参为空 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgApplication_AskLoop(app, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(App, SetConfigBeforeStart) {
    resetApp();
    XgAppConfig config = makeConfig("before");
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    XgAppConfig updated = makeConfig("after");
    CHECK_EQ(XgApplication_SetConfig(app, &updated), XG_OK);
    XgAppConfig readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgApplication_AskConfig(app, &readback), XG_OK);
    /* 正例：配置真的被改写了 */
    CHECK(readback.appName != nullptr && strcmp(readback.appName, "after") == 0);
    /* 负例：structSize 不匹配 ⇒ 拒绝，且配置保持不变 */
    XgAppConfig broken = makeConfig("broken");
    broken.structSize = 0;
    CHECK_EQ(XgApplication_SetConfig(app, &broken), XG_BAD_PARAM);
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgApplication_AskConfig(app, &readback), XG_OK);
    CHECK(readback.appName != nullptr && strcmp(readback.appName, "after") == 0);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(App, SetConfigNullRejected) {
    resetApp();
    XgAppConfig config = makeConfig("demo");
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    CHECK_EQ(XgApplication_SetConfig(app, nullptr), XG_BAD_PARAM);
    /* 同入口同形状的正例：合法配置生效 */
    XgAppConfig updated = makeConfig("ok");
    CHECK_EQ(XgApplication_SetConfig(app, &updated), XG_OK);
    XgAppConfig readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgApplication_AskConfig(app, &readback), XG_OK);
    CHECK(readback.appName != nullptr && strcmp(readback.appName, "ok") == 0);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(App, SetConfigAfterStartRejected) {
    resetApp();
    XgAppConfig config = makeConfig("before");
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    XgAppConfig updated = makeConfig("after");
    /* 正例：启动前改配置 ⇒ 生效 */
    CHECK_EQ(XgApplication_SetConfig(app, &updated), XG_OK);
    XgAppConfig readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgApplication_AskConfig(app, &readback), XG_OK);
    CHECK(readback.appName != nullptr && strcmp(readback.appName, "after") == 0);

    /* 让应用"启动"：事件循环进入过 XgLoop_Run（退出请求 ⇒ 立即返回） */
    XgLoop* loop = nullptr;
    CHECK_EQ(XgApplication_AskLoop(app, &loop), XG_OK);
    CHECK(loop != nullptr);
    CHECK_EQ(XgLoop_Quit(loop), XG_OK);
    CHECK_EQ(XgLoop_Run(loop), XG_OK);

    /* 负例：启动后改配置 ⇒ **XG_READONLY**（不是 XG_OK："返回成功却不做任何
     * 事"就是伪成功；公共头已把这条写成契约） */
    XgAppConfig late = makeConfig("late");
    CHECK_EQ(XgApplication_SetConfig(app, &late), XG_READONLY);
    /* 状态确实没被改（拒绝而非"无效果地成功"） */
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgApplication_AskConfig(app, &readback), XG_OK);
    CHECK(readback.appName != nullptr && strcmp(readback.appName, "after") == 0);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}

XG_TEST(App, ProcessEventsOk) {
    resetApp();
    XgAppConfig config = makeConfig("demo");
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    CHECK_EQ(XgApplication_ProcessEvents(app), XG_OK);  /* 正例：跑一轮 */
    /* 负例：悬空句柄 */
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
    CHECK_EQ(XgApplication_ProcessEvents(app), XG_STALE_HANDLE);
}

XG_TEST(App, WrongPartitionRejected) {
    resetApp();
    XgAppConfig config = makeConfig("demo");
    XgApplication app = XG_HANDLE_NULL;
    CHECK_EQ(XgApplication_Create(&config, &app), XG_OK);
    /* 负例：别的分区的句柄 ⇒ XG_WRONG_PARTITION（不被当成合法实例） */
    const XgHandle foreign = XgHandle_Make(0u, 1u, 0u);
    CHECK_EQ(XgApplication_AskConfig(foreign, nullptr), XG_BAD_PARAM);
    XgAppConfig readback;
    memset(&readback, 0, sizeof(readback));
    CHECK_EQ(XgApplication_AskConfig(foreign, &readback), XG_WRONG_PARTITION);
    CHECK(readback.appName == nullptr);  /* 负例：不写输出 */
    /* 正例：同入口的合法句柄可用 */
    CHECK_EQ(XgApplication_AskConfig(app, &readback), XG_OK);
    CHECK(readback.appName != nullptr);
    CHECK_EQ(XgApplication_Destroy(app), XG_OK);
}
