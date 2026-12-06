/// pluginxx 动态库加载封装实现 (见 pluginxx/host/loader.h)
#include "pluginxx/host/loader.h"

#include "fmt/format.h"

#if XX_IS_WIN_D
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace pluginxx {

void* NativeLoader::open(const std::string& path, std::string& err) {
#if XX_IS_WIN_D
    std::wstring wpath;
    {
        int len = ::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
        if (len > 0) {
            wpath.resize(static_cast<size_t>(len) - 1);
            ::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wpath.data(), len);
        }
    }
    // 插件目录里可能放着它自己的依赖（例如 ggml_tav 的 audiocpp.dll）。默认的 DLL 搜索
    // 顺序只看主程序目录、系统目录与 PATH，不会看插件自己所在的目录，所以这里用
    // LOAD_WITH_ALTERED_SEARCH_PATH：更换搜索起点为这个 DLL 的目录。该标志要求绝对
    // 路径，相对路径先按当前目录展开。
    std::wstring absolute;
    {
        const DWORD need = ::GetFullPathNameW(wpath.c_str(), 0, nullptr, nullptr);
        if (need > 0) {
            absolute.resize(static_cast<size_t>(need));
            const DWORD written
                = ::GetFullPathNameW(wpath.c_str(), need, absolute.data(), nullptr);
            absolute.resize(static_cast<size_t>(written));
        }
    }
    const std::wstring& full = absolute.empty() ? wpath : absolute;
    HMODULE h = ::LoadLibraryExW(full.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h && absolute.empty()) {
        // 取绝对路径失败（路径为空等）：退回普通加载，至少给出同样的错误码
        h = ::LoadLibraryW(wpath.c_str());
    }
    if (!h) {
        err = fmt::format("LoadLibrary failed: error {}", ::GetLastError());
        return nullptr;
    }
    return reinterpret_cast<void*>(h);
#else
    ::dlerror();
    void* h = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        const char* d = ::dlerror();
        err           = d ? d : "dlopen failed";
        return nullptr;
    }
    return h;
#endif
}

void* NativeLoader::sym(void* handle, const char* name, std::string& err) {
#if XX_IS_WIN_D
    FARPROC p = ::GetProcAddress(reinterpret_cast<HMODULE>(handle), name);
    if (!p) {
        err = fmt::format("GetProcAddress({}) failed: error {}", name, ::GetLastError());
        return nullptr;
    }
    return reinterpret_cast<void*>(p);
#else
    ::dlerror();
    void*       p = ::dlsym(handle, name);
    const char* d = ::dlerror();
    if (d) {
        err = fmt::format("dlsym({}) failed: {}", name, d);
        return nullptr;
    }
    return p;
#endif
}

void NativeLoader::close(void* handle) {
    if (!handle) {
        return;
    }
#if XX_IS_WIN_D
    ::FreeLibrary(reinterpret_cast<HMODULE>(handle));
#else
    ::dlclose(handle);
#endif
}

} // namespace pluginxx
