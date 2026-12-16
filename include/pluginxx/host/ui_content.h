/// 声明式界面注册表: 声明项、内容与插件声明的插槽。
///
/// 主程序持有一份注册表, 只在自己的框架线程上操作它 (注册、移除、快照)。
/// 生成与事件投递留在主程序里: 由它决定生成函数在哪跑、推哪个事件。
///
/// 这里放的是与项目无关的部分:
/// - 三种记录类型及其存储, 带按插入顺序递增的计数 (`seq`), 使排序权重相同时
///   快照顺序仍然稳定;
/// - 内容的结果缓存 (`rev` 每生成出一份结果加一);
/// - `<app>.ui` 表用的快照 JSON (`id` / `type` / `data` / `slot` /
///   `inputs` / `rev` 这些键是传输形状; 旧名 `shortId` / `depict` /
///   `deps` 不再写出 —— 还需要它们的脚本层由主程序在自己的桥接里补);
/// - 实例停止或卸载时摘下它拥有的全部内容。
///
/// 命名空间与数据校验留在主程序: `title` 哪些场景必填、哪些数据字段要裁剪,
/// 都属于项目规则。
#ifndef PLUGINXX_HOST_UI_CONTENT_H
#define PLUGINXX_HOST_UI_CONTENT_H

#include "pluginxx/api/ui.h"
#include "pluginxx/host/ui_slots.h"

#include "utilxx_base/json.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace pluginxx {
namespace host {

/// 一个已注册的声明项 (生命周期 = 插件实例)。
struct UiEntry {
  std::string plugin;    ///< 实例名
  std::string pluginId;  ///< 插件 id
  std::string id;       ///< 完整 id (plugin.<pluginId>.<name>)
  std::string type;     ///< 插槽 id
  std::string dataJson; ///< 声明数据 (JSON 对象)
  int32_t order = 0;
  uint64_t seq = 0; ///< 注册顺序 (权重相同时保持稳定)

  /// 重绘计数: 只有重复注册或显式刷新才会加一。
  int32_t rev = 0;
};

/// 一条内容 (按需为插槽生成的 UI JSON)。
struct UiContent {
  std::string plugin;    ///< 实例名
  std::string pluginId;  ///< 插件 id
  std::string id;       ///< 短 id
  std::string fullId;   ///< plugin.<pluginId>.<id>
  std::string slot;     ///< 完整插槽 id
  std::string title;    ///< 显示名 (空 = 用 id)
  std::string depict;   ///< 一行说明 (可以为空)
  std::string routesJson; ///< 页面路由 (JSON 数组; 只对页面背景有意义)
  std::string depsJson;   ///< 生成输入 (变量 id 的 JSON 数组)
  int32_t order = 0;
  int32_t minIntervalMs = 0;
  int32_t rev = 0; ///< 结果版本 (每生成出一份结果 +1)
  uint64_t seq = 0; ///< 注册顺序
  bool fromJs = false;
  PluginxxUiContentSpec spec{}; ///< 副本 (持有生成函数)

  /// 最后一份生成结果 (保留它, 失败时界面不会变空)。
  std::string lastJson;   ///< UI JSON 文本
  std::string lastData;   ///< 可选的数据 JSON 文本
  bool hasResult = false;

  /// 生成输入列表 (`depsJson` 是唯一来源)
  ///
  /// 解析好的列表会保留复用, 直到 `depsJson` 被写入新文本。
  std::vector<std::string> inputs() const;

private:

  /// [inputs] 的解析缓存 (内部记账用; 不属于记录的数据)
  mutable std::string              inputsCacheText;
  mutable std::vector<std::string> inputsCache;
};

/// 插件声明的插槽 (生命周期跟随插件实例)。
struct UiSlot {
  std::string plugin;
  std::string pluginId;
  std::string id;   ///< plugin.<pluginId>.ui.<name>
  std::string kind; ///< "insert" / "replace"
  uint64_t seq = 0;
};

/// [UiRegistry::detachOwner] 的结果: 哪些表真的变了。
struct UiDetachResult {
  bool entries = false;
  bool contents = false;
  bool slots = false;

  bool any() const { return entries || contents || slots; }
};

/* ==================== 注册期公共规则 ==================== */

/// 解析内容注册里的字符串列表字段 (`deps_json` / `routes_json`)
///
/// - 空文本与 JSON `null` 都算空列表;
/// - 其它情况必须是 JSON 字符串数组, [requireNonEmpty] 为真时每个元素还必须非空;
/// - 形状不对返回 false 并在 [err] 写原因 (字段名 + 期望形状), 调用方可以再拼自己的前缀。
bool parseContentStringList(std::string_view text,
                            std::string_view field,
                            bool requireNonEmpty,
                            std::vector<std::string>* out,
                            std::string* err);

/// 把注册 spec 的字段与生成函数写进 [content] (注册期公共部分)
///
/// - 校验 `deps_json` / `routes_json` 的形状 (见 [parseContentStringList]); 依赖本身是否可用
///   (广播是否已声明、是否属于本插件) 由主程序管, 它拿到解析好的 `inputs()` 后自己查;
/// - 不碰 `plugin` / `pluginId` / `id` / `fullId` / `slot` / `seq` / `rev` 与上一次结果:
///   这些由主程序定 (覆盖注册时另见 [inheritContentResult]);
/// - `spec` 只保留下一次生成要用的函数与参数, 入参里的字符串视图不再存 (调用返回后失效)。
/// 形状不对返回 false 并在 [err] 写原因。
bool applyContentSpec(UiContent& content,
                      const PluginxxUiContentSpec& spec,
                      std::string* err);

/// 覆盖注册同一份内容时沿用上一份的注册顺序与上一次生成结果
///
/// 只搬 `seq` / `rev` / `lastJson` / `lastData` / `hasResult`: 界面还能看到上次生成的内容,
/// 读注册表的地方也不用等下一次生成。
void inheritContentResult(UiContent& content, const UiContent& existing);

class UiRegistry {
public:
  using EntryMap = std::map<std::string, UiEntry, std::less<>>;
  using ContentMap = std::map<std::string, UiContent, std::less<>>;
  using SlotMap = std::map<std::string, UiSlot, std::less<>>;

  EntryMap& entries() { return entries_; }
  const EntryMap& entries() const { return entries_; }
  ContentMap& contents() { return contents_; }
  const ContentMap& contents() const { return contents_; }
  SlotMap& pluginSlots() { return pluginSlots_; }
  const SlotMap& pluginSlots() const { return pluginSlots_; }

  uint64_t nextEntrySeq() { return ++entrySeq_; }
  uint64_t nextContentSeq() { return ++contentSeq_; }
  uint64_t nextSlotSeq() { return ++slotSeq_; }

  UiEntry* findEntry(std::string_view fullId);
  UiContent* findContent(std::string_view fullId);

  /// 某插件放在某插槽上的内容 (空的 [pluginId] = 不限属主)。
  std::vector<UiContent*> contentsOn(std::string_view pluginId,
                                     std::string_view slot);

  /// 存一份生成结果并把 `rev` 加一 (不拼结果 JSON)。
  ///
  /// 结果规则与 [buildContentPayload] 相同: `jsonText` 可以是包装形式
  /// `{"json":…,"data":…}` 或纯 UI JSON, 且 [error] 非空时保留上一份有效
  /// 结果。`outJson` 收到存下的 UI JSON, `outData` 收到它的 `data` 部分 (没有时为
  /// null) —— 只解析一次, 只要 JSON 的调用方不必再解析 `lastJson`。
  /// 内容已经不存在时返回 false。
  bool storeContentResult(std::string_view fullId,
                          std::string_view jsonText,
                          std::string_view error,
                          utilxx_base::Json* outJson = nullptr,
                          utilxx_base::Json* outData = nullptr);

  /// 拼一份生成结果的数据并推进它的 `rev`。
  ///
  /// 形状: `{"slot","id","shortId","plugin","rev","json"|"error"}`。`jsonText` 可以是
  /// 包装形式 `{"json":…,"data":…}` 或纯 UI JSON。[error] 非空表示这次尝试
  /// 失败, 上一份有效结果保留。内容不存在时返回空字符串。
  /// 等于先调 [storeContentResult] 再把数据序列化。
  std::string buildContentPayload(std::string_view fullId,
                                  std::string_view jsonText,
                                  std::string_view error);

  /// 声明项的快照 (没有时为 `[]`); 按 type / order / seq 排序。
  std::string entriesJson(std::string_view pluginId = {}) const;

  /// 内容注册表的快照; 按 slot / order / seq 排序。
  ///
  /// 单条内容的传输形状: `id` (完整名), `short`, `plugin`, `slot`, `title`,
  /// `subtitle`, `routes`, `order`, `minIntervalMs`, `inputs`, `rev`。
  std::string contentsJson(std::string_view pluginId = {}) const;

  /// 单条内容按注册表传输形状的快照 (不存在时为空)。
  std::string contentJson(std::string_view fullId) const;

  /// 插槽表的快照: 主程序保留的插槽加上插件声明的。
  std::string slotsJson(const UiSlotCatalog& catalog,
                        std::string_view pluginId = {}) const;

  /// 摘下 [instanceName] 拥有的全部内容 (在它停止或卸载时调用)。
  UiDetachResult detachOwner(std::string_view instanceName);

private:
  EntryMap entries_;
  ContentMap contents_;
  SlotMap pluginSlots_;
  uint64_t entrySeq_ = 0;
  uint64_t contentSeq_ = 0;
  uint64_t slotSeq_ = 0;
};

} // namespace host
} // namespace pluginxx

#endif // PLUGINXX_HOST_UI_CONTENT_H
