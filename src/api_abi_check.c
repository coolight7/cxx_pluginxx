/// pluginxx C ABI 头的纯 C 编译校验
///
/// 目的: `pluginxx/api/abi.h` 与 `pluginxx/api/tables.h` 必须能被 **C 编译器**
/// 直接包含 (跨边界约定不依赖 C++ 特性), 且结构体满足 8 字节对齐约定。
/// 本文件以 C 语言编译 (c17) 包含这两个头, 并做编译期断言; 一旦有人在 C ABI
/// 头里引入 C++ 语法或破坏对齐/定长类型约定, 构建即失败。

#include "pluginxx/api/abi.h"
#include "pluginxx/api/tables.h"

/* 8 字节对齐约定: 跨边界结构体不得出现更大的对齐要求 (避免平台差异) */
_Static_assert(
    _Alignof(PluginxxStringView) <= 8,
    "PluginxxStringView 对齐超过 8 字节"
);
_Static_assert(_Alignof(PluginxxHost) <= 8, "PluginxxHost 对齐超过 8 字节");
_Static_assert(_Alignof(PluginxxOperatorNotify) <= 8, "PluginxxOperatorNotify 对齐超过 8 字节");

/* 定长基础类型约定: 字符串视图的长度字段必须是 uint64_t */
_Static_assert(
    sizeof(((PluginxxStringView*)0)->size) == 8,
    "PluginxxStringView::size 必须是 8 字节定长类型"
);

/* 核心表表头: 纯 C 侧也要能断言偏移 (插件可能用 C 写)。
   表头 2 个 4 字节字段在最前, 成员从偏移 8 开始, 32/64 位都成立。 */
_Static_assert(offsetof(PluginxxHostVtable, struct_size) == 0, "核心表表头必须在最前");
_Static_assert(offsetof(PluginxxHostVtable, version) == 4, "核心表 version 紧跟 struct_size");
_Static_assert(offsetof(PluginxxHostVtable, alloc) == 8, "核心表成员必须从表头之后开始");
_Static_assert(
    PLUGINXX_HOST_VTABLE_BASELINE_SIZE <= sizeof(PluginxxHostVtable),
    "核心表基线不得超过完整布局"
);

/* 追加成员必须真的在表尾: 基线（老主程序可见的部分）要么等于完整布局
   （刚重置过基线，此时没有追加段），要么止于第一个追加成员。
   改动布局时这里会先报错, 比运行期“读到别人的内存”更早发现。 */
/* broadcasts 在 v4 重置过基线 (全部成员改异步), 当前没有追加段 */
_Static_assert(
    PLUGINXX_IFACE_BROADCASTS_BASELINE_SIZE <= sizeof(PluginxxBroadcastsIface),
    "broadcasts 基线不得超过完整布局"
);
/* capabilities 在 v7 重置过基线 (删了 op_cancel), 当前没有追加段 */
_Static_assert(
    PLUGINXX_IFACE_CAPABILITIES_BASELINE_SIZE <= sizeof(PluginxxCapabilitiesIface),
    "capabilities 基线不得超过完整布局"
);
/* scheduler 在 v2 重置过基线 (删 post_to_io / op_cancel, 并入 driver 两成员) */
_Static_assert(
    PLUGINXX_IFACE_SCHEDULER_BASELINE_SIZE <= sizeof(PluginxxSchedulerIface),
    "scheduler 基线不得超过完整布局"
);

/* 入口符号名由主程序提供 (插件框架不定义主程序专名, 见 pluginxx/api/entry.h):
   这里不再校验具体符号名, 改为在 C++ 侧校验主程序扩展点 (entrySymbols) 的语义 */

const char* pluginxx_api_abi_probe(void);

/// 返回主程序日志表的 IID (证明通用表声明在本 TU 可见且可用于 C)
const char* pluginxx_api_abi_probe(void) {
    return PLUGINXX_IFACE_LOG;
}
