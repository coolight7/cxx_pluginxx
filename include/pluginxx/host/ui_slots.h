/// UI slot catalog: the slots and variables a host knows about.
///
/// The table itself is project data (a host declares its slots in its own definition file
/// and generates a catalog from it). This header only fixes the shape so the shared UI
/// registry (`pluginxx/host/ui_content.h`) can normalize ids and validate dependencies
/// without knowing which slots exist.
///
/// A slot kind is free text (`item` / `insert` / ... in the catalogs shipped so far): this
/// header keeps it as a string and never interprets it. What a kind means — whether content
/// is inserted, replaces a widget, is a page body, is selectable — is project data too;
/// different projects, or two front ends of one project (terminal vs. a future GUI), may
/// support different kinds. Each host parses them itself; the shared UI runtime also keeps
/// `SlotInfo::kind` as text for the same reason.
///
/// Naming:
/// - a slot id is a dotted string; the catalog is built with one `prefix` (for example
///   `musicxx.ui.`) and accepts either the full id or the short form without that prefix;
/// - a variable id is either a catalog entry or lives in a plugin namespace
///   (`plugin.<pluginId>.<name>`).
#ifndef PLUGINXX_HOST_UI_SLOTS_H
#define PLUGINXX_HOST_UI_SLOTS_H

#include <string>
#include <string_view>
#include <vector>

namespace pluginxx {
namespace host {

/// One slot the host reserves.
///
/// Both fields are borrowed views: [UiSlotCatalog] copies them, so a table built from
/// literals or from temporary strings stays valid afterwards.
struct UiSlotDecl {
  std::string_view id;   ///< full id
  std::string_view kind; ///< free text; the host decides what each kind means
};

/// Immutable catalog of the slots and variables a host knows.
class UiSlotCatalog {
public:
  UiSlotCatalog() = default;

  /// [prefix] is the host's slot namespace including the trailing dot (`musicxx.ui.`);
  /// [slots] keeps the declaration order, [variables] is the list of known variable ids.
  UiSlotCatalog(std::string_view prefix, std::vector<UiSlotDecl> slots,
                std::vector<std::string> variables);

  /// Copying re-points the declarations at the copy's own id copies.
  UiSlotCatalog(const UiSlotCatalog& other);
  UiSlotCatalog& operator=(const UiSlotCatalog& other);

  /// Moving keeps the views valid (the id copies move with the buffer).
  UiSlotCatalog(UiSlotCatalog&&) noexcept            = default;
  UiSlotCatalog& operator=(UiSlotCatalog&&) noexcept = default;

  /// Slot declaration by full id; null when the id is not in the table.
  const UiSlotDecl* find(std::string_view fullId) const;

  /// Whether [fullId] is one of the slots the host reserves.
  bool contains(std::string_view fullId) const { return find(fullId) != nullptr; }

  /// Short form (without `prefix`) to full id, for ids that exist in the table.
  ///
  /// An id that already has the prefix, a plugin slot (`plugin.*`) or an id the table does
  /// not know is returned unchanged, so a plugin-declared slot passes through.
  std::string fullName(std::string_view raw) const;

  /// Whether [id] is a variable the host knows.
  bool isKnownVariable(std::string_view id) const;

  /// Kind text of a slot (empty when unknown); the text is kept as written in the catalog
  /// and interpreted by the host, not here.
  std::string_view kindTextOf(std::string_view fullId) const;

  const std::vector<UiSlotDecl>& slots() const { return slots_; }

  std::string_view prefix() const { return prefix_; }

private:
  /// Point every declaration id at the owned copy in `slotIds_`.
  void bindIds();

  std::string prefix_;
  std::vector<UiSlotDecl> slots_;
  std::vector<std::string> slotIds_; ///< owned copy of the ids (UiSlotDecl points here)
  std::vector<std::string> variables_;
};

} // namespace host
} // namespace pluginxx

#endif // PLUGINXX_HOST_UI_SLOTS_H
