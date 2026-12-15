/// 插件命名空间里 id 的归属规则 (各主程序共用同一套字符串判断)
///
/// 只依赖 <string> / <string_view>: 主程序的命名相关头文件可以直接包含,
/// 不用带进框架核心 (host_core.h) 那一堆依赖。
///
/// 规则:
/// - `plugin.` 开头 = 插件命名空间;
/// - 带尾点的 `plugin.<插件 id>.` 才算这个插件的 (带尾点才不会把 `plugin.ab.x` 认成插件 `a` 的);
/// - 短名没前缀时补上 `plugin.<插件 id>.`, 已经带别人的前缀时原样返回, 由调用方判归属。
#pragma once

#include <string>
#include <string_view>

namespace pluginxx {

/// `plugin.` 开头 = 插件命名空间 (具体归属还要用 [isIdOfPlugin] 判)
inline bool isPluginScopedId(std::string_view id) {
    return id.rfind("plugin.", 0) == 0;
}

/// 带尾点的归属判定: `plugin.<id>.` 才算自己的
/// (带尾点才不会把 `plugin.ab.x` 认成插件 `a` 的)
inline bool isIdOfPlugin(std::string_view id, std::string_view pluginId) {
    if (!isPluginScopedId(id) || pluginId.empty()) {
        return false;
    }
    const std::string prefix = "plugin." + std::string{pluginId} + ".";
    return id.size() > prefix.size() && id.substr(0, prefix.size()) == prefix;
}

/// 插件短名 → 全名 (`drive.list` → `plugin.<id>.drive.list`)
inline std::string qualifyOwnedId(std::string_view pluginId, std::string_view name) {
    std::string out{"plugin."};
    out.append(pluginId);
    out.push_back('.');
    out.append(name);
    return out;
}

/// 全名 → 短名 (`plugin.<id>.drive.list` → `drive.list`；不是这个插件的全名时原样返回)
inline std::string unqualifyOwnedId(std::string_view pluginId, std::string_view id) {
    if (!isIdOfPlugin(id, pluginId)) {
        return std::string{id};
    }
    const std::string prefix = "plugin." + std::string{pluginId} + ".";
    return std::string{id.substr(prefix.size())};
}

} // namespace pluginxx
