/// 在主程序侧调用插件的界面生成函数。
///
/// 生成函数通过 `notify` 恰好回答一次 —— 可能立刻, 也可能稍后。每个主程序围绕
/// 它要做的事都一样:
/// - 请求只能完成一次 (同步 `notify` 之后再抛异常, 或回答之后再抛异常,
///   都不能结束两次);
/// - 抛出的异常与非空的 `error_out` 都按失败处理, 并释放
///   `error_out` 指向的内存;
/// - 从 notify 的数据里读出文本;
/// - 把结果交回主程序自己的线程。
///
/// 前三件由 [runUiGenerate] 做; 最后一件由调用方给的 [UiGenerateState::finish] 回调
/// 做。本头只依赖 C ABI (不需要 asio, 也不需要主程序运行时), 所以任何
/// 驱动 `ui` 表的主程序都能用。
#ifndef PLUGINXX_HOST_UI_GENERATE_H
#define PLUGINXX_HOST_UI_GENERATE_H

#include "pluginxx/api/abi.h"

#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace pluginxx {
namespace host {

/// 一次生成请求的共享状态。
///
/// 发起它的调用和晚到的 `notify` 都持有这个对象, 谁先结束请求谁生效, 另一个
/// 被忽略。把它放在共享指针里 (而不是放在等待方里), 才能保证"插件回答了,
/// 主程序侧却失败了"这种情况是安全的: 第二次完成到达时状态还活着。
struct UiGenerateState {
  /// 首次完成时置位; 之后的完成什么都不做。
  std::atomic<bool> done{false};

  /// 用操作状态与文本 (可能为空) 调用一次。在完成请求的那个线程上运行:
  /// 晚到的 `notify` 是插件线程, 抛异常或非空 `error_out` 是调用方线程。
  /// 从这里把结果投递回主程序线程。
  std::function<void(int32_t, std::string_view)> finish;
};

/// 完成请求; 只有第一次调用生效。
inline void completeUiGenerate(const std::shared_ptr<UiGenerateState>& state,
                               int32_t status,
                               std::string_view payload) {
  if (!state || state->done.exchange(true)) {
    return;
  }
  if (state->finish) {
    state->finish(status, payload);
  }
}

/// 在插件回答之前, `PluginxxOperatorNotify::host_ud` 指向的对象。
///
/// 在 [uiGenerateDone] 里释放。如果请求已经被完成 (它抛了异常, 或填了
/// `error_out`) 之后插件仍不调 `notify`, 这块小内存是有意留着的:
/// notify 指针稍后可能还会被使用, 让等待对象活着可以让这种晚到的调用
/// 无害, 而不是访问已释放内存。
struct UiGenerateWaiter {
  std::shared_ptr<UiGenerateState> state;
};

/// 生成内容结果用的 `notify->done`: 读出文本并完成请求。
inline void PLUGINXX_CALL uiGenerateDone(void* ud,
                                         int32_t status,
                                         const PluginxxStringView* payload) {
  std::unique_ptr<UiGenerateWaiter> waiter{static_cast<UiGenerateWaiter*>(ud)};
  if (!waiter) {
    return;
  }
  const std::string_view text =
      (payload && payload->data && payload->size > 0)
          ? std::string_view{payload->data, static_cast<size_t>(payload->size)}
          : std::string_view{};
  completeUiGenerate(waiter->state, status, text);
}

/// 运行一次生成函数; 不抛异常。
///
/// - `host` / `user_data` / `ctx_json` 原样交给插件; 调用期间上下文
///   必须保持有效;
/// - `state` 只会完成一次: 同步的 `notify`、晚到的 [uiGenerateDone]、抛出的
///   异常, 或非空的 `error_out` (后两者都按 `PLUGINXX_OPERATOR_FAILED`, 文本是原因);
/// - `freeError` 释放 `error_out` 的内存; 为空时用主程序表里的 `free`
///   ([pluginxx_host_free])。
inline void runUiGenerate(
    void(PLUGINXX_CALL* generate)(const PluginxxHost*,
                                  const PluginxxStringView*,
                                  void*,
                                  const PluginxxOperatorNotify*,
                                  PluginxxString*),
    const PluginxxHost* host,
    void* user_data,
    std::string_view contextJson,
    const std::shared_ptr<UiGenerateState>& state,
    void (*freeError)(void* ptr) = nullptr) {
  if (!state) {
    return;
  }
  if (!generate) {
    // 没有生成函数也要把请求结束掉，否则调用方会一直等一个不会来的结果
    completeUiGenerate(state, PLUGINXX_OPERATOR_FAILED, "the generate function is unavailable");
    return;
  }
  // 从这里起由完成时的 notify 持有 (uiGenerateDone 释放它)。
  auto* waiter = new UiGenerateWaiter{state};
  const PluginxxOperatorNotify notify{&uiGenerateDone, waiter};
  const auto releaseError = [&](PluginxxString* out) {
    if (out == nullptr || out->data == nullptr) {
      return;
    }
    if (freeError != nullptr) {
      freeError(out->data);
    } else {
      pluginxx_host_free(host, out->data);
    }
    *out = PluginxxString{};
  };

  const PluginxxStringView ctxView{contextJson.data(),
                                   static_cast<uint64_t>(contextJson.size())};
  PluginxxString errorOut{};
  try {
    generate(host, &ctxView, user_data, &notify, &errorOut);
  } catch (const std::exception& e) {
    releaseError(&errorOut);
    completeUiGenerate(state, PLUGINXX_OPERATOR_FAILED, e.what());
    return;
  } catch (...) {
    releaseError(&errorOut);
    completeUiGenerate(state,
                       PLUGINXX_OPERATOR_FAILED,
                       "the generate function threw an unknown exception");
    return;
  }
  if (errorOut.data != nullptr) {
    const std::string reason{errorOut.data, static_cast<size_t>(errorOut.size)};
    releaseError(&errorOut);
    // 没被受理 (例如上下文不对): 插件不会调 notify, 所以请求
    // 要在这里结束。
    completeUiGenerate(state, PLUGINXX_OPERATOR_FAILED, reason);
  }
}

} // namespace host
} // namespace pluginxx

#endif // PLUGINXX_HOST_UI_GENERATE_H
