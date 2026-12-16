/// pluginxx 插件清单与名称推导 (主程序侧, 与主程序业务无关)
///
/// 内容:
/// - 插件名推导: [pluginNameFromPath] (`libfoo.so` → `foo`)、`builtin://` 简写解析;
/// - 清单解析: [parsePluginManifest] (目录 `plugin.yaml`) /
///   [parsePluginManifestFromString] / [parseBuiltinManifest] (内嵌清单);
/// - 资源声明: [PluginManifestResources] (skill/memory/mcp; 相对路径已解析为绝对);
/// - 接口声明: [PluginManifestInterfaces] (require/optional 接口名清单);
/// - 端声明: [PluginManifestSides] (清单 `sides` 字段, 框架只解析不解释);
/// - 入口路径解析: [resolvePluginEntryPath] (平台扩展名修正 + 配置子目录回退);
/// - 插件形态: 清单 `kind` 字段 (缺省 = 空串, 按动态库插件处理);
/// - 依赖排序: [PluginSortItem] / [topoSortPlugins] (Kahn 拓扑排序)。
///
/// 接口声明的**协商** (前缀归属与主程序支持集比对) 属于主程序业务, 由主程序实现。
///
/// 线程约定: 本头内函数均为纯函数, 可在任意线程调用。
#ifndef PLUGINXX_HOST_MANIFEST_H
#define PLUGINXX_HOST_MANIFEST_H

#include "pluginxx/api/abi.h"
#include "pluginxx/export.h"
#include "utilxx_base/log.h"

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pluginxx {

/// yaml 配置中内置插件路径简写 `builtin://<name>` 的判定
/// - 只认前缀, 不校验名称非空 (空名称由调用方按非法路径处理)
inline bool isBuiltinScheme(std::string_view p) noexcept {
    return p.size() > 10 && p.substr(0, 10) == "builtin://";
}

/// 提取 `builtin://<name>` 中的插件名
/// - 非 `builtin://` 前缀时按原样取第 10 字节起的子串 (调用方先经 [isBuiltinScheme] 判定)
inline std::string parseBuiltinName(std::string_view p) {
    return std::string(p.substr(10));
}

/// 内置插件清单提供者: 由"把插件合并编译进自身二进制"的主程序注册
///
/// 背景: 内置插件表由主程序经 `configure_file` 一类的方式在构建期生成, 其符号不属于
/// 插件框架。插件框架因此不直接
/// 引用主程序符号, 改由主程序在启动早期把提供者注册进来; 未注册时视为"无内置插件"
/// (返回 0 项), 纯动态库主程序无需注册。
struct BuiltinPluginProvider {
    /// 返回内置插件描述静态数组, 并写出元素个数 (可为空)
    const PluginxxBuiltinInfo* (*plugins)(uint64_t* count) = nullptr;
    /// 返回内置内嵌清单静态数组, 并写出元素个数 (可为空)
    const PluginxxBuiltinManifest* (*manifests)(uint64_t* count) = nullptr;
};

/// 注册内置插件清单提供者 (主程序静态初始化期调用一次即可; 幂等覆盖)
PLUGINXX_API void setBuiltinPluginProvider(BuiltinPluginProvider provider) noexcept;

/// 读取当前注册的内置插件清单提供者
PLUGINXX_API BuiltinPluginProvider builtinPluginProvider() noexcept;

/// 按名查找内置插件描述 (未注册提供者/未命中返回 nullptr)
PLUGINXX_API const PluginxxBuiltinInfo* findBuiltinPlugin(std::string_view name);

/// 按名查找内置内嵌清单 (未注册提供者/未命中返回 nullptr)
PLUGINXX_API const PluginxxBuiltinManifest* findBuiltinManifest(std::string_view name);

/// 从库文件名推断插件名 (libfoo.so → foo; foo.dll → foo; libfoo.so.1.2 → foo;
/// my.plugin.so → my.plugin)
/// - 扩展名剥离用 rfind (兼容文件名内含扩展名片段, 如 my.plugin.so → my.plugin)
/// - 仅当剥离过扩展名后才去 lib 前缀: 无扩展名的库/目录 (如插件目录
///   `libanalysis`) 保持原名, 避免误剥
PLUGINXX_API std::string pluginNameFromPath(const std::string& path);

/// 插件清单资源声明 (plugin.yaml 可选段; 相对插件目录的路径已解析为绝对路径)
///
/// - **框架不解释资源种类**: `type` 与 `argsJson` 的取值由主程序定义
///   (例如 "skill" / "memory" / "mcp" ...), 框架只负责解析与相对路径规范化;
/// - 规范写法是 `resources` 列表:
///     resources:
///       - {type: skill,   path: skills}
///       - {type: memory,  path: notes.md}
///       - {type: mcp,     args: {namespace: time, url: 'https://...', timeout: 120}}
/// - 兼容旧写法 (清单顶层 `skill:` / `memory:` / `mcp:` 段): 解析后按同名 `type`
///   映射成条目, 老清单无需改动;
/// - 由声明资源的主程序一侧使用; 另一端的主程序可忽略资源声明
struct PluginManifestResources {
    /// 单条资源声明
    struct Entry {
        std::string type;     ///< 资源种类 (主程序定义, 非空)
        std::string path;     ///< 资源路径 (相对路径已解析为绝对); 可为空
        std::string argsJson; ///< 该条其余字段 (JSON 对象文本); 无则为空串
    };

    /// 声明顺序即清单里的书写顺序
    std::vector<Entry> entries;
};

/// 插件清单接口声明 (plugin.yaml 可选段 `interfaces`, 键名 require/optional):
///   interfaces:
///     require:  [myapp.core, myapp.command]
///     optional: [myapp.toast]
/// - 同一清单可同时声明两侧接口 (前缀决定归属), 服务 cli/tui/gui 多主程序
/// - 归属过滤与主程序支持集比对由主程序侧的 checkInterfacesForSide 完成
struct PluginManifestInterfaces {
    std::vector<std::string> require;
    std::vector<std::string> optional;

    bool empty() const {
        return require.empty() && optional.empty();
    }
};

/// 插件清单端声明 (plugin.yaml 可选段 `sides`): 插件自己写在哪些端可用
///
/// - 写法: 必须写成列表, 把插件支持的端逐个列出 —— `sides: [agent]` /
///   `sides: [client]` / `sides: [agent, client]`
/// - 非列表写法 (标量 / 映射) 记一条警告并忽略, 等于没有声明
/// - 框架不解释取值: 原样返回写下的名字, 由主程序按自己的端定义解释与校验
///   (agentxx 的解释见 `agentxx/plugin/plugin_sides.h`)
/// - 段缺失或列表为空时 `names` 为空, 等于没有声明
struct PluginManifestSides {
    std::vector<std::string> names; ///< 清单书写顺序

    bool empty() const {
        return names.empty();
    }
};

/// 解析插件目录 plugin.yaml 清单 (name/entry/depends/optional_depends)
/// - 返回 false 表示解析失败 (目录无 plugin.yaml 或 yaml 非法/缺字段);
///   YAML 非法时记日志, 无 manifest 不记 (调用方决定日志策略)
/// - resources 非空时额外输出资源声明段 (skill/memory/mcp, 见上);
///   段缺失时保持为空 —— 资源声明不参与 manifest 合法性判定
/// - interfaces 非空时额外输出接口声明段 (require/optional, 见
///   PluginManifestInterfaces); 段缺失时保持为空 —— 接口声明不参与
///   manifest 合法性判定
/// - kind 非空时输出清单里的形态名 (`kind: js`); 段缺失时为空串, 表示
///   "按动态库插件加载"。形态名是否合法、这个形态能不能跑由加载路径查形态表判定
/// - version / description / apiVersion 非空时输出清单里的展示字段与声明代次
///   (`api_version`); 动态库插件这些值由插件 `get_info` 给, 解释执行的形态
///   只能从清单读
/// - sides 非空时输出来自清单端声明段 (`sides`, 见 PluginManifestSides);
///   段缺失时保持为空 —— 端声明不参与 manifest 合法性判定
PLUGINXX_API bool parsePluginManifest(
    const std::filesystem::path& dir,
    std::string&                 name,
    std::string&                 entry,
    std::vector<std::string>&    depends,
    std::vector<std::string>&    optionalDepends,
    PluginManifestResources*     resources  = nullptr,
    PluginManifestInterfaces*    interfaces = nullptr,
    std::string*                 kind       = nullptr,
    std::string*                 version    = nullptr,
    std::string*                 description = nullptr,
    int32_t*                     apiVersion  = nullptr,
    PluginManifestSides*         sides       = nullptr
);

/// 从 YAML 字符串解析插件清单 (内置内嵌 `plugin.yaml` 原文路径)
/// - 语义与 parsePluginManifest 完全一致, 仅输入为内存 YAML 字符串而非目录文件
/// - baseDir 为资源相对路径的解析基准 (为空则按当前工作目录/保持原样, 内置清单
///   通常为空 —— 内置插件的 skill/memory 声明较少, 且多为绝对路径)
PLUGINXX_API bool parsePluginManifestFromString(
    const std::string&           yamlStr,
    const std::filesystem::path& baseDir,
    std::string&                 name,
    std::string&                 entry,
    std::vector<std::string>&    depends,
    std::vector<std::string>&    optionalDepends,
    PluginManifestResources*     resources  = nullptr,
    PluginManifestInterfaces*    interfaces = nullptr,
    std::string*                 kind       = nullptr,
    std::string*                 version    = nullptr,
    std::string*                 description = nullptr,
    int32_t*                     apiVersion  = nullptr,
    PluginManifestSides*         sides       = nullptr
);

/// 尝试从内置内嵌清单解析 (优先于文件系统)
/// - 内置编译时 plugin.yaml 已随二进制内嵌, 无需外部文件即可取 depends/resources/interfaces
/// - 返回 true 表示命中内置清单并解析成功; false 表示无内置清单 (回退文件系统)
PLUGINXX_API bool parseBuiltinManifest(
    std::string_view          pluginName,
    std::string&              name,
    std::string&              entry,
    std::vector<std::string>& depends,
    std::vector<std::string>& optionalDepends,
    PluginManifestResources*  resources  = nullptr,
    PluginManifestInterfaces* interfaces = nullptr,
    std::string*              kind       = nullptr,
    std::string*              version    = nullptr,
    std::string*              description = nullptr,
    int32_t*                  apiVersion  = nullptr,
    PluginManifestSides*      sides       = nullptr
);

/// 目录插件 entry 相对路径 → 当前平台的绝对库路径:
/// - entry 按 Linux 书写 (libfoo.so), Windows/macOS 下修正扩展名 (.dll/.dylib)
/// - 多配置生成器 (MSVC Debug/Release) 产物位于配置子目录: {dir}/{entry}
///   找不到时回退 {dir}/{Debug|Release|RelWithDebInfo|MinSizeRel}/{entry}
/// - 返回绝对路径 (可能不存在, 由调用方处理)
PLUGINXX_API std::string resolvePluginEntryPath(const std::filesystem::path& dir, const std::string& entry);

/// 拓扑排序项 (调用方 Item 须含 path/name/depends 三个成员, 可附带其他字段)
struct PluginSortItem {
    std::string              path;
    std::string              name; ///< 空 = 无法推导 (不影响排序)
    std::vector<std::string> depends;
};

/// 拓扑排序 (Kahn): 依赖者排在被依赖者之后, 避免配置顺序导致必选依赖缺失
/// - 配置列表中且未放置的依赖 → 未满足; 不在配置列表的依赖视为已满足 (已加载)
/// - 无进展 (环/缺失) 时剩余项按原序附后, 由加载路径的依赖检查报错
template<typename T>
std::vector<T> topoSortPlugins(std::vector<T> items) {
    std::vector<T>    ordered;
    ordered.reserve(items.size());
    std::vector<bool> placed(items.size(), false);
    size_t            placedCount = 0;
    while (placedCount < items.size()) {
        size_t progress = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            if (placed[i]) {
                continue;
            }
            bool depsOk = true;
            for (const auto& d : items[i].depends) {
                for (size_t j = 0; j < items.size(); ++j) {
                    if (!placed[j] && items[j].name == d) {
                        depsOk = false;
                        break;
                    }
                }
                if (!depsOk) {
                    break;
                }
            }
            if (depsOk) {
                ordered.push_back(std::move(items[i]));
                placed[i] = true;
                ++progress;
            }
        }
        if (progress == 0) {
            // 环或依赖缺失: 剩余项附后 (加载时依赖检查报错)
            for (size_t i = 0; i < items.size(); ++i) {
                if (!placed[i]) {
                    ordered.push_back(std::move(items[i]));
                    placed[i] = true;
                }
            }
            break;
        }
        placedCount += progress;
    }
    return ordered;
}

} // namespace pluginxx

#endif /* PLUGINXX_HOST_MANIFEST_H */
