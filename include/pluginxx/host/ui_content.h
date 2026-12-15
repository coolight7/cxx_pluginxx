/// Declarative UI registry: entries, content and plugin-declared slots.
///
/// The host owns one registry and touches it from its framework thread only (registration,
/// removal, snapshots). Generation and event delivery stay in the host: it decides where the
/// generate function runs and which event it pushes.
///
/// What lives here is the project independent part:
/// - the three record types and their storage, with insertion-order counters (`seq`) so
///   snapshots are stable under equal sort weights;
/// - the result cache of a content (`rev` grows on every generated result);
/// - the snapshot JSON used by the `<app>.ui` table (`id` / `type` / `data` / `slot` /
///   `inputs` / `rev` keys are the wire shape; the legacy names `shortId` / `depict` /
///   `deps` are no longer written — a host that still needs them for a scripting layer
///   writes them in its own bridge);
/// - detaching everything an instance owns when it stops or unloads.
///
/// Namespace and payload validation stay in the host: what a `title` is required for, and
/// which data fields are clamped, is project policy.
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

/// One registered declaration item (lifetime = the plugin instance).
struct UiEntry {
  std::string plugin;    ///< instance name
  std::string pluginId;  ///< plugin id
  std::string id;       ///< full id (plugin.<pluginId>.<name>)
  std::string type;     ///< slot id
  std::string dataJson; ///< declarative payload (JSON object)
  int32_t order = 0;
  uint64_t seq = 0; ///< registration order (keeps equal orders stable)

  /// Redraw counter: only a re-register or an explicit refresh bumps it.
  int32_t rev = 0;
};

/// One piece of content (a UI JSON generated on demand for a slot).
struct UiContent {
  std::string plugin;    ///< instance name
  std::string pluginId;  ///< plugin id
  std::string id;       ///< short id
  std::string fullId;   ///< plugin.<pluginId>.<id>
  std::string slot;     ///< full slot id
  std::string title;    ///< display name (empty = use the id)
  std::string depict;   ///< one line description (may be empty)
  std::string routesJson; ///< page routes (JSON array; only for page backgrounds)
  std::string depsJson;   ///< generation inputs (JSON array of variable ids)
  int32_t order = 0;
  int32_t minIntervalMs = 0;
  int32_t rev = 0; ///< result version (every generated result +1)
  uint64_t seq = 0; ///< registration order
  bool fromJs = false;
  PluginxxUiContentSpec spec{}; ///< copy (holds the generate function)

  /// Last generated result (kept so a failure does not blank the UI).
  std::string lastJson;   ///< UI JSON text
  std::string lastData;   ///< optional data JSON text
  bool hasResult = false;

  /// Generation inputs as a list (`depsJson` is the single source of truth)
  ///
  /// The parsed list is kept and reused until `depsJson` is assigned a new text.
  std::vector<std::string> inputs() const;

private:

  /// Parsed cache for [inputs] (inner bookkeeping; not part of the record's data)
  mutable std::string              inputsCacheText;
  mutable std::vector<std::string> inputsCache;
};

/// A slot declared by a plugin (its lifetime follows the plugin instance).
struct UiSlot {
  std::string plugin;
  std::string pluginId;
  std::string id;   ///< plugin.<pluginId>.ui.<name>
  std::string kind; ///< "insert" / "replace"
  uint64_t seq = 0;
};

/// Result of [UiRegistry::detachOwner]: which tables actually changed.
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

  /// Content a plugin put on one slot (empty [pluginId] = any owner).
  std::vector<UiContent*> contentsOn(std::string_view pluginId,
                                     std::string_view slot);

  /// Store one generated result and bump `rev` (no payload JSON is built).
  ///
  /// Same result rules as [buildContentPayload]: `jsonText` may be the wrapper
  /// `{"json":…,"data":…}` or a plain UI JSON, and a non-empty [error] keeps the last good
  /// result. `outJson` receives the stored UI JSON and `outData` its `data` part (null when
  /// absent) — parsed once, so callers that only need the JSON do not parse `lastJson` back.
  /// Returns false when the content is gone.
  bool storeContentResult(std::string_view fullId,
                          std::string_view jsonText,
                          std::string_view error,
                          utilxx_base::Json* outJson = nullptr,
                          utilxx_base::Json* outData = nullptr);

  /// Build the payload of one generated result and bump its `rev`.
  ///
  /// Shape: `{"slot","id","shortId","plugin","rev","json"|"error"}`. `jsonText` may be the
  /// wrapper `{"json":…,"data":…}` or a plain UI JSON. [error] non-empty means this attempt
  /// failed; the last good result is kept. Returns an empty string when the content is gone.
  /// Same as [storeContentResult] followed by serializing the payload.
  std::string buildContentPayload(std::string_view fullId,
                                  std::string_view jsonText,
                                  std::string_view error);

  /// Snapshot of the declaration items (`[]` when none); sorted by type / order / seq.
  std::string entriesJson(std::string_view pluginId = {}) const;

  /// Snapshot of the content registry; sorted by slot / order / seq.
  ///
  /// Wire shape of one item: `id` (full name), `short`, `plugin`, `slot`, `title`,
  /// `subtitle`, `routes`, `order`, `minIntervalMs`, `inputs`, `rev`.
  std::string contentsJson(std::string_view pluginId = {}) const;

  /// Snapshot of one content as the registry wire shape (empty when it is gone).
  std::string contentJson(std::string_view fullId) const;

  /// Snapshot of the slot table: the host's reserved slots plus the declared ones.
  std::string slotsJson(const UiSlotCatalog& catalog,
                        std::string_view pluginId = {}) const;

  /// Drop everything [instanceName] owns (called when it stops or unloads).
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
