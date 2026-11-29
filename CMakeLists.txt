# ===== cxx_pluginxx: 插件框架内核 (纯 C ABI 契约 + 通用接口表 + 插件框架运行时 + SDK) =====
#
# 定位: 与主程序业务无关的插件框架, 供各主程序复用:
#   - include/pluginxx/api/     纯 C ABI (跨边界契约, 与领域无关的部分)
#   - include/pluginxx/kit/     插件侧 C++ SDK (header-only)
#   - include/pluginxx/runtime/ 插件运行时 (header-only)
#   - include/pluginxx/host/    主程序侧通用实现 (加载/清单/注册记录/通用表加载)
# 依赖: cxx_utilxx_base (取消令牌/日志/JSON 等) + fmt + Boost (仅头文件)
#       **禁止**依赖 OpenSSL / SQLite / 图引擎等重依赖与 Boost 编译库
# 产物 (命名规则: Release 无后缀, Debug 文件名追加 d):
#   Release: libcxx_pluginxx.so        libcxx_pluginxx_static.a
#   Debug:   libcxx_pluginxxd.so       libcxx_pluginxx_staticd.a
#
# 使用 (处理方; 顺序: 先查找条件依赖, 再 find_package 本库):
#   if (XX_LINUX_IO_URING_SUPPORTED)   # 依赖库 cxx_utilxx_base 声明该依赖 (主程序开关)
#     find_package(PkgConfig REQUIRED)
#     pkg_check_modules(uring REQUIRED IMPORTED_TARGET liburing)
#   endif ()
#   find_package(cxx_pluginxx REQUIRED)
#   target_link_libraries(<your_target> PRIVATE cxx_pluginxx_static)   # 或 _shared

cmake_minimum_required(VERSION 3.10)
cmake_policy(SET CMP0074 NEW)
cmake_policy(SET CMP0091 NEW)
cmake_policy(SET CMP0144 NEW)
cmake_policy(SET CMP0167 OLD)

set(PLUGINXX_VERSION "0.3.0")
project(cxx_pluginxx VERSION ${PLUGINXX_VERSION} LANGUAGES C CXX)

# 插件 API 契约版本: 代码里 (pluginxx/api/abi.h) 的默认值是 1 —— 本库被多个
# 主程序共用, 默认值不跟随某一个主程序的契约。需要更高契约的主程序在本库构建时
# 传入这两个变量 (例如 -DPLUGINXX_API_VERSION=2), 值会作为 PUBLIC 定义下发,
# 保证框架、使用方与插件看到同一个值。
set(PLUGINXX_API_VERSION "1" CACHE STRING "插件 API 版本 (代码默认 1)")
set(PLUGINXX_MIN_API_VERSION "1" CACHE STRING "框架接受的最低插件 API 版本")
set(PLUGINXX_API_VERSION_VALUE ${PLUGINXX_API_VERSION})
set(PLUGINXX_MIN_API_VERSION_VALUE ${PLUGINXX_MIN_API_VERSION})

# 应用名: 主程序名 (接口表 IID 与官方标识的前缀)。默认 `pluginxx` = 库自己就是应用
# (本库自身的测试与工具不配置也能编、能跑); **主程序必须覆盖**, 例如
# -DPLUGINXX_APP_NAME=your_app, 通用表 IID 才会拼成 `your_app.log` / `your_app.capabilities`。
# 与 PLUGINXX_API_VERSION 同一套做法: PUBLIC 编译定义, 宿主与插件看到同一个值。
set(PLUGINXX_APP_NAME "pluginxx" CACHE STRING "主程序名 (接口表 IID 与官方标识的前缀; 主程序必须覆盖)")
set(PLUGINXX_APP_NAME_VALUE "${PLUGINXX_APP_NAME}")

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED OFF)

# C ABI 头以 C 语言编译校验 (src/api_abi_check.c 使用 _Static_assert/_Alignof):
# 独立构建本库时必须显式指定 C 标准, 否则 MSVC 按旧 C 方言编译导致校验失败。
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

if (XX_IS_MSVC_D)
  list(PREPEND CMAKE_FIND_LIBRARY_SUFFIXES .lib .a)
else ()
  list(PREPEND CMAKE_FIND_LIBRARY_SUFFIXES .a)
endif ()

# ===== 平台/编译器/架构宏 (XX_*_D): 只有一份, 在 cxx_utilxx_base 里 =====
# 本库不再自留推导脚本, 按顺序找那一份:
#   1. 调用方传入的 CXX_UTILXX_BASE_PLATFORM_MACROS (或 find_package 给的同名变量);
#   2. 同仓并列的源码目录 (本 superbuild 与"几个仓库并列 clone"的布局都命中)。
# 两者都没有时报错并提示传参 —— 不退回本地复制, 否则判定又会散成多份。
if (NOT DEFINED CXX_UTILXX_BASE_PLATFORM_MACROS
    AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../cxx_utilxx_base/cmake/xx_platform_macros.cmake")
  set(CXX_UTILXX_BASE_PLATFORM_MACROS
      "${CMAKE_CURRENT_SOURCE_DIR}/../cxx_utilxx_base/cmake/xx_platform_macros.cmake")
endif ()
if (NOT CXX_UTILXX_BASE_PLATFORM_MACROS OR NOT EXISTS "${CXX_UTILXX_BASE_PLATFORM_MACROS}")
  message(FATAL_ERROR
    "[cxx_pluginxx] 找不到平台/编译器宏脚本: 传 "
    "-DCXX_UTILXX_BASE_PLATFORM_MACROS=<cxx_utilxx_base>/cmake/xx_platform_macros.cmake")
endif ()
include("${CXX_UTILXX_BASE_PLATFORM_MACROS}")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/xx_rpath.cmake")

if (NOT DEFINED XX_EXEC_INSTALL_PREFIX)
  set(XX_EXEC_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_LIBDIR}")
endif ()

# 依赖库的依赖先于依赖库自身查找: cxx_utilxx_base 的导出接口以目标名
# PkgConfig::uring 声明 io_uring (其构建开关 CXX_UTILXX_BASE_LINUX_IO_URING_SUPPORTED
# 与顶层 XX_LINUX_IO_URING_SUPPORTED 同源, superbuild 同时下发给两者)
find_package(PkgConfig REQUIRED)
if (XX_LINUX_IO_URING_SUPPORTED)
  pkg_check_modules(uring REQUIRED IMPORTED_TARGET liburing)
endif ()
find_package(Boost CONFIG REQUIRED)   # 仅头文件 (dlopen/清单解析等不使用 Boost 编译库)
find_package(fmt REQUIRED)
# 插件清单 (plugin.yaml) 解析: yaml-cpp 编译库 (体积小, 非"重依赖"范畴)
find_package(yaml-cpp REQUIRED)
# 依赖库本体
find_package(cxx_utilxx_base REQUIRED)

set(_CXX_PLUGINXX_SOURCES
  src/api_abi_check.c
  src/broadcast_registry.cpp
  src/capability_registry.cpp
  src/loader.cpp
  src/manifest.cpp
  src/manifest_targets.cpp
src/ui_content.cpp
src/ui_slots.cpp
  src/version.cpp
)

if (XX_IS_MSVC_D)
  add_library(cxx_pluginxx_shared SHARED ${_CXX_PLUGINXX_SOURCES})
  add_library(cxx_pluginxx_static STATIC ${_CXX_PLUGINXX_SOURCES})
  set(_CXX_PLUGINXX_TARGETS cxx_pluginxx_shared cxx_pluginxx_static)
else ()
  add_library(cxx_pluginxx_obj OBJECT ${_CXX_PLUGINXX_SOURCES})
  set_target_properties(cxx_pluginxx_obj PROPERTIES POSITION_INDEPENDENT_CODE ON)
  add_library(cxx_pluginxx_shared SHARED $<TARGET_OBJECTS:cxx_pluginxx_obj>)
  add_library(cxx_pluginxx_static STATIC $<TARGET_OBJECTS:cxx_pluginxx_obj>)
  set(_CXX_PLUGINXX_TARGETS cxx_pluginxx_obj cxx_pluginxx_shared cxx_pluginxx_static)
endif ()

if (XX_IS_DEBUG_D)
  set_target_properties(cxx_pluginxx_shared PROPERTIES OUTPUT_NAME "cxx_pluginxxd")
  set_target_properties(cxx_pluginxx_static PROPERTIES OUTPUT_NAME "cxx_pluginxx_staticd")
else ()
  set_target_properties(cxx_pluginxx_shared PROPERTIES OUTPUT_NAME "cxx_pluginxx")
  set_target_properties(cxx_pluginxx_static PROPERTIES OUTPUT_NAME "cxx_pluginxx_static")
endif ()

set_target_properties(${_CXX_PLUGINXX_TARGETS} PROPERTIES
  PREFIX "lib"
  POSITION_INDEPENDENT_CODE ON
  CXX_STANDARD 26
  CXX_STANDARD_REQUIRED OFF
  LINK_LIBRARIES_STRATEGY "REORDER_MINIMALLY"
)

if (XX_IS_MSVC_D)
  foreach (_t ${_CXX_PLUGINXX_TARGETS})
    target_compile_definitions(${_t} PUBLIC
        PLUGINXX_API_VERSION=${PLUGINXX_API_VERSION_VALUE}
        PLUGINXX_MIN_API_VERSION=${PLUGINXX_MIN_API_VERSION_VALUE}
    )
endforeach()

# 导出面控制 (MSVC): 动态库默认不导出任何符号, 仅导出标注 PLUGINXX_API 的公开 API。
  # 不能使用 WINDOWS_EXPORT_ALL_SYMBOLS (CMake 自动导出): 该机制要解析每个 .obj 的
  # 符号表生成 .def, 而 /GL (LTO) 产物不含符号表 (dumpbin: "ANONYMOUS OBJECT"),
  # 解析必失败 ("unrecognized file format in 'xxx.obj, 0'"), 即自动导出与 LTO 互斥。
  target_compile_definitions(cxx_pluginxx_shared PRIVATE CXX_PLUGINXX_EXPORTS)
else ()
  # GCC/Clang: 默认隐藏全部符号, 仅导出头文件中标注 PLUGINXX_API 的公开 API
  # (该宏在 GCC/Clang 下展开为 visibility("default"));
  # version script 只保留 local: * 作为最后保护: 即便某个静态链入的第三方代码显式声明了
  # visibility("default"), 也不会被本动态库重导出。
  set_target_properties(${_CXX_PLUGINXX_TARGETS} PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
  )
  # version script 仅 ELF (Linux/Android) 可用; Mach-O (macOS/iOS) 无此机制,
  # 上面的 visibility=hidden 已实现"默认隐藏"语义, 无需额外处理
  if (XX_IS_LINUX_D OR XX_IS_ANDROID_D)
    set(_CXX_PLUGINXX_MAP "${CMAKE_CURRENT_BINARY_DIR}/pluginxx_symbols.map")
    file(WRITE "${_CXX_PLUGINXX_MAP}" "# cxx_pluginxx 动态库导出保护 (仅隐藏, 白名单由 PLUGINXX_API 决定)
{
local: *;
};
")
    target_link_options(cxx_pluginxx_shared PRIVATE "-Wl,--version-script=${_CXX_PLUGINXX_MAP}")
    unset(_CXX_PLUGINXX_MAP)
  endif ()
endif ()

# 静态链接本库的使用方走此定义: 头文件中的 PLUGINXX_API 展开为空 (避免 dllimport)
target_compile_definitions(cxx_pluginxx_static PUBLIC CXX_PLUGINXX_STATIC=1)

foreach (_t ${_CXX_PLUGINXX_TARGETS})
  target_compile_definitions(${_t} PUBLIC
    ${XX_PLATFORM_COMPILE_DEFINITIONS}
    PLUGINXX_APP_NAME="${PLUGINXX_APP_NAME_VALUE}"
    BOOST_ASIO_STANDALONE=1
    ASIO_STANDALONE=1
    UTILXX_USE_BOOST_ASIO=1
  )
  if (XX_IS_WIN_D)
    target_compile_definitions(${_t} PUBLIC _WIN32_WINNT=0x0A00)
  endif ()
  target_include_directories(${_t} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  )
  target_include_directories(${_t} SYSTEM PUBLIC
    "${Boost_INCLUDE_DIRS}"
    "${Boost_INCLUDE_DIRS}/boost/"
  )
  target_link_libraries(${_t} PUBLIC cxx_utilxx_base_static fmt::fmt yaml-cpp::yaml-cpp)
endforeach ()
unset(_t)

if (XX_IS_WIN_D)
  # dlopen 等价实现 (LoadLibrary) 与动态库路径处理
  target_link_libraries(cxx_pluginxx_shared PUBLIC ws2_32)
  target_link_libraries(cxx_pluginxx_static PUBLIC ws2_32)
else ()
  target_link_libraries(cxx_pluginxx_shared PUBLIC ${CMAKE_DL_LIBS})
  target_link_libraries(cxx_pluginxx_static PUBLIC ${CMAKE_DL_LIBS})
endif ()

cxx_lib_set_own_dir_rpath(cxx_pluginxx_shared)

# ===== 安装与导出 =====
install(TARGETS cxx_pluginxx_shared cxx_pluginxx_static
  EXPORT cxx_pluginxxTargets
  LIBRARY DESTINATION "${XX_EXEC_INSTALL_PREFIX}"
  RUNTIME DESTINATION "${XX_EXEC_INSTALL_PREFIX}"
  ARCHIVE DESTINATION "${XX_EXEC_INSTALL_PREFIX}"
)
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT cxx_pluginxxTargets
  NAMESPACE ""
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/cxx_pluginxx"
)

configure_package_config_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/cxx_pluginxxConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/cxx_pluginxxConfig.cmake"
  INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/cxx_pluginxx"
)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/cxx_pluginxxConfig.cmake"
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/cxx_pluginxx"
)
