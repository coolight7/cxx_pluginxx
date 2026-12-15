# cxx_pluginxx

插件框架 (纯 C ABI 约定 + 通用接口表 + 插件运行时 + 插件 SDK 核心)。

## 定位

- **用途**: 与主程序业务无关的插件框架 —— 动态库加载、生命周期 (create/start/stop/destroy)、
  清单与依赖顺序、接口表查询、协程驱动、取消与卸载 (> 通用接口表实现见下)
- **主程序业务内容不在此**: 各主程序自身的业务工具/权限/回调/会话/UI/事件/自身信息等, 均由主程序自行定义与实现
- **只放通用内容**: 本库被多个主程序共用, 项目特化的数据结构、字段与解析分支一律留在那个主程序的仓库;
  不要为了某一个项目方便在这里加内容 (判据与反例见 `cxx_pluginxx_ui` 的 `README.md`「只放通用内容」)
- **依赖**: `cxx_utilxx_base` (取消令牌/日志/JSON)、fmt、Boost (仅头文件, 不链接 Boost 编译库)
  —— **禁止**依赖 OpenSSL / SQLite 等重依赖与任何主程序业务头文件

## 跨边界 C ABI (不可变约定)

- 符号名: `<主程序前缀>_plugin_agent_get_info/create/start/stop/destroy`、
  `<主程序前缀>_plugin_client_*` —— 前缀由主程序定义, 不属于插件框架
- 结构体名 / 宏名 / 表名: `PluginxxHost`、`PluginxxString`、
  `PLUGINXX_CALL`、`PLUGINXX_EXPORT`、通用表表名 (`log` / `json` / `broadcasts` …) 等
- 调用约定与对齐: `PLUGINXX_CALL` (Windows `__stdcall`)、8 字节对齐、定长基础类型
- 版本: `PLUGINXX_API_VERSION` (接口表 `version` / `struct_size` 自校验)

## 应用名 (接口表 IID 的前缀)

通用表的 IID 不是字面量, 而是 **`<应用名>.<表名>`**: 表名部分冻结, 应用名由**构建方**给出。

- 代码侧: `PLUGINXX_APP_ID("log")` → `PLUGINXX_APP_NAME "." "log"` (见 `pluginxx/api/app.h`),
  `PLUGINXX_IFACE_LOG` 等通用表与界面 / 形态表的 IID 宏都用它拼;
- 构建侧: CMake 缓存变量 `PLUGINXX_APP_NAME` (默认 `pluginxx` = 库自己就是应用),
  以 PUBLIC 编译定义下发给所有使用方 —— 主程序与插件看到同一个值;
  **主程序必须覆盖**, 例如 `-DPLUGINXX_APP_NAME=your_app`;
- 运行侧: 官方标识前缀还有一个可覆盖入口 `PluginHostCore::setOfficialPrefix()`,
  给"用预编译库、改不了构建宏"的接入方式用;
- 命名空间分工: `<应用名>.*` 是接口表与应用自己的标识, `plugin.<插件 id>.*` 是插件自己的标识;
- 应用名与表名都可以含点 (`com.foo` + `capabilities` → `com.foo.capabilities`),
  **不做格式检查**: IID 只做整串比较, 官方标识只做前缀比较。

主程序与插件用不同应用名编译时, 插件按 `<自己以为的应用名>.<表名>` 查不到表。
`queryGenericPluginIface` 遇到这种 IID (以 `.<已知表名>` 结尾) 会记一条 "应用名不一致" 的日志。

## 目录结构

```
include/pluginxx/
  api/    abi.h    纯 C ABI 约定 (导出宏/调用约定/版本/对齐/StringView/String/
                   Info/统一操作原语/事件订阅前向声明/主程序 vtable/入口符号名/
                   内置合并描述) —— 与主程序业务无关
          app.h    应用名与应用命名空间下的标识: PLUGINXX_APP_NAME /
                   PLUGINXX_APP_ID(name) / pluginxx::appIdPrefix()
          tables.h 9 张通用接口表 (log/json/config/plugins/broadcasts/capabilities/
                   scheduler/tasks/cancel); 网络表在 net.h (plugin_net)
          ui.h     声明式界面表 <应用名>.ui (声明项 / 内容生成 / 插槽)
          kinds.h  形态表 <应用名>.kind (插件清单里的 kind 由形态运行器登记)
          result.h / async_reply.h / entry.h / iface_meta.h / broadcast_handle.h
                   操作结果、异步应答、入口符号、接口元信息、广播句柄
  kit/    kit.h    插件侧 C++ SDK 通用部分 (header-only): PluginStringView/PluginString、
                   通用表聚合 PluginIfaceCore、Logger、锚定原语 (sleep/yield/offload/invoke_cap)、
                   CancelRegistry/OpCtl/ArgReader、后台任务 spawn、能力注册 capability、
                   实例上下文基类 PluginBaseT<IfacesT>、入口符号导出宏 PLUGINXX_EXPORT_PLUGIN
          guard.h  C ABI 边界异常守卫 (logTo/reportCurrentException/guardCall/guardCallVoid)
  runtime/插件运行时 (runtime/driver/instance_base/manager_base/op_driver)
  host/   loader.h (dlopen/LoadLibrary)、manifest.h (plugin.yaml/名称推导/拓扑排序)、
          abi_util.h (C 串转换/异常保护/io 线程同步投递)、
          capability_registry.h (能力注册表: 声明 + 实现行 (阶段/优先级/作用域) + 启动/取消回调)、
          broadcast_registry.h (广播注册表: 频道声明 + 缓存 + 发布权限 + 订阅限频 + 流结束)、
          capability_chain.h (阶段链顺序 + JSON 补丁合并)、
          kind_registry.h (形态注册表: 清单 kind → 运行器校验/加载/卸载)、
          ui_slots.h (界面插槽表; kind 只存字符串, 由各主程序自己解析)、
          ui_content.h (内容注册表 + 缓存 + 变量绑定)、
          ui_generate.h (调插件界面生成函数: 只完成一次、异常与 error_out 按失败收尾)、
          manifest_targets.h (多目标清单解析: os / arch 标签),
          ffi_bridge.h (主程序与框架之间的边界件: EventQueue / RequestRegistry / 跨堆字符串),
          domain_services.h (业务数据入口 DomainServices: 通用表需要主程序数据的入口)、
          host_core.h (框架核心 PluginHostCore<InstanceT>: 通用表状态与方法实现)、
          tables_impl.h (通用表与形态表的 vtable 入口 + queryGenericPluginIface<I,M>)、
          lifecycle.h (框架生命周期处理 PluginHostLifecycle<InstanceT>: 加载/启停/
                   禁用启用/卸载/级联依赖; 主程序经少量扩展点注入业务动作)
src/      对应实现 (version.cpp / loader.cpp / manifest.cpp / capability_registry.cpp /
          api_abi_check.c C 兼容与对齐校验)
```

## 主程序接入形态

```cpp
class MyInstance : public pluginxx::PluginInstanceBase {
    const char* pluginDestroySymbol() const noexcept override { return "..._destroy"; }
};

class MyManager : public pluginxx::PluginHostLifecycle<MyInstance>,   // 含 PluginHostCore
                  public std::enable_shared_from_this<MyManager>,
                  public pluginxx::DomainServices {
public:
    MyManager(asio::any_io_executor ex) : PluginHostLifecycle<MyInstance>(ex) {
        setDomainServices(this);
        setOfficialPrefix(pluginxx::appIdPrefix());   // 默认已是构建期的应用名, 写出来更好读
    }
    // DomainServices: 工作线程池 / 配置 JSON / 语言 / 插件清单
protected:
    // 生命周期扩展点 (纯虚): 管理器自引用 / 生成业务实例 / 交给自己插件的 vtable
    std::shared_ptr<pluginxx::PluginHostLifecycle<MyInstance>> selfRef() override;
    std::shared_ptr<MyInstance> createInstance(std::string name) override;
    const PluginxxHostVtable*    hostVtable() override;
    // 生命周期扩展点 (可选): 业务注册移除与清空 / 清单资源应用与释放 / 启停状态通知 /
    // 加载卸载收尾 / 卸载级联定义 / 日志前缀
    void detachDomainRegistrations(MyInstance* inst) override;
};
```

- **通用表 (定义与实现都在本库)**: log / json / config / plugins / broadcasts / scheduler /
  tasks / cancel / capabilities —— 主程序经 `DomainServices` 提供业务数据；界面 (`<应用名>.ui`)
  与形态 (`<应用名>.kind`) 两张表也在这里定义，插槽、变量与形态注册由主程序接
  (它们是项目数据，见 `cxx_pluginxx_ui`);
- **生命周期框架 (在本库)**: 动态库加载与入口校验、create/start 事务、启用与禁用级联、
  stop 事务补齐、inflight 归零等待、destroy 与动态库卸载、失败回滚、关闭超时重试；
  主程序只提供少量扩展点 (见上)，因此新接入的主程序不必重写这套纪律；
- **业务表 (主程序自己实现)**: 各主程序按自身业务定义 (agent 侧如工具/权限/回调/会话/
  模型/提示词/资源/图, client 侧如 UI/事件/会话/线路/自身信息)；
- `query_interface` 里先调 `pluginxx::queryGenericPluginIface<InstanceT, ManagerT>(iid)`
  取通用表，未命中再分发主程序的业务表。

> 已实现: `api/` 纯 C 头 (ABI / 应用名 / 通用表 / 界面 / 形态 / 网络)、
> `kit/` (插件 SDK 通用部分 + 边界守卫)、
> `runtime/` (实例状态机/执行 lease/协程驱动/Operation 驱动器/管理器基类)、
> `host/` (加载/清单/ABI 辅助/能力注册表/事件后端/业务数据入口/框架核心/通用表入口/
> 生命周期框架/形态注册表/界面插槽与内容/多目标清单/FFI 边界件)。主程序侧的用法: 用一份自己的 umbrella 头文件包含它们, 再补上各自的
> 业务 helper (工具/回调/图节点/权限/client UI 等)。
> 主程序管理器 (agent 侧与 client 侧各一份) 都接入 `PluginHostLifecycle`; 若某端的
> "加载"步骤有本端特有语义 (例如 dlopen 卸载到内部线程池、接口协商限制、双端入口探测),
> 该端可只保留这一步自己的实现。

业务表归属 (由主程序定义与实现):

| 主程序 | 业务表 |
|---|---|
| 主程序 (agent 侧) | 由该主程序自行定义 (工具/权限/回调/会话/模型/提示词/资源/图等) |
| 主程序 (client 侧) | 由该主程序自行定义 (UI/事件/会话/线路/自身信息等) |

## 共用层 (两个项目共用这里的实现)

`agentxx` 与 `musicxx` 共用下面这几层，渲染方式、插槽与变量各写各的：

| 层 | 头文件 / 实现 | 主程序要写的部分 |
|---|---|---|
| 声明式界面 | `api/ui.h` + `host/ui_slots.h` + `host/ui_content.h` | 插槽表（含插件自建插槽）、变量来源、把内容 JSON 画出来；描述层的解析与降级在 `cxx_pluginxx_ui`（Dart 侧有同名运行时） |
| 形态注册表 | `api/kinds.h` + `host/kind_registry.h` | 每种形态的运行器（校验 / 加载 / 卸载）；内置只有 `native` |
| 多目标清单 | `host/manifest_targets.h` | 清单里的目标分支按 `(os, arch)` 选；打包脚本可以用同一份解析 |
| FFI 边界 | `host/ffi_bridge.h` | 唤醒方式、请求超时与取消策略；op 分发不在库里 |

界面约定里冻结的字段（块树、插槽 id、变量 id）写在 `cxx_pluginxx_ui` 的 schema 与 `README.md`；
改它们等于改插件作者看到的写法，要两个项目、示例插件与作者文档一起改。

## 构建与使用

```cmake
# 顺序: 先查找依赖库的依赖 (cxx_utilxx_base 的条件依赖 io_uring), 再导入本库
if (XX_LINUX_IO_URING_SUPPORTED)   # 与 cxx_utilxx_base 构建开关同源
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(uring REQUIRED IMPORTED_TARGET liburing)
endif ()
find_package(cxx_pluginxx REQUIRED)   # 内部 find_dependency(cxx_utilxx_base) 等依赖链
target_link_libraries(your_target PRIVATE cxx_pluginxx_static)  # 或 cxx_pluginxx_shared
```

- 产物命名: Release `libcxx_pluginxx.so` / `libcxx_pluginxx_static.a`,
  Debug 追加 `d` → `libcxx_pluginxxd.so` / `libcxx_pluginxx_staticd.a`
- 同一进程内需要单份框架实现 (主程序与插件共享状态) 时用动态变体
- **条件依赖只声明库名**: 本库 PUBLIC 依赖 `cxx_utilxx_base`, 其导出接口以库名声明
  条件依赖 (如 `PkgConfig::uring`), 不含库文件路径 —— 具体库由使用方在自己机器上解析:
  须**先**按 `cxx_utilxx_base` 构建开关写
  `pkg_check_modules(uring REQUIRED IMPORTED_TARGET liburing)`, **再**
  `find_package(cxx_pluginxx)` (顺序颠倒会报 "target PkgConfig::uring not found")

## 导出面

动态变体**默认不导出任何符号**, 只有公开头文件中标注 `PLUGINXX_API` 的 API 才进入
导出表/导入库 (静态链入的第三方符号、std 模板实例都不会外泄):

- MSVC: 标注展开为 `dllexport` (构建动态库时) / `dllimport` (使用方);
  静态使用方由目标接口定义 `CXX_PLUGINXX_STATIC`, 宏展开为空
- GCC/Clang: 编译期 `-fvisibility=hidden` (+ `-fvisibility-inlines-hidden`),
  标注展开为 `visibility("default")`; version script 仅保留 `local: *` 作为回退
- 不使用 CMake 的 `WINDOWS_EXPORT_ALL_SYMBOLS`: 该机制要解析每个 `.obj` 的符号表
  生成 `.def`, 而 `/GL` (LTO) 产物只有编译器中间表示、没有符号表, 二者互斥

插件动态库的导出面由主程序构建侧另行约束。
