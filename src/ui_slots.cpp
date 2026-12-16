#include "pluginxx/host/ui_slots.h"

#include <utility>

namespace pluginxx {
namespace host {

UiSlotCatalog::UiSlotCatalog(std::string_view prefix,
                             std::vector<UiSlotDecl> slots,
                             std::vector<std::string> variables)
    : prefix_(prefix), slots_(std::move(slots)),
      variables_(std::move(variables)) {
  bindIds();
}

UiSlotCatalog::UiSlotCatalog(const UiSlotCatalog& other) { *this = other; }

UiSlotCatalog& UiSlotCatalog::operator=(const UiSlotCatalog& other) {
  if (this == &other) {
    return *this;
  }
  prefix_    = other.prefix_;
  slots_     = other.slots_;
  variables_ = other.variables_;
  // 拷贝出来的声明仍指向 `other` 的 id, 要等这里重新绑定后才指向自己的。
  bindIds();
  return *this;
}

void UiSlotCatalog::bindIds() {
  // 声明指向这里持有的 id, 所以调用方的字符串释放后目录仍然有效。
  slotIds_.clear();
  slotIds_.reserve(slots_.size());
  for (const UiSlotDecl& slot : slots_) {
    slotIds_.emplace_back(slot.id);
  }
  for (size_t i = 0; i < slots_.size(); ++i) {
    slots_[i].id = slotIds_[i];
  }
}

const UiSlotDecl* UiSlotCatalog::find(std::string_view fullId) const {
  for (const UiSlotDecl& slot : slots_) {
    if (fullId == slot.id) {
      return &slot;
    }
  }
  return nullptr;
}

std::string UiSlotCatalog::fullName(std::string_view raw) const {
  std::string text{raw};
  if (text.empty() || text.rfind(prefix_, 0) == 0 ||
      text.rfind("plugin.", 0) == 0) {
    return text;
  }
  std::string full = prefix_ + text;
  return contains(full) ? full : text;
}

bool UiSlotCatalog::isKnownVariable(std::string_view id) const {
  for (const std::string& variable : variables_) {
    if (id == variable) {
      return true;
    }
  }
  return false;
}

std::string_view UiSlotCatalog::kindTextOf(std::string_view fullId) const {
  const UiSlotDecl* slot = find(fullId);
  if (nullptr == slot) {
    return {};
  }
  return slot->kind;
}

} // namespace host
} // namespace pluginxx
