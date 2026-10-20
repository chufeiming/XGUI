//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   FileIO.cpp
//  模块:   examples/support（支撑层） / fileio（文件读写）
//  职责:   字节读写、目录列举、路径拼接的实现
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **限额在分配之前检查**：FileReadAll 先 stat 取大小，超限直接拒绝，
//      绝不"先按声明大小分配再检查"——那正是解码炸弹的成因（12 篇 §2.2）。
//
//      **原子写**：先写 "<path>.tmp-<pid>"，成功后再 rename 覆盖。rename 在
//      同一文件系统内是原子的 ⇒ 不会出现"写到一半的半截文件"。
//------------------------------------------------------------------------------
#include "FileIO.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#if defined(_WIN32)
#  include <direct.h>
#  include <io.h>
#  include <process.h>
#  include <sys/stat.h>
#  define XG_SEP '\\'
#else
#  include <dirent.h>
#  include <sys/stat.h>
#  include <unistd.h>
#  define XG_SEP '/'
#endif

namespace xgsupport {
namespace {

/// 平台相关的 stat 包装。
IoStatus StatPath(const std::string& path, bool& isDir, int64_t& size) {
#if defined(_WIN32)
    struct _stat64 st{};
    if (_stat64(path.c_str(), &st) != 0) {
        return IoStatus::NotFound;
    }
    isDir = (st.st_mode & _S_IFDIR) != 0;
    size = static_cast<int64_t>(st.st_size);
#else
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
        return IoStatus::NotFound;
    }
    isDir = S_ISDIR(st.st_mode);
    size = static_cast<int64_t>(st.st_size);
#endif
    return IoStatus::Ok;
}

/// 取当前进程 id（用于临时文件名）。
long ProcessId() {
#if defined(_WIN32)
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}

} // namespace

const char* IoStatusText(IoStatus st) {
    switch (st) {
        case IoStatus::Ok:           return "Ok";
        case IoStatus::NotFound:     return "NotFound";
        case IoStatus::AccessDenied: return "AccessDenied";
        case IoStatus::TooLarge:     return "TooLarge";
        case IoStatus::IoFailed:     return "IoFailed";
        default:                     return "Unknown";
    }
}

std::string PathJoin(const std::string& dir, const std::string& name) {
    if (dir.empty()) {
        return name;
    }
    if (name.empty()) {
        return dir;
    }
    const char last = dir[dir.size() - 1];
    if (last == '/' || last == '\\') {
        return dir + name;
    }
    std::string out = dir;
    out.push_back(XG_SEP);
    out += name;
    return out;
}

std::string PathBaseName(const std::string& path) {
    const size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return path;
    }
    return path.substr(pos + 1);
}

std::string PathDirName(const std::string& path) {
    const size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return std::string();
    }
    if (pos == 0) {
        return std::string(1, path[0]);
    }
    return path.substr(0, pos);
}

std::string PathExtension(const std::string& path) {
    const std::string base = PathBaseName(path);
    const size_t dot = base.find_last_of('.');
    if (dot == std::string::npos || dot == 0) {
        return std::string();
    }
    return base.substr(dot);
}

bool PathExists(const std::string& path) {
    bool isDir = false;
    int64_t size = 0;
    return StatPath(path, isDir, size) == IoStatus::Ok;
}

bool PathIsDirectory(const std::string& path) {
    bool isDir = false;
    int64_t size = 0;
    if (StatPath(path, isDir, size) != IoStatus::Ok) {
        return false;
    }
    return isDir;
}

int64_t FileSize(const std::string& path) {
    bool isDir = false;
    int64_t size = 0;
    if (StatPath(path, isDir, size) != IoStatus::Ok) {
        return -1;
    }
    return size;
}

IoStatus FileReadAll(const std::string& path, std::vector<uint8_t>& out) {
    bool isDir = false;
    int64_t size = 0;
    const IoStatus st = StatPath(path, isDir, size);
    if (st != IoStatus::Ok) {
        return st;
    }
    if (isDir) {
        return IoStatus::IoFailed;
    }
    // 限额**前置**：在分配之前拒绝
    if (size > kMaxFileBytes) {
        return IoStatus::TooLarge;
    }
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) {
        return IoStatus::AccessDenied;
    }
    out.clear();
    out.resize(static_cast<size_t>(size));
    if (size > 0) {
        in.read(reinterpret_cast<char*>(out.data()), size);
        if (!in) {
            out.clear();
            return IoStatus::IoFailed;
        }
    }
    return IoStatus::Ok;
}

IoStatus FileReadText(const std::string& path, std::string& out) {
    std::vector<uint8_t> bytes;
    const IoStatus st = FileReadAll(path, bytes);
    if (st != IoStatus::Ok) {
        return st;
    }
    out.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return IoStatus::Ok;
}

IoStatus FileWriteAll(const std::string& path, const uint8_t* data, size_t size) {
    if (path.empty()) {
        return IoStatus::IoFailed;
    }
    // 原子写：先写临时文件，再 rename 覆盖
    std::ostringstream tmp;
    tmp << path << ".tmp-" << ProcessId();
    const std::string tmpPath = tmp.str();

    {
        std::ofstream out(tmpPath.c_str(), std::ios::binary | std::ios::trunc);
        if (!out) {
            return IoStatus::AccessDenied;
        }
        if (size > 0 && data != nullptr) {
            out.write(reinterpret_cast<const char*>(data),
                      static_cast<std::streamsize>(size));
        }
        out.flush();
        if (!out) {
            out.close();
            std::remove(tmpPath.c_str());
            return IoStatus::IoFailed;
        }
    }
#if defined(_WIN32)
    // Windows 的 rename 不覆盖已存在文件 ⇒ 先删除再改名
    // （删除失败说明文件被占用，如实报错）
    std::remove(path.c_str());
#endif
    if (std::rename(tmpPath.c_str(), path.c_str()) != 0) {
        std::remove(tmpPath.c_str());
        return IoStatus::IoFailed;
    }
    return IoStatus::Ok;
}

IoStatus FileWriteText(const std::string& path, const std::string& text) {
    return FileWriteAll(path, reinterpret_cast<const uint8_t*>(text.data()),
                        text.size());
}

IoStatus FileRemove(const std::string& path) {
    if (std::remove(path.c_str()) != 0) {
        return IoStatus::NotFound;
    }
    return IoStatus::Ok;
}

IoStatus DirList(const std::string& dir, std::vector<std::string>& out) {
    out.clear();
#if defined(_WIN32)
    WIN32_FIND_DATAA fd{};
    const std::string pattern = PathJoin(dir, "*");
    HANDLE h = ::FindFirstFileA(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return IoStatus::NotFound;
    }
    do {
        const std::string name = fd.cFileName;
        if (name != "." && name != "..") {
            out.push_back(name);
        }
    } while (::FindNextFileA(h, &fd));
    ::FindClose(h);
#else
    DIR* d = ::opendir(dir.c_str());
    if (d == nullptr) {
        return IoStatus::NotFound;
    }
    for (struct dirent* e = ::readdir(d); e != nullptr; e = ::readdir(d)) {
        const std::string name = e->d_name;
        if (name != "." && name != "..") {
            out.push_back(name);
        }
    }
    ::closedir(d);
#endif
    std::sort(out.begin(), out.end());
    return IoStatus::Ok;
}

} // namespace xgsupport
