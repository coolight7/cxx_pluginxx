/// cxx_pluginxx 动态库符号导出宏
///
/// 定位: 动态库 (cxx_pluginxx_shared) **默认不导出任何符号**, 只有标注本宏的
/// 公开 API 才进入导出表/导入库。这样链接器 (含 LTO 的跨模块裁剪、/OPT:ICF、
/// ELF 的 --gc-sections) 才能安全裁剪内部符号与静态链入的第三方符号。
///
/// 为什么不用 `WINDOWS_EXPORT_ALL_SYMBOLS` (CMake 自动导出):
/// 该机制靠解析每个 `.obj` 的符号表生成 `.def`, 而 MSVC 的 `/GL` (LTO) 产物
/// 不含符号表 (dumpbin 显示 `File Type: ANONYMOUS OBJECT`), 解析必然失败
/// (`unrecognized file format in 'xxx.obj, 0'`) —— 自动导出与 LTO 天生互斥。
///
/// 用法:
/// - 编译本库动态库: CMake 定义 `CXX_PLUGINXX_EXPORTS` → `dllexport`
/// - 静态链接本库 (cxx_pluginxx_static): 目标接口定义 `CXX_PLUGINXX_STATIC`
///   → 宏为空 (避免误用 dllimport 造成"不一致的 dll 链接"错误)
/// - 其他情况视为动态库使用方 → `dllimport`
#pragma once

// 平台/工具链判定统一用 XX_IS_*_D (见 cxx_utilxx_base 的
// cmake/xx_platform_macros.cmake); 插件框架的纯 C ABI 头 (pluginxx/api/**)
// 不包含本文件, 仍用编译器内置宏
#if XX_IS_WIN_D
#  if defined(CXX_PLUGINXX_STATIC)
#    define PLUGINXX_API
#  elif defined(CXX_PLUGINXX_EXPORTS)
#    define PLUGINXX_API __declspec(dllexport)
#  else
#    define PLUGINXX_API __declspec(dllimport)
#  endif
#elif XX_IS_GCC_D || XX_IS_CLANG_D
#  define PLUGINXX_API __attribute__((visibility("default")))
#else
#  define PLUGINXX_API
#endif

/// 临时关闭 MSVC 的 "导出类需要 dll 接口" 提示 (C4251 / C4275)
///
/// 公开类里有 `std::string` / `std::mutex` / 容器 / `std::function` 这类标准库成员
/// 时, 只要类被标成 `dllexport`, MSVC 就要求这些成员类型也带 dll 接口, 于是必然
/// 报 C4251 (成员) 与 C4275 (基类)。本库只保证 "同一编译器 + 同一 CRT (/MD) 构建
/// 的库与使用方可以混用", 这类成员不构成问题, 所以在声明这些类的头文件里局部关闭。
///
/// 用法 (成对, 包住头文件里的声明部分):
/// ```cpp
/// PLUGINXX_DLL_IFACE_WARN_PUSH
/// // ...导出的类/结构体...
/// PLUGINXX_DLL_IFACE_WARN_POP
/// ```
///
/// - `PLUGINXX_DLL_IFACE_WARN_PUSH`: 保存当前告警设置并关闭 C4251/C4275
/// - `PLUGINXX_DLL_IFACE_WARN_POP` : 恢复调用方的告警设置
#if XX_IS_MSVC_D
#  define PLUGINXX_DLL_IFACE_WARN_PUSH \
      __pragma(warning(push)) __pragma(warning(disable : 4251 4275))
#  define PLUGINXX_DLL_IFACE_WARN_POP __pragma(warning(pop))
#else
#  define PLUGINXX_DLL_IFACE_WARN_PUSH
#  define PLUGINXX_DLL_IFACE_WARN_POP
#endif
