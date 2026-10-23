/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   NoSanitizeEnum.h
 *  模块:   tests（测试框架） / sanitizer
 *  职责:   "故意造越界枚举值"的测试辅助代码的**局部** UBSan 豁免宏
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **越界枚举值是被测行为本身**：C++ 规定枚举对象**只能**持值域内的值 ⇒
 *      "给枚举传一个越界值"在纯 C++ 里**本身就是 UB** ⇒ 该 UB 不是缺陷，而是
 *      **被测契约**（"越界输入必须被拒"）的载体。而公共面是纯 C ABI（C 侧可以
 *      传任意整数）⇒ 这条契约**必须**能被测到 ⇒ 只能**局部**豁免，不能全局屏蔽。
 *
 *      **只豁免"产生并传递该值"的那段代码**：`XGUI_TEST_NO_SANITIZE_ENUM` 标在
 *      **造越界值的辅助函数**上（不是整个用例、更不是整个文件）⇒ 其它断言仍受
 *      UBSan 全量保护。先例：`tests/Unit/Widget/Controls/Basic/TestSlider.cpp`、
 *      `TestEdit.cpp`、`TestToggle.cpp`（同款宏）与 `TestScroll.cpp`、
 *      `TestImage.cpp`、`TestDataView.cpp`（直接写属性）。
 *
 *      ⚠ **不得**用它豁免与越界枚举**无关**的代码，也**不得**用
 *      `-fno-sanitize=enum` 之类的编译开关屏蔽整类检查。
 *------------------------------------------------------------------------------
 *  依赖:   无（测试框架自包含）
 *  导出:   XGUI_TEST_NO_SANITIZE_ENUM
 *  不变量: 只在 GCC/Clang 下展开为 `no_sanitize("undefined")` 属性；其它编译器为空
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（D-24：把散落在各测试文件里的局部豁免宏收敛到框架层）
 *============================================================================*/
#ifndef XGUI_TESTS_FRAMEWORK_NOSANITIZEENUM_H
#define XGUI_TESTS_FRAMEWORK_NOSANITIZEENUM_H

/// **局部**关闭 UBSan 的 undefined 组（含 enum 越界检查）的编译属性。
///
/// ⚠ 只能用在"**故意**造越界枚举值并把它传出去"的辅助函数上（理由见文件头「说明」）。
#if defined(__GNUC__)
#define XGUI_TEST_NO_SANITIZE_ENUM __attribute__((no_sanitize("undefined")))
#else
#define XGUI_TEST_NO_SANITIZE_ENUM
#endif

#endif /* XGUI_TESTS_FRAMEWORK_NOSANITIZEENUM_H */
