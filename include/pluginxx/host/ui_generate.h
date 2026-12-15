/// Calling a plugin's UI generate function from the host side.
///
/// A generate function answers exactly once through `notify` — at once or later. What every
/// host has to do around it is the same:
/// - complete the request only once (a synchronous `notify` followed by a throw, or a throw
///   after an answer, must not end it twice);
/// - treat a thrown exception and a non-empty `error_out` as a failure, and free the
///   `error_out` memory;
/// - read the text out of the notify payload;
/// - hand the result back on the host's own thread.
///
/// [runUiGenerate] does the first three; the caller's [UiGenerateState::finish] callback
/// does the last one. This header needs the C ABI only (no asio, no host runtime), so any
/// host that drives the `ui` table can use it.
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

/// Shared state of one generate request.
///
/// Both the call that started it and the late `notify` hold this object, so whichever ends
/// the request first wins and the other one is ignored. Keeping it in a shared pointer (and
/// not inside the waiter) is what makes "plugin answers, then the host path fails" safe: the
/// state is still alive when the second completion arrives.
struct UiGenerateState {
  /// Set by the first completion; later ones do nothing.
  std::atomic<bool> done{false};

  /// Called once with the operator status and the text (may be empty). Runs on the thread
  /// that completed the request: the plugin thread for a late `notify`, the caller thread
  /// for a thrown exception or a non-empty `error_out`. Post to the host thread from here.
  std::function<void(int32_t, std::string_view)> finish;
};

/// Complete the request; only the first call takes effect.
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

/// What `PluginxxOperatorNotify::host_ud` points at until the plugin answers.
///
/// Freed inside [uiGenerateDone]. If the plugin never calls `notify` after the request was
/// completed for it (it threw, or filled `error_out`), that one small block stays allocated
/// on purpose: the notify pointer may still be used later, and keeping the waiter alive
/// makes such a late call harmless instead of a use-after-free.
struct UiGenerateWaiter {
  std::shared_ptr<UiGenerateState> state;
};

/// `notify->done` for a generated content result: reads the text and completes the request.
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

/// Run one generate function; never throws.
///
/// - `host` / `user_data` / `ctx_json` are handed to the plugin as they are; the context
///   must stay alive while the call runs;
/// - `state` is completed once: by a synchronous `notify`, by a late [uiGenerateDone], by a
///   thrown exception, or by a non-empty `error_out` (both as `PLUGINXX_OPERATOR_FAILED` with
///   the reason text);
/// - `freeError` releases the `error_out` memory; when null, the host vtable's `free` is
///   used ([pluginxx_host_free]).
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
  // Owned by the completion notify from here on (uiGenerateDone frees it).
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
    // Not accepted (for example a bad context): the plugin will not call notify, so the
    // request has to end here.
    completeUiGenerate(state, PLUGINXX_OPERATOR_FAILED, reason);
  }
}

} // namespace host
} // namespace pluginxx

#endif // PLUGINXX_HOST_UI_GENERATE_H
