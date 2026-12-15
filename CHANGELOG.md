# 变更记录

- **`UiSlotDecl` 的字段改成 `std::string_view`**：`id` / `kind` 是借用视图（目录会自己复制一份，
  建表时用字面量或临时字符串都行），不再用 `const char*` 与空指针表示“没给”。
  `UiSlotCatalog` 补上复制（复制后把声明重新指向自己的 id 副本）与移动（随缓冲区一起移动）。
- **`fillPluginInfo` 的 `name` / `version` / `description` 改成 `std::string_view`**：仍是借用，
  框架当场复制；插件导出宏传字面量不受影响。
- **删除 `UiSlotKind` 与 kind 解析**（破坏性；用到它的主程序要改）：
  `pluginxx/host/ui_slots.h` 只留 `UiSlotDecl::kind` / `UiSlotCatalog::kindTextOf` 的字符串，
  不再提供枚举、`uiSlotKindOf` / `uiSlotKindName` / `uiSlotNestable` / `uiSlotSingle` 与
  `UiSlotCatalog::kindOf`。理由：kind 是项目数据，不同项目（甚至同一项目的终端与后续图形界面）
  支持的 kind 不同，该由各主程序自己解析；判断“这个位置在不在目录里”用 `contains`。

- **`pluginxx/host/ui_generate.h`（新头，header-only）**：调一次插件界面生成函数的公共部分。
  `UiGenerateState` 记一次请求的完成状态，`finish` 是主程序给的回调（只调一次，在完成它的线程上）；
  `uiGenerateDone` 是 `PluginxxOperatorNotify::done` 的实现（取出文本、释放等待者）；
  `runUiGenerate` 调生成函数，把抛出的异常与非空 `error_out` 都按 `PLUGINXX_OPERATOR_FAILED` 结束
  （`error_out` 的内存用主程序堆 `free` 释放）。同一份状态被启动方与晚到的 notify 共享，重复完成无效。

- **`UiRegistry::storeContentResult`**：只写结果（升 `rev`、存 `lastJson` / `lastData`），
  不拼载荷 JSON；可选出参把存进去的界面 JSON 与 `data` 直接交回调用方（只解析一次，
  不用把 `lastJson` 再解一遍）。`buildContentPayload` 改为调它再拼载荷，行为不变。

- **核心 vtable 加表头**（破坏性；布局变了，旧插件二进制要重编）
  - `PluginxxHostVtable` 最前多了 `uint32_t struct_size` 与 `int32_t version`，三个成员
    （`alloc` / `free` / `query_interface`）顺序不变；`alloc` 的偏移从 0 变成 8；
  - 新增 `PLUGINXX_HOST_VTABLE_VERSION` / `_MIN_VERSION` / `_BASELINE_SIZE`，与接口表同一套规矩
    （成员只能追加在表尾，追加时 `_VERSION` +1、基线不动）；
  - 新增 C 内联入口 `pluginxx_host_vtable_usable` / `pluginxx_host_alloc` / `pluginxx_host_free` /
    `pluginxx_host_query_interface`：插件侧不再直接解引用 `host->vtable->*`，表头不可用时
    返回 NULL / 空操作，而不是读到相邻内存。
- **`IfaceMeta` 特化跟着表走**：`PluginxxKindIface` / `PluginxxNetIface` / `PluginxxUiIface` /
  `PluginxxHostVtable` 的特化放进 `pluginxx/api/iface_meta.h`。在此以前 kind / ui 的特化写在
  主程序的 SDK 头里、net 根本没有，不经主程序头的代码会退化成默认门槛（`min_version = 1`、
  基线 = 整表长度）。
- **`#pragma pack(push, 8)` 移到 `extern "C"` 之外**（`api/*.h` 与头文件里的 `pop` 同步调整）：
  pragma 不受链接块影响，放到块外只为让作用范围一眼可见；结构体布局不变。
- 原生测试：`testIfaceMeta` 补 kind / net / ui / 核心 vtable 四张；新增核心表表头用例
  （偏移固定 0 / 4 / 8、表头不可用时 alloc / query 返回空）。

## 0.3.0

- **能力行带作用域** (`<应用名>.capabilities` v5 → **v6**)
  - `CapabilityProvider` 新增 `scopeId`: 登记时从 `PluginxxScopeRef` 拷贝 (空 = 进程级,
    对所有作用域生效);
  - 覆盖键改成 `(provider, scopeId, ownerTag, phase)`; `impls: one` 的 impl 行**每个作用域
    各一份** (同一插件被多个作用域各挂载一次时不再互相覆盖);
  - 行查询 `rowsOf(id, phase, scopeId)` (只取空作用域的行 + 同作用域的行),
    `removeScope(scopeId)` 一次清掉一个作用域的全部行;
  - 表尾追加 `unregister_capability_ex` (按作用域注销一条实现行); 基线不变。
- **主程序 (应用) 发起能力调用**: `OpCore::createDetached()` 建一个没有实例租约的操作;
  `PluginHostCore::invokeCapabilityAsync` 的 `caller` 允许为空 (主程序自己发起)。
  无主操作的句柄由 `PluginRuntime::detachedHandles` 保活, 调用方手里的裸指针在完成后
  仍可安全地传给取消入口 (已完成时是空操作)。
- **广播流结束** (`<应用名>.broadcasts` v2 → **v3**)
  - `BroadcastRegistry::end(id, reasonJson, writer)`: 属主或应用可结束一条流;
  - 结束后: 发布被拒 (`PLUGINXX_RESULT_ERR_ENDED`)、`read` 不给值、全部订阅摧除并回调
    `onEnd` 恰好一次; 再次 `declare` 同一个 id = 开一条新流 (清结束标记与缓存);
  - 表尾追加 `end_broadcast` / `subscribe_broadcast_ex`; 基线不变。
- **功能扩展点原语** (`PluginHostCore`): `PluginPointDecl` + `declarePoint` / `emitPointAsync` /
  `endPoint` —— 一个扩展点 = 一个能力 id (声明为 `impls: many` + `merge: first`, 只开 `impl`)
  + 一个同名广播频道。`emitPointAsync` 先发广播, 再按作用域调实现链; 没有实现行时
  直接按 `OK` + `null` 完成 ("没人实现 = 没意见")。
- `capability_chain.h` 的 `appendStage` 多一个可选 `scopeId` (空 = 不过滤)。
- **能力调用把调用方交回给提供者**: 阶段链了 `run_start` 时 `caller_host` 不再是 `nullptr`,
  而是发起这次调用的插件实例的主程序视图 (主程序自己发起时仍为空)。提供者要“代表调用方”
  做事 (例如 JS 引擎把脚本里的注册挂到发起插件上) 必须用它, 不能再用自己的 `host`。
- **插件在 stop 事务里可以调能力**: `OpCore::create` 新增 `callerMayStop` (只放宽调用方;
  被调一方仍按严格判定), `invoke_capability` 的调用方租约据此放宽 —— 插件 stop 里通知
  另一个插件撤销自己的资源不再被“provider is closed or disabled”拒掉。
- **启用级联顺序**: `enableImpl` 不再同步启用依赖者 —— 子插件的 start 往往直接用父插件的
  能力/工具, 早跑会拿到“能力不存在”。改为父插件 start 成功后 (`requestStartForEnable` 的
  收尾) 再级联启用。
- `api_abi_check.c`: 新增两张表"基线止于第一个追加成员"的静态断言。

## 0.2.0

- **应用名**: 新增 CMake 缓存变量 `PLUGINXX_APP_NAME` (默认 `pluginxx`), 以 PUBLIC 编译定义下发给
  所有使用方; 新增 `pluginxx/api/app.h` (`PLUGINXX_APP_NAME` / `PLUGINXX_APP_ID(name)` /
  `pluginxx::appIdPrefix()`)。主程序必须覆盖它, 否则通用表 IID 拼出来不是它以 `.` 开头的命名空间。
- **接口表 IID**: 10 张通用表的 IID 从字面量 `pluginxx.<表名>` 改成 `PLUGINXX_APP_ID("<表名>")`,
  即 `<应用名>.<表名>`; 表名部分仍然冻结, 应用名随构建配置变。不兼容: 主程序与插件必须用同一个
  应用名编译 (SDK 的 INTERFACE 定义统一下发), 否则插件按旧前缀查不到表。
- **官方标识前缀可配**: `PluginHostCore` 新增 `setOfficialPrefix()` / `officialPrefix()` /
  `isOfficialId()` 成员; 写死的 `detail::isOfficialId` 改成纯函数
  `detail::isOfficialIdWithPrefix(id, prefix)` (供测试与工具使用)。库内不再出现任何具体项目名。
- **诊断**: `queryGenericPluginIface` 未命中且 IID 以 `.<已知通用表名>` 结尾时记一条
  "应用名不一致" 的日志 (只提示, 不改行为)。
- 注释修正: `tables.h` 的 `capabilities` 版本写成 v4 (实际 v5); `README.md` 与 `tables_impl.h`
  的通用表列表写成 `events` (实际是 `broadcasts`)。

## 0.1.0

- 首个版本: 纯 C ABI 约定、通用接口表、插件运行时与插件 SDK 核心。
