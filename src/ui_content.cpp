#include "pluginxx/host/ui_content.h"

#include "utilxx_base/json.h"

#include <algorithm>

namespace pluginxx {
namespace host {

namespace {

using utilxx_base::Json;

Json parseSafe(std::string_view text) {
  if (text.empty()) {
    return Json{};
  }
  try {
    return Json::parse(text);
  } catch (...) {
    return Json{};
  }
}

/// 一份内容在注册表快照 / 单条事件里的形状
///
/// 只写规范名 (`short` / `subtitle` / `inputs`): 旧名 `shortId` / `depict` / `deps`
/// 只在给 JS 插件拼对象时另写一份 (见各主程序的 JS 桥)。
Json contentItemJson(const UiContent& content) {
  Json item;
  item["id"] = content.fullId;
  item["short"] = content.id;
  item["plugin"] = content.pluginId;
  item["slot"] = content.slot;
  // The display name has to be known before the content exists (selectable slots).
  if (!content.title.empty()) {
    item["title"] = content.title;
  }
  if (!content.depict.empty()) {
    item["subtitle"] = content.depict;
  }
  if (!content.routesJson.empty() && content.routesJson != "[]") {
    item["routes"] = parseSafe(content.routesJson);
  }
  item["order"] = content.order;
  item["minIntervalMs"] = content.minIntervalMs;
  item["inputs"] = parseSafe(content.depsJson);
  item["rev"] = content.rev;
  return item;
}

} // namespace

/* ==================== 注册期公共规则 ==================== */

namespace {

std::string_view viewText(const PluginxxStringView& view) {
  if (view.data == nullptr || view.size == 0) {
    return {};
  }
  return std::string_view{view.data, static_cast<size_t>(view.size)};
}

} // namespace

bool parseContentStringList(std::string_view text,
                            std::string_view field,
                            bool requireNonEmpty,
                            std::vector<std::string>* out,
                            std::string* err) {
  if (out != nullptr) {
    out->clear();
  }
  if (text.empty()) {
    return true;
  }
  Json parsed;
  try {
    parsed = Json::parse(text);
  } catch (...) {
    if (err != nullptr) {
      *err = std::string{field} + " must be a JSON string array";
    }
    return false;
  }
  if (parsed.is_null()) {
    return true;
  }
  if (!parsed.is_array()) {
    if (err != nullptr) {
      *err = std::string{field} + " must be a JSON string array";
    }
    return false;
  }
  std::vector<std::string> items;
  items.reserve(parsed.size());
  for (const Json& item : parsed) {
    if (!item.is_string()) {
      if (err != nullptr) {
        *err = std::string{field} + " must be a JSON string array";
      }
      return false;
    }
    std::string value = item.get<std::string>();
    if (requireNonEmpty && value.empty()) {
      if (err != nullptr) {
        *err = std::string{field} + " must not contain an empty string";
      }
      return false;
    }
    items.push_back(std::move(value));
  }
  if (out != nullptr) {
    *out = std::move(items);
  }
  return true;
}

bool applyContentSpec(UiContent& content,
                      const PluginxxUiContentSpec& spec,
                      std::string* err) {
  std::vector<std::string> deps;
  if (!parseContentStringList(viewText(spec.deps_json), "deps", true, &deps, err)) {
    return false;
  }
  std::vector<std::string> routes;
  if (!parseContentStringList(viewText(spec.routes_json), "routes", true, &routes, err)) {
    return false;
  }
  content.title = std::string{viewText(spec.title)};
  content.depict = std::string{viewText(spec.depict)};
  // 存规范化后的文本: `inputs()` 与快照都不用再处理 "null" / 空白
  Json depsJson = Json::array();
  for (const std::string& dep : deps) {
    depsJson.push_back(dep);
  }
  content.depsJson = depsJson.dump();
  Json routesJson = Json::array();
  for (const std::string& route : routes) {
    routesJson.push_back(route);
  }
  content.routesJson = routesJson.dump();
  content.order = spec.order;
  content.minIntervalMs = spec.min_interval_ms;
  // 入参里的字符串视图在调用返回后失效: 只留生成函数与它的参数
  content.spec = PluginxxUiContentSpec{};
  content.spec.version = spec.version;
  content.spec.struct_size = spec.struct_size;
  content.spec.order = spec.order;
  content.spec.min_interval_ms = spec.min_interval_ms;
  content.spec.generate = spec.generate;
  content.spec.user_data = spec.user_data;
  return true;
}

void inheritContentResult(UiContent& content, const UiContent& existing) {
  content.seq = existing.seq;
  content.rev = existing.rev;
  content.lastJson = existing.lastJson;
  content.lastData = existing.lastData;
  content.hasResult = existing.hasResult;
}

UiEntry* UiRegistry::findEntry(std::string_view fullId) {
  auto it = entries_.find(std::string{fullId});
  return it == entries_.end() ? nullptr : &it->second;
}

UiContent* UiRegistry::findContent(std::string_view fullId) {
  auto it = contents_.find(std::string{fullId});
  return it == contents_.end() ? nullptr : &it->second;
}

std::vector<std::string> UiContent::inputs() const {
  // depsJson 改过（重新注册）就重新解析，否则用上次的结果
  if (inputsCacheText == depsJson) {
    return inputsCache;
  }
  std::vector<std::string> out;
  Json parsed = parseSafe(depsJson);
  if (parsed.is_array()) {
    for (const Json& item : parsed) {
      if (item.is_string()) {
        out.emplace_back(item.get_string_view());
      }
    }
  }
  inputsCacheText = depsJson;
  inputsCache = out;
  return out;
}

std::vector<UiContent*> UiRegistry::contentsOn(std::string_view pluginId,
                                               std::string_view slot) {
  std::vector<UiContent*> out;
  for (auto& [key, content] : contents_) {
    (void)key;
    if ((!pluginId.empty() && content.pluginId != pluginId) ||
        content.slot != slot) {
      continue;
    }
    out.push_back(&content);
  }
  std::sort(out.begin(), out.end(), [](const UiContent* a, const UiContent* b) {
    if (a->order != b->order) {
      return a->order < b->order;
    }
    return a->seq < b->seq;
  });
  return out;
}

bool UiRegistry::storeContentResult(std::string_view fullId,
                                    std::string_view jsonText,
                                    std::string_view error,
                                    utilxx_base::Json* outJson,
                                    utilxx_base::Json* outData) {
  UiContent* content = findContent(fullId);
  if (nullptr == content) {
    return false;
  }
  ++content->rev;
  if (error.empty()) {
    // The generator answers {"json": …, "data": …}; a plain UI JSON is accepted too.
    Json body = parseSafe(jsonText);
    utilxx_base::Json docJson;
    utilxx_base::Json dataJson;
    if (body.is_object() && body.contains("json")) {
      docJson = body["json"];
      dataJson = body.contains("data") ? body["data"] : utilxx_base::Json{};
      content->lastJson = docJson.dump();
      content->lastData = body.contains("data") ? dataJson.dump() : std::string{};
    } else {
      docJson = body;
      content->lastJson = body.is_null() ? std::string{"null"} : body.dump();
      content->lastData.clear();
    }
    content->hasResult = true;
    if (outJson != nullptr) {
      *outJson = std::move(docJson);
    }
    if (outData != nullptr) {
      *outData = std::move(dataJson);
    }
  }
  return true;
}

std::string UiRegistry::buildContentPayload(std::string_view fullId,
                                           std::string_view jsonText,
                                           std::string_view error) {
  // 存结果时已经把文本解过一次了：直接用它的出参拼载荷，不再把 lastJson / lastData
  // 文本重新解析一遍
  utilxx_base::Json docJson;
  utilxx_base::Json dataJson;
  if (!storeContentResult(fullId, jsonText, error, &docJson, &dataJson)) {
    return {};
  }
  UiContent* content = findContent(fullId);
  if (nullptr == content) {
    return {};
  }
  Json payload;
  payload["slot"] = content->slot;
  payload["id"] = content->fullId;
  // `short` is the new name, `shortId` stays for clients that still read it
  payload["shortId"] = content->id;
  payload["short"] = content->id;
  payload["plugin"] = content->pluginId;
  payload["rev"] = content->rev;
  if (!error.empty()) {
    payload["error"] = std::string{error};
  } else if (content->hasResult) {
    payload["json"] = std::move(docJson);
    if (!content->lastData.empty()) {
      payload["data"] = std::move(dataJson);
    }
  }
  return payload.dump();
}

std::string UiRegistry::entriesJson(std::string_view pluginId) const {
  std::vector<const UiEntry*> items;
  items.reserve(entries_.size());
  for (const auto& [key, entry] : entries_) {
    (void)key;
    if (pluginId.empty() || entry.pluginId == pluginId) {
      items.push_back(&entry);
    }
  }
  std::sort(items.begin(), items.end(), [](const UiEntry* a, const UiEntry* b) {
    if (a->type != b->type) {
      return a->type < b->type;
    }
    if (a->order != b->order) {
      return a->order < b->order;
    }
    return a->seq < b->seq;
  });
  Json array = Json::array();
  for (const UiEntry* entry : items) {
    Json item;
    item["id"] = entry->id;
    item["plugin"] = entry->pluginId;
    // `slot` is the new name, `type` stays for hosts that still read it
    item["type"] = entry->type;
    item["slot"] = entry->type;
    item["order"] = entry->order;
    item["rev"] = entry->rev;
    item["data"] = parseSafe(entry->dataJson);
    array.push_back(std::move(item));
  }
  return array.dump();
}

std::string UiRegistry::contentsJson(std::string_view pluginId) const {
  std::vector<const UiContent*> items;
  items.reserve(contents_.size());
  for (const auto& [key, content] : contents_) {
    (void)key;
    if (pluginId.empty() || content.pluginId == pluginId) {
      items.push_back(&content);
    }
  }
  std::sort(items.begin(), items.end(),
            [](const UiContent* a, const UiContent* b) {
              if (a->slot != b->slot) {
                return a->slot < b->slot;
              }
              if (a->order != b->order) {
                return a->order < b->order;
              }
              return a->seq < b->seq;
            });
  Json array = Json::array();
  for (const UiContent* content : items) {
    array.push_back(contentItemJson(*content));
  }
  return array.dump();
}

std::string UiRegistry::contentJson(std::string_view fullId) const {
  auto it = contents_.find(std::string{fullId});
  if (it == contents_.end()) {
    return {};
  }
  return contentItemJson(it->second).dump();
}

std::string UiRegistry::slotsJson(const UiSlotCatalog& catalog,
                                  std::string_view pluginId) const {
  Json array = Json::array();
  for (const UiSlotDecl& slot : catalog.slots()) {
    Json item;
    item["id"] = slot.id;
    item["kind"] = slot.kind;
    item["owner"] = "";
    array.push_back(std::move(item));
  }
  for (const auto& [id, slot] : pluginSlots_) {
    if (!pluginId.empty() && slot.pluginId != pluginId) {
      continue;
    }
    Json item;
    item["id"] = slot.id;
    item["kind"] = slot.kind;
    item["owner"] = slot.pluginId;
    array.push_back(std::move(item));
  }
  return array.dump();
}

UiDetachResult UiRegistry::detachOwner(std::string_view instanceName) {
  UiDetachResult result;
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (it->second.plugin == instanceName) {
      it = entries_.erase(it);
      result.entries = true;
    } else {
      ++it;
    }
  }
  for (auto it = contents_.begin(); it != contents_.end();) {
    if (it->second.plugin == instanceName) {
      it = contents_.erase(it);
      result.contents = true;
    } else {
      ++it;
    }
  }
  for (auto it = pluginSlots_.begin(); it != pluginSlots_.end();) {
    if (it->second.plugin == instanceName) {
      it = pluginSlots_.erase(it);
      result.slots = true;
    } else {
      ++it;
    }
  }
  return result;
}

} // namespace host
} // namespace pluginxx
