//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   FileIO.h
//  模块:   examples/support（支撑层） / fileio（文件读写）
//  职责:   字节读写、目录列举、路径拼接
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **支撑层不是内核的一部分**：本目录的代码只被 examples/ 链接，
//      **不进 include/XGUI/**、**不链接进核心库**。核心层的"零第三方运行时
//      依赖"原则（01 篇 §8）因此保持成立。
//
//      **限额前置**：读取前先查文件大小，超过上限直接拒绝——**不做
//      "先分配再检查"**（12 篇 §2.2 的纪律：限额必须在分配之前）。
//
//      **不做路径逃逸检查**：示例的路径全部来自使用者自己，不是不可信输入。
//      若某天示例要处理外部路径，须在此处补齐逃逸检查。
//------------------------------------------------------------------------------
#ifndef XGUI_EXAMPLES_SUPPORT_FILEIO_H
#define XGUI_EXAMPLES_SUPPORT_FILEIO_H

#include <cstdint>
#include <string>
#include <vector>

namespace xgsupport {

/// 文件读取的默认上限（字节）
constexpr int64_t kMaxFileBytes = 64ll * 1024ll * 1024ll;

/// 文件读取的结果。
enum class IoStatus {
    Ok = 0,        ///< 成功
    NotFound,      ///< 文件不存在
    AccessDenied,  ///< 权限不足
    TooLarge,      ///< 超过限额
    IoFailed,      ///< 其它 I/O 错误
};

/// 取 IoStatus 的稳定文本（诊断用）。
const char* IoStatusText(IoStatus st);

/// 拼接路径分隔符（跨平台）。
std::string PathJoin(const std::string& dir, const std::string& name);

/// 取路径的文件名部分（去掉目录）。
std::string PathBaseName(const std::string& path);

/// 取路径的目录部分（无目录则返回空串）。
std::string PathDirName(const std::string& path);

/// 取路径的扩展名（含点，如 ".txt"；无扩展名则空串）。
std::string PathExtension(const std::string& path);

/// 判断路径是否存在（是文件或目录）。
bool PathExists(const std::string& path);

/// 判断路径是否为目录。
bool PathIsDirectory(const std::string& path);

/// 取文件大小（字节）；不存在返回 -1。
int64_t FileSize(const std::string& path);

/// 读取整个文件为字节序列。
///
/// 限额在**分配之前**检查：先 stat 取大小，超限直接返回 TooLarge。
IoStatus FileReadAll(const std::string& path, std::vector<uint8_t>& out);

/// 读取整个文件为字符串（不做编码转换）。
IoStatus FileReadText(const std::string& path, std::string& out);

/// 原子写入：先写临时文件，成功后改名覆盖。
///
/// 原子性很重要：直接截断写入时，进程崩溃会留下**半截文件**，
/// 而用户看到的是"文件被清空了"——这比写失败严重得多。
IoStatus FileWriteAll(const std::string& path, const uint8_t* data, size_t size);

/// 原子写入字符串。
IoStatus FileWriteText(const std::string& path, const std::string& text);

/// 删除文件。
IoStatus FileRemove(const std::string& path);

/// 列举目录下的条目（不含 "." 与 ".."；按名字排序）。
///
/// @param[out] out 条目名（不含路径前缀）。
IoStatus DirList(const std::string& dir, std::vector<std::string>& out);

} // namespace xgsupport

#endif // XGUI_EXAMPLES_SUPPORT_FILEIO_H
