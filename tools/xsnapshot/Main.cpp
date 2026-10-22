/*==============================================================================
 *  XGUI — 像素快照台（xsnapshot）/ 入口
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools（引擎配套工具） / xsnapshot（示例层像素黄金快照台） / main
 *  职责:   逐个示例装配 → 离屏渲染 → 产出**文本**像素快照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **它是"控件树 → 像素"的公共入口（`XgWidget_PaintTree`）的第一个真实
 *      使用者**——26 篇 §1"界面进黄金快照"此前无法兑现，正是因为公共面没有这
 *      条通路；现在通了，本台把它用起来。
 *
 *      **为什么基线是文本**：`.gitattributes` 把 `*.png` 交给 Git LFS，而本机
 *      没装 git-lfs ⇒ PNG 基线在本机是 132 字节的指针 ⇒ 门禁恒 SKIPPED（rc=77）
 *      ⇒ "门禁在跑"是假的。⇒ 基线落成**纯文本**（哈希 + 尺寸 + 关键区域统计）：
 *      不走 LFS ⇒ 可入库、可 diff、可评审、可进 ctest ⇒ 门禁**在本机真能判红**。
 *
 *      **样式是宿主的职责**：本台以宿主身份装一张应用层样式表（与 gallery 同
 *      做法）——画出来的是控件在真实宿主下的外观，而不是"空壳控件"。
 *      ⚠ 示例自己尚未装样式（**已登记的跟进项**）⇒ 快照记录的是"引擎默认样式
 *      + 本台宿主底色"下的外观；示例一旦自己装样式，快照会变 ⇒ 门禁会判红 ⇒
 *      **这正是回归网该干的事**。
 *
 *      **用法**：
 *          xgui_examplesnap --out-dir=<目录>            # 六个示例各出一个 .snap
 *          xgui_examplesnap --out-dir=<目录> --app=ribbon
 *          xgui_examplesnap --out-dir=<目录> --fault=textpad:100,200   # 负例验证
 *------------------------------------------------------------------------------
 *  依赖:   Apps.h、Snapshot.h、XGUI 公共面（widget/style）
 *  导出:   main
 *  不变量: 同一输入 ⇒ 同一输出（逐字节一致）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *============================================================================*/
#include "Apps.h"
#include "Snapshot.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Widget.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace xsnap {
bool BuildTextpad(XgWidget* outRoot, XgLayout* outLayout);
bool BuildRibbon(XgWidget* outRoot, XgLayout* outLayout);
bool BuildWordpad(XgWidget* outRoot, XgLayout* outLayout);
bool BuildSheet(XgWidget* outRoot, XgLayout* outLayout);
bool BuildIdeshell(XgWidget* outRoot, XgLayout* outLayout);
bool BuildCodeview(XgWidget* outRoot, XgLayout* outLayout);
}  // namespace xsnap

namespace {

/// 六个示例的入口表（顺序 = 报告顺序 = 基线文件顺序）。
const xsnap::AppEntry kApps[] = {
    {"textpad", &xsnap::BuildTextpad},   {"ribbon", &xsnap::BuildRibbon},
    {"wordpad", &xsnap::BuildWordpad},   {"sheet", &xsnap::BuildSheet},
    {"ideshell", &xsnap::BuildIdeshell}, {"codeview", &xsnap::BuildCodeview},
};

/// 宿主样式表的 Arena（进程级；样式引擎自持表，退出时随 Arena 回收）。
XgArena* gHostStyleArena = nullptr;

/// 装宿主样式（应用层，优先级 100）。
///
/// ⚠ **故意不给 Panel 背景**：面板是**透明容器**（外观由宿主样式给出）——本台
///   把它留成透明 ⇒ 画布上"没被画到"的区域 alpha=0 ⇒ 关键区域统计（每块的
///   非透明像素数）才有信息量（否则根面板一铺满，全图都是同一个数）。
XgStatus InstallHostStyle() {
    if (gHostStyleArena != nullptr) {
        return XG_OK;  /* 幂等 */
    }
    XgStatus st = XgArena_Create(0, &gHostStyleArena);
    if (st != XG_OK) {
        return st;
    }
    static const char kHostStyles[] =
        "Menu { background-color: #eef1f6; border: #b9c0cc; }\n"
        "Toolbar { background-color: #eef1f6; border: #b9c0cc; }\n"
        "StatusBar { background-color: #e4e8f0; }\n"
        "Tabs { background-color: #eef1f6; }\n"
        "Table { background-color: #ffffff; border: #98a0ad; }\n"
        "Tree { background-color: #ffffff; border: #98a0ad; }\n"
        "Edit { background-color: #ffffff; border: #868e9c; }\n"
        "Button { background-color: #dde2ea; border: #a4acba; }\n";
    XgStyleSheet sheet = XG_HANDLE_NULL;
    st = XgStyleSheet_LoadApp(gHostStyleArena, kHostStyles,
                              static_cast<int32_t>(strlen(kHostStyles)), &sheet);
    if (st != XG_OK) {
        (void)XgArena_Destroy(gHostStyleArena);
        gHostStyleArena = nullptr;
        return st;
    }
    return XG_OK;
}

/// 写文本文件（快照基线）。
bool WriteTextFile(const std::string& path, const std::string& text) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(text.data(), 1u, text.size(), file);
    (void)std::fclose(file);
    return written == text.size();
}

void PrintUsage() {
    std::printf(
        "usage: xgui_examplesnap [--out-dir=<dir>] [--app=<name>] [--fault=<app>:<x>,<y>]\n"
        "  --out-dir=<dir>   快照落盘目录（每个示例一个 <name>.snap）\n"
        "  --app=<name>      只跑指定示例（textpad/ribbon/wordpad/sheet/ideshell/codeview）\n"
        "  --fault=<app>[@<控件序号>]:<x>,<y>  **负例验证**：人为改动一个像素\n"
        "                            （不带 @控件序号 = 打在最终画布上；带 = 打在那个\n"
        "                             控件自己那一块上 ⇒ 差异能定位到具体控件）\n");
}

}  // namespace

namespace xsnap {

const AppEntry* AppTable() {
    return kApps;
}

int32_t AppCount() {
    return static_cast<int32_t>(sizeof(kApps) / sizeof(kApps[0]));
}

}  // namespace xsnap

int main(int argc, char** argv) {
    std::string outDir;
    std::string appFilter;
    std::string faultApp;
    int32_t faultX = -1;
    int32_t faultY = -1;
    int32_t faultWidget = -1;
    for (int32_t i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg.rfind("--out-dir=", 0) == 0) {
            outDir = arg.substr(10);
        } else if (arg.rfind("--app=", 0) == 0) {
            appFilter = arg.substr(6);
        } else if (arg.rfind("--fault=", 0) == 0) {
            const std::string spec = arg.substr(8);
            const size_t colon = spec.find(':');
            if (colon == std::string::npos) {
                std::printf("[xsnapshot] --fault 需要 <app>[@<控件序号>]:<x>,<y> 形式\n");
                return 2;
            }
            /* ⚠ **故障点有两种**：`<app>:<x>,<y>` 打在**最终画布**上；
             *   `<app>@<控件序号>:<x>,<y>` 打在**某个控件自己那一块**上
             *   （⇒ 门禁能把差异定位到具体控件）。 */
            std::string target = spec.substr(0, colon);
            const size_t at = target.find('@');
            if (at != std::string::npos) {
                faultWidget = std::atoi(target.substr(at + 1).c_str());
                target = target.substr(0, at);
            }
            faultApp = target;
            const std::string point = spec.substr(colon + 1);
            const size_t comma = point.find(',');
            if (comma == std::string::npos) {
                std::printf("[xsnapshot] --fault 需要 <app>[@<控件序号>]:<x>,<y> 形式\n");
                return 2;
            }
            faultX = std::atoi(point.substr(0, comma).c_str());
            faultY = std::atoi(point.substr(comma + 1).c_str());
        } else if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        } else {
            std::printf("[xsnapshot] 未知参数：%s\n", arg.c_str());
            PrintUsage();
            return 2;
        }
    }
    if (outDir.empty()) {
        std::printf("[xsnapshot] 必须给 --out-dir=<dir>\n");
        PrintUsage();
        return 2;
    }

    const XgStatus styleStatus = InstallHostStyle();
    if (styleStatus != XG_OK) {
        std::printf("[xsnapshot] 宿主样式装载失败（状态码 %d）\n",
                    static_cast<int>(styleStatus));
        return 1;
    }

    int32_t produced = 0;
    int32_t failed = 0;
    for (int32_t i = 0; i < xsnap::AppCount(); ++i) {
        const xsnap::AppEntry& entry = xsnap::AppTable()[i];
        if (!appFilter.empty() && appFilter != entry.name) {
            continue;
        }
        XgWidget root = XG_HANDLE_NULL;
        XgLayout layout = XG_HANDLE_NULL;
        if (!entry.build(&root, &layout)) {
            std::printf("[xsnapshot] %s：装配失败（界面没能装配出来）\n", entry.name);
            ++failed;
            continue;
        }
        const bool inject = (faultApp == entry.name) && faultX >= 0 && faultY >= 0;
        xsnap::Snapshot snapshot;
        const XgStatus st =
            xsnap::RenderTree(root, entry.name, &snapshot, inject ? faultX : -1,
                              inject ? faultY : -1, inject ? faultWidget : -1);
        if (st != XG_OK) {
            std::printf("[xsnapshot] %s：渲染失败（状态码 %d）\n", entry.name,
                        static_cast<int>(st));
            ++failed;
            continue;
        }
        const std::string text = xsnap::Serialize(snapshot);
        const std::string path = outDir + "/" + entry.name + ".snap";
        if (!WriteTextFile(path, text)) {
            std::printf("[xsnapshot] %s：快照落盘失败：%s\n", entry.name, path.c_str());
            ++failed;
            continue;
        }
        std::printf("[xsnapshot] %s：画布 %dx%d，控件 %d，参与 %d，跳过 %d，"
                    "内容像素 %lld，hash %s\n",
                    entry.name, snapshot.width, snapshot.height,
                    static_cast<int>(snapshot.widgets.size()),
                    static_cast<int>(snapshot.widgets.size()),
                    static_cast<int>(snapshot.skipped.size()),
                    static_cast<long long>(snapshot.contentPixels), snapshot.hash.c_str());
        ++produced;
    }

    if (failed > 0) {
        std::printf("[xsnapshot] 汇总：产出 %d，失败 %d\n", produced, failed);
        return 1;
    }
    std::printf("[xsnapshot] 汇总：产出 %d，失败 0\n", produced);
    return 0;
}
