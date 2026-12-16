/// 界面插槽目录: 主程序知道的插槽与变量。
///
/// 这张表本身是项目数据 (主程序在自己的定义文件里声明插槽, 再生成目录)。
/// 本头只固定形状, 让共享的界面注册表 (`pluginxx/host/ui_content.h`) 不必知道
/// 有哪些插槽也能规范化 id、校验依赖。
///
/// 插槽 kind 是自由文本 (现有目录里是 `item` / `insert` / ...): 本头把它当字符串
/// 保存, 从不解释。每个 kind 的含义 —— 内容是插进去、替换某个控件、作为页面正文,
/// 还是可选的 —— 也是项目数据; 不同项目, 或同一项目的两个前端 (终端与以后的 GUI),
/// 支持的 kind 可以不同。各主程序自己解析; 共享的界面运行时同样把
/// `SlotInfo::kind` 当文本保存, 原因相同。
///
/// 命名:
/// - 插槽 id 是点分字符串; 目录按一个 `prefix` 构建 (例如 `musicxx.ui.`),
///   既能接受完整 id, 也能接受去掉该前缀的短形式;
/// - 变量 id 要么是目录里的一项, 要么位于插件命名空间里
///   (`plugin.<pluginId>.<name>`)。
#ifndef PLUGINXX_HOST_UI_SLOTS_H
#define PLUGINXX_HOST_UI_SLOTS_H

#include <string>
#include <string_view>
#include <vector>

namespace pluginxx {
namespace host {

/// 主程序保留的一个插槽。
///
/// 两个字段都是借用的视图: [UiSlotCatalog] 会拷贝它们, 所以用字面量或临时字符串
/// 建出来的表之后依然有效。
struct UiSlotDecl {
  std::string_view id;   ///< 完整 id
  std::string_view kind; ///< 自由文本; 每个 kind 的含义由主程序决定
};

/// 主程序知道的插槽与变量的只读目录。
class UiSlotCatalog {
public:
  UiSlotCatalog() = default;

  /// [prefix] 是主程序的插槽命名空间, 含末尾的点 (`musicxx.ui.`);
  /// [slots] 保持声明顺序, [variables] 是已知变量 id 的列表。
  UiSlotCatalog(std::string_view prefix, std::vector<UiSlotDecl> slots,
                std::vector<std::string> variables);

  /// 拷贝时把声明的 id 指向副本自己那份 id。
  UiSlotCatalog(const UiSlotCatalog& other);
  UiSlotCatalog& operator=(const UiSlotCatalog& other);

  /// 移动保持视图有效 (id 的副本跟着缓冲区一起移动)。
  UiSlotCatalog(UiSlotCatalog&&) noexcept            = default;
  UiSlotCatalog& operator=(UiSlotCatalog&&) noexcept = default;

  /// 按完整 id 查插槽声明; id 不在表里时返回 null。
  const UiSlotDecl* find(std::string_view fullId) const;

  /// [fullId] 是否是主程序保留的插槽之一。
  bool contains(std::string_view fullId) const { return find(fullId) != nullptr; }

  /// 短形式 (不带 `prefix`) 转完整 id, 只对表里存在的 id 生效。
  ///
  /// 已经带前缀的 id、插件插槽 (`plugin.*`) 或表里不知道的 id 原样返回,
  /// 这样插件声明的插槽可以原样通过。
  std::string fullName(std::string_view raw) const;

  /// [id] 是否是主程序知道的变量。
  bool isKnownVariable(std::string_view id) const;

  /// 某个插槽的 kind 文本 (不知道时为空); 文本按目录里写的原样保存,
  /// 由主程序解释, 不在这里解释。
  std::string_view kindTextOf(std::string_view fullId) const;

  const std::vector<UiSlotDecl>& slots() const { return slots_; }

  std::string_view prefix() const { return prefix_; }

private:
  /// 让每个声明的 id 指向 `slotIds_` 里的自有副本。
  void bindIds();

  std::string prefix_;
  std::vector<UiSlotDecl> slots_;
  std::vector<std::string> slotIds_; ///< id 的自有副本 (UiSlotDecl 指向这里)
  std::vector<std::string> variables_;
};

} // namespace host
} // namespace pluginxx

#endif // PLUGINXX_HOST_UI_SLOTS_H
