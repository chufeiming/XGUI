/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzTarget.h
 *  模块:   tests（模糊测试） / targets（靶子统一入口）
 *  职责:   五个靶子的统一接口声明与共享引擎夹具（驱动层与靶子层之间的契约）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **靶子接口是"观测 → 判定"两段式**，不是"跑一下不崩就算过"：
 *      ① 靶子从引擎读回一组**可观测量**（状态码 / 出参 / 资源用量 / 轨迹计数）；
 *      ② 判定函数（纯函数）检查这组观测量是否满足该靶子的**不变量**。
 *      两段拆开的理由：**只有这样判据才能被证伪**——负例可以拿一份"伪造的
 *      观测"直接喂给判定函数，证明它**会红**（若判定与观测焊在一起，
 *      "断言会不会咬"就只能靠"等引擎真的出 bug"来回答 ⇒ 那是不可证伪的）。
 *
 *      **共享夹具由驱动层持有**（`FuzzContext`）⇒ 靶子层不持有任何静态可变
 *      状态（禁静态全局可变状态，见 17 篇）。
 *
 *      **解析器靶子（2026-10-23）**：L3 落地了 TrueType 解析器
 *      （`src/Text/Internal/FontEngine.h`），入口 `xgui::text::TrueTypeFace::open()`；
 *      L2 落地了自研 PNG 编解码器（`src/Draw/Internal/PngCodec.h`），入口
 *      `XgI_DrawPng_Decode()`；L9 落地了资源包解析器（`src/App/Resource.cpp` 的
 *      `parseBundle()`，格式 `XGUIBUNDLE1`）。三者的**字节级装载入口都在层内**
 *      （公共面只有只读查询 / 插件式解码器表 / **按路径**的 `XgResource_Open`）
 *      ⇒ 这三个靶子**白盒调用层内入口**。其中资源包那一条是**公共头已承诺、
 *      却曾无人 fuzz 兑现**的安全契约（`include/XGUI/App/Resource.h` 明写
 *      "资源包是不可信输入……限额检查必须在分配之前"）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、Common/FuzzCommon.h
 *  导出:   namespace fuzz { FuzzContext, TargetApi, StyleTarget, ImageTarget,
 *                          TextTarget, LayoutTarget, EventTarget, FontTarget,
 *                          PngTarget, BundleTarget }
 *  不变量: 每个靶子的判定函数对"合法观测"恒不报红，对"伪造违规观测"恒报红
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（五个靶子的统一入口与共享夹具）
 *      2026-10-23  rev2  补两个解析器靶子（字体 / PNG）：白盒调用层内入口
 *============================================================================*/
#ifndef XGUI_TESTS_FUZZ_TARGETS_FUZZTARGET_H
#define XGUI_TESTS_FUZZ_TARGETS_FUZZTARGET_H

#include <cstddef>
#include <cstdint>
#include <string>

#include "Common/FuzzCommon.h"

#include "XGUI/Core/Handle.h"
#include "XGUI/Text/FontDb.h"
#include "XGUI/Text/TextLayout.h"
#include "XGUI/Widget/Widget.h"

namespace fuzz {

/// 跨靶子共享的引擎夹具（**由驱动层创建与销毁** ⇒ 靶子层无静态可变状态）。
struct FuzzContext {
    XgWidget      widget = XG_HANDLE_NULL;  ///< 真实控件（样式编译用；空句柄 = 不可用）
    XgFontDb*     fontDb = nullptr;         ///< 字体库（内建字体兜底）
    XgTextLayout* textLayout = nullptr;     ///< 排版器
    XgFontDesc    fontDesc = {};            ///< 排版用字体描述（内建字体）
    XgHandle      eventTarget = XG_HANDLE_NULL; ///< 事件靶子（已登记处理器的句柄）
    uint32_t      handleSeq = 0u;           ///< 假句柄槽位分配器（单调递增 ⇒ 句柄两两不同）
    /// 靶子可写的**工作目录**（资源包靶子要把载荷落成文件再按路径打开）。
    ///
    /// ⚠ 默认 `"."`（当前目录）⇒ ctest 的工作目录是构建目录 ⇒ 可写。
    /// ⚠ **报告里只出现 basename**：绝对路径跨机器不一致 ⇒ 会破坏"输出可逐
    ///   字节比对"的确定性承诺。
    std::string workDir = ".";
};

/// 创建共享夹具。
///
/// @param[out] ctx 夹具。
/// @return true 表示夹具可用（控件 + 事件靶子；字体能力缺失不致命）。
bool CreateFuzzContext(FuzzContext* ctx);

/// 销毁共享夹具（与 CreateFuzzContext 成对）。
///
/// @param[in,out] ctx 夹具。
void DestroyFuzzContext(FuzzContext* ctx);

/// 靶子统一入口（驱动层只认这五个成员 ⇒ 换靶子不改驱动）。
///
/// **流水线**：种子文件字节 →（decodeSeed）→ **载荷** →（变异）→ 载荷'
/// →（run）→ 引擎 → 观测 → 判定。
/// 变异作用在**载荷**上（不是文件字节）⇒ 二进制种子（hex 文本）与结构化
/// 种子（文本图）能用同一套变异与同一套"已应用"自检。
struct TargetApi {
    const char* name;       ///< 靶子名（报告里出现）
    const char* seedDir;    ///< 语料子目录名
    const char* seedSuffix; ///< 语料文件后缀（含点）
    /// 把种子文件解码成**载荷**（= 待变异的东西）。
    ///
    /// @param[in]  fileBytes 种子文件字节。
    /// @param[in]  fileSize  字节数。
    /// @param[out] payload   载荷。
    /// @return false 表示该种子不可用（解码失败 ⇒ 计入 decodeRejected）。
    bool (*decodeSeed)(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* payload);
    /// 由载荷执行一次（构造引擎输入 → 跑引擎 → 读回观测 → 判定）。
    ///
    /// @note 载荷本身不可解析时（本靶子的"解码失败"）⇒ 计入 `decodeRejected`
    ///       并**不**调用引擎 ⇒ 这不是判据报红。
    void (*run)(FuzzContext* ctx, const uint8_t* payload, size_t size, CaseStats* st,
                Violation* v, uint64_t* fingerprint);
    /// **靶子专属**变异（可空 ⇒ 只用通用变异）。
    ///
    /// @param[in,out] payload 载荷（就地变异）。
    /// @param[in]     rng    随机源。
    /// @param[out]    kind   实际使用的变异种类。
    /// @param[out]    mark   变异留痕。
    /// @return true 表示载荷确实被改动。
    bool (*mutate)(std::vector<uint8_t>* payload, Rng* rng, Mutation* kind, MutationMark* mark);
    /// **负例（合成对照）**：用一份"已知违规"的伪造观测证明判定函数**会红**。
    ///
    /// @param[out] v 违规记录（报红时填）。
    /// @return true 表示判定函数确实报红了（= 判据有判别力）。
    bool (*negativeControl)(Violation* v);
    /// **引擎级正负例**：在**真实引擎**上造一对"同形"的样本——一个**必须被拒**
    /// （如超限选择器、成环约束图、超限额图像、溢出队列），一个**必须被接受**
    /// ⇒ 证明判据在真引擎上会咬，且不是"一律报错"。
    ///
    /// @param[in]  ctx       共享夹具。
    /// @param[out] report    人类可读的说明（失败时写明哪一条不符）。
    /// @param[in]  reportCap 缓冲容量。
    /// @return true 表示全部符合预期。
    bool (*selfCheck)(FuzzContext* ctx, char* report, size_t reportCap);
};

/// 样式表解析器靶子。
const TargetApi* StyleTarget();
/// 图像解码器靶子。
const TargetApi* ImageTarget();
/// 文本整形器靶子。
const TargetApi* TextTarget();
/// 布局求解器靶子。
const TargetApi* LayoutTarget();
/// 事件序列靶子。
const TargetApi* EventTarget();
/// **TrueType 字体解析器靶子**（白盒调用层内 `TrueTypeFace::open()`）。
const TargetApi* FontTarget();
/// **PNG 解码器靶子**（白盒调用层内 `XgI_DrawPng_Decode()`）。
const TargetApi* PngTarget();
/// **资源包解析器靶子**（白盒调用层内 `parseBundle()`；`XGUIBUNDLE1` 文本格式）。
const TargetApi* BundleTarget();

#if defined(XGUI_FUZZ_LIBFUZZER)
/// libFuzzer 入口的进程级上下文（**登记例外**：入口签名无用户数据参数）。
FuzzContext& LibFuzzerContext();
#endif

}  // namespace fuzz

#endif /* XGUI_TESTS_FUZZ_TARGETS_FUZZTARGET_H */
