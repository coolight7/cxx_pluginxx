/// pluginxx 插件统一 Operation 驱动器 (主程序内部, 非 ABI)
///
/// 职责: 把"插件启动一个异步操作 → 主程序记账 → 完成/取消 → 唤醒等待者"这条流程
/// 统一到一处, 使工具/通知/能力/图节点/后台任务与生命周期入口共用同一套完成协议。
///
/// 完成协议要点 (与 ABI 约定一致):
/// - 插件必须**恰好回调一次** `notify.done`; 同步返回且不 done 视为拒绝;
/// - 完成通知可从任意线程发出, 由本驱动器投递回主程序 IO 线程提交终态;
/// - 取消是协作式的: `cancel()` 只请求取消, 真正的终态仍由插件 done 决定;
/// - 每个 Operation 持有 provider/caller 实例的执行 lease, 因此卸载的 idle 等待
///   必然覆盖它, `dlclose` 不会越过仍在执行的插件代码。
///
/// 本文件同时定义两个 ABI 不透明句柄 (`PluginxxOperatorHandle` /
/// `PluginxxOperationCompletionEndpoint`): 它们位于**全局命名空间**, 因为
/// 其类型名是跨边界约定的一部分 (插件只把它当不透明指针)。
#ifndef PLUGINXX_RUNTIME_OP_DRIVER_H
#define PLUGINXX_RUNTIME_OP_DRIVER_H

#include "asio/as_tuple.hpp"
#include "asio/bind_cancellation_slot.hpp"
#include "asio/post.hpp"
#include "asio/steady_timer.hpp"
#include "asio/this_coro.hpp"
#include "asio/use_awaitable.hpp"
#include "fmt/format.h"
#include "pluginxx/api/abi.h"
#include "pluginxx/runtime/instance_base.h"
#include "pluginxx/runtime/runtime.h"
#include "utilxx/cancel.h"
#include "utilxx_base/log.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

namespace pluginxx {
struct OpCore;
} // namespace pluginxx

/// 完成通知端点独立于 OpCore 保存: 插件违约在 Operation 回收后再调一次
/// notify.done 时, 主程序先按裸指针确认端点还活着 (见下方弱引用登记表),
/// 查不到就只记日志 —— 不会解引用已经释放的内存。
///
/// endpoint 在操作完成前强持有 OpCore。这样即使 manager/runtime 先析构,
/// 插件仍持有 notify.host_ud 时也不会落到已经释放的 OpCore; 第一次完成会
/// 原子化地取走这份强引用, 随后由完成包继续保活到 IO 提交结束。
/// 操作终结后端点随句柄一起释放: 迟到的 done 由登记表校验证件。
struct PluginxxOperationCompletionEndpoint {
    std::mutex                        mutex;
    std::shared_ptr<pluginxx::OpCore> operation;

    std::shared_ptr<pluginxx::OpCore> takeOperation() noexcept {
        std::lock_guard lock(mutex);
        return std::exchange(operation, {});
    }

    void releaseOperation() noexcept {
        std::lock_guard lock(mutex);
        operation.reset();
    }
};

/// 主程序托管的异步操作句柄 (C ABI 不透明类型; 插件只持有裸指针用于取消)
///
/// 内存由主程序托管: 调用方 (插件) 不得释放, 也不得在操作终结后继续使用。
/// 参数校验走进程内表 (见 [pluginxx::cancelPluginOperation]), 伪造/过期指针只被
/// 安全忽略。
struct PluginxxOperatorHandle : std::enable_shared_from_this<PluginxxOperatorHandle> {
    std::weak_ptr<pluginxx::PluginInstanceBase> caller;
    /// 取消请求需要投递回 IO 线程执行; executor 暂时停止时由它保留请求,
    /// 使"已接受但尚未终结"的操作仍能在 executor 恢复后完成取消。
    std::weak_ptr<pluginxx::PluginRuntime>               runtime;
    asio::any_io_executor                                executor;
    std::function<void()>                                cancelFn;
    std::shared_ptr<PluginxxOperationCompletionEndpoint> completionEndpoint;
    std::atomic<bool>                                    canceled{false};
    std::atomic<bool>                                    completed{false};
};

namespace pluginxx {
namespace detail {

/// 存活对象登记表: 只保存 `weak_ptr`, 不延长对象寿命
///
/// 为何需要它: ABI 把操作句柄与完成端点交给插件时只有裸指针。早先的做法是把它们
/// 永久挂在实例的登记表里保活 ("tombstone"), 于是**每做一次操作就永久留下两个
/// 对象** —— 长跑进程内存按操作次数线性增长 (实测每秒几十次操作时, 数小时涨上百
/// MB)。现在对象随操作结束释放, 迟到的 cancel / done 先按裸指针查这张表:
/// 查得到才访问, 查不到就当它已经结束 (记日志后忽略), 因此既能回收也不会
/// 解引用已释放内存。
///
/// 表项超过阈值时清理已过期项, 因此大小与"同时在飞的操作数"同数量级。
template <typename T>
class LivePointerRegistry {
public:
    /// 登记一个存活对象 (同一指针重复登记时覆盖)
    void add(const T* pointer, const std::weak_ptr<T>& object) {
        if (!pointer) {
            return;
        }
        std::lock_guard lock(mutex_);
        table_[pointer] = object;
        if (table_.size() > kPruneThreshold) {
            pruneLocked();
        }
    }

    /// 按裸指针取回对象; 对象已释放或从未登记时返回空
    std::shared_ptr<T> find(const T* pointer) {
        if (!pointer) {
            return nullptr;
        }
        std::lock_guard lock(mutex_);
        const auto      it = table_.find(pointer);
        if (it == table_.end()) {
            return nullptr;
        }
        if (auto object = it->second.lock()) {
            return object;
        }
        table_.erase(it);
        return nullptr;
    }

    /// 当前登记项数 (含已过期尚未清理的项, 供测试与诊断使用)
    size_t size() {
        std::lock_guard lock(mutex_);
        return table_.size();
    }

private:
    void pruneLocked() {
        for (auto it = table_.begin(); it != table_.end();) {
            if (it->second.expired()) {
                it = table_.erase(it);
            } else {
                ++it;
            }
        }
    }

    /// 超过这个数量才清理过期项
    static constexpr size_t kPruneThreshold = 1024;

    std::mutex                                     mutex_;
    std::unordered_map<const T*, std::weak_ptr<T>> table_;
};

/// 进程内的操作句柄登记 (永不解构: 插件在进程收尾阶段仍可能回调)
inline LivePointerRegistry<::PluginxxOperatorHandle>& operatorHandleRegistry() {
    static auto* registry = new LivePointerRegistry<::PluginxxOperatorHandle>();
    return *registry;
}

/// 进程内的完成端点登记 (同上)
inline LivePointerRegistry<::PluginxxOperationCompletionEndpoint>& completionEndpointRegistry() {
    static auto* registry = new LivePointerRegistry<::PluginxxOperationCompletionEndpoint>();
    return *registry;
}

} // namespace detail
} // namespace pluginxx

namespace pluginxx {
struct OpDrive {
    std::function<void*(const PluginxxOperatorNotify*, PluginxxString*)> start;
    std::function<void(void*)>                                           cancel;
};

using OpErrorCode = utilxx_base::AsioErrorCode;
using OpGuardPtr  = std::shared_ptr<PluginInstanceBase::InflightGuard>;

/// 状态只在 IO 线程访问。同步拒绝不进入完成回调协议。
enum class PluginOperationState {
    Accepted,
    Running,
    Cancelling,
    Completed,
    Rejected
};

struct OpCore : std::enable_shared_from_this<OpCore> {
    struct CompletionPacket {
        int32_t     status = PLUGINXX_OPERATOR_FAILED;
        std::string payload;
    };

    /// 创建时先登记到 runtime，再交给插件。等待者取消不影响 runtime 的持有。
    ///
    /// - `lifecycle`: 生命周期操作 (start/stop)。停用中的实例仍必须能收到 stop，
    ///   关闭中的实例仍必须能收到 stop，因此两侧都放行"关闭中"，Closed 仍拒绝；
    /// - `callerMayStop`: 调用方可能正在自己的 stop 事务里 (典型场景: 插件在 stop 中
    ///   调能力通知另一个插件撤销自己的资源)。此时**只**放行调用方，被调一方仍按
    ///   严格判定；调用方为空时 [provider] 就是发起方自己，按调用方处理。
    ///
    /// 两个开关都只放宽到"关闭中"：实例进入 Closed 后 lease 仍拿不到，避免 operator
    /// 落到已经 dlclose 的插件代码上。
    static std::shared_ptr<OpCore> create(
        std::shared_ptr<PluginRuntime>             runtime,
        const std::shared_ptr<PluginInstanceBase>& provider,
        const std::shared_ptr<PluginInstanceBase>& caller,
        std::string                                label,
        bool                                       lifecycle     = false,
        bool                                       callerMayStop = false
    ) {
        // 没有独立调用方时，provider 就是发起方 (能力调用的外层操作只挂调用方租约)
        const bool relaxProvider = lifecycle || (callerMayStop && !caller);
        if (!runtime || !runtime->executor || !provider
            || (!relaxProvider
                && (!provider->enabled
                    || (provider->lifetime && !provider->lifetime->acceptsRegistration())))) {
            throw std::runtime_error("plugin operation rejected: provider is closed or disabled");
        }
        auto core = std::shared_ptr<OpCore>(new OpCore(std::move(runtime), std::move(label)));
        core->provider_
            = std::make_shared<PluginInstanceBase::InflightGuard>(provider, relaxProvider);
        if (!*core->provider_) {
            throw std::runtime_error("plugin operation rejected: provider is closing");
        }
        if (caller) {
            const bool relaxCaller = lifecycle || callerMayStop;
            if (!relaxCaller && !caller->enabled) {
                throw std::runtime_error("plugin operation rejected: caller is disabled");
            }
            core->caller_
                = std::make_shared<PluginInstanceBase::InflightGuard>(caller, relaxCaller);
            if (!*core->caller_) {
                throw std::runtime_error("plugin operation rejected: caller is closing");
            }
        }
        core->handle_             = std::make_shared<PluginxxOperatorHandle>();
        core->completionEndpoint_ = std::make_shared<PluginxxOperationCompletionEndpoint>();
        core->completionEndpoint_->operation = core;
        core->handle_->completionEndpoint    = core->completionEndpoint_;
        core->handle_->caller                = caller ? caller : provider;
        core->handle_->runtime               = core->runtime_;
        core->handle_->executor              = core->runtime_->executor;
        core->handle_->cancelFn              = [weak = std::weak_ptr<OpCore>(core)] {
            if (auto operation = weak.lock()) {
                operation->cancel();
            }
        };
        core->id_ = core->runtime_->nextOperationId.fetch_add(1, std::memory_order_relaxed);
        try {
            std::lock_guard runtimeLock(core->runtime_->operationsMutex);
            core->runtime_->operations.emplace(core->id_, core);
            // 活动操作由实例保活到终结为止; 句柄与完成端点的裸指针不靠引用计数,
            // 而是登记到弱引用表 (见上方 LivePointerRegistry), 迟到调用因此
            // 既可以安全忽略, 又不会把对象永久留在内存里。
            //
            // 登记表用实例互斥保护: 受理已经前移到调用线程 (插件线程), 收尾仍在 IO 线程。
            std::lock_guard recordsLock(provider->recordsMutex);
            provider->outstandingOps.push_back(core->handle_);
            if (caller && caller != provider) {
                std::lock_guard callerLock(caller->recordsMutex);
                caller->outstandingOps.push_back(core->handle_);
            }
        } catch (...) {
            core->releaseRecords();
            throw;
        }
        detail::operatorHandleRegistry().add(core->handle_.get(), core->handle_);
        detail::completionEndpointRegistry().add(
            core->completionEndpoint_.get(),
            core->completionEndpoint_
        );
        return core;
    }

    PluginxxOperatorHandle* handle() const noexcept {
        return handle_.get();
    }

    /// 创一个**没有实例租约**的操作 (主程序自己发起的调用用)
    ///
    /// 与 [create] 的区别: 不挂 provider / caller 的 InflightGuard, 因此:
    /// - 不受任何插件实例的启停影响 (不会因为某插件被禁用而中途断掉);
    /// - 调用方负责在停机前先取消它们, 不能留下"没人等也没人取消"的操作;
    /// - 仍然登记到 `runtime->operations` (以便统计与取消), 且完成/取消仍恒在 IO 线程。
    ///
    /// `callbackOwner`: 插件完成回调属于哪个实例。表调用 (`startTableOp`) 是插件发起的
    /// 但属于无主操作, 完成回调仍然是**插件代码**, 需要投回插件执行器并持有该实例的
    /// 执行 lease (否则回调可能在 dlclose 后执行)。空 = 回调就地执行。
    static std::shared_ptr<OpCore> createDetached(
        std::shared_ptr<PluginRuntime>             runtime,
        std::string                                label,
        std::shared_ptr<PluginInstanceBase>        callbackOwner = nullptr
    ) {
        if (!runtime || !runtime->executor) {
            throw std::runtime_error("detached operation rejected: runtime is not available");
        }
        auto core = std::shared_ptr<OpCore>(new OpCore(std::move(runtime), std::move(label)));
        core->callbackOwner_      = std::move(callbackOwner);
        core->handle_             = std::make_shared<PluginxxOperatorHandle>();
        core->completionEndpoint_ = std::make_shared<PluginxxOperationCompletionEndpoint>();
        core->completionEndpoint_->operation = core;
        core->handle_->completionEndpoint    = core->completionEndpoint_;
        core->handle_->runtime               = core->runtime_;
        core->handle_->executor              = core->runtime_->executor;
        core->handle_->cancelFn              = [weak = std::weak_ptr<OpCore>(core)] {
            if (auto operation = weak.lock()) {
                operation->cancel();
            }
        };
        core->id_ = core->runtime_->nextOperationId.fetch_add(1, std::memory_order_relaxed);
        try {
            std::lock_guard runtimeLock(core->runtime_->operationsMutex);
            core->runtime_->operations.emplace(core->id_, core);
        } catch (...) {
            core->releaseRecords();
            throw;
        }
        // 没有实例替它保活句柄: 放进运行时的保活表 (已完成项在下一次扩展时清掉)
        auto& keep = core->runtime_->detachedHandles;
        {
            std::lock_guard keepLock(core->runtime_->detachedHandlesMutex);
            if (keep.size() >= PluginRuntime::kDetachedHandleKeep) {
                std::erase_if(keep, [](const std::shared_ptr<PluginxxOperatorHandle>& handle) {
                    return handle && handle->completed.load(std::memory_order_acquire);
                });
            }
            keep.push_back(core->handle_);
        }
        detail::operatorHandleRegistry().add(core->handle_.get(), core->handle_);
        detail::completionEndpointRegistry().add(
            core->completionEndpoint_.get(),
            core->completionEndpoint_
        );
        return core;
    }

    uint64_t id() const noexcept {
        return id_;
    }

    const std::string& label() const noexcept {
        return label_;
    }

    PluginOperationState state() const noexcept {
        return state_.load(std::memory_order_acquire);
    }

    int32_t status() const noexcept {
        return completion_.status;
    }

    const std::string& payload() const noexcept {
        return completion_.payload;
    }

    bool completed() const noexcept {
        return state() == PluginOperationState::Completed;
    }

    /// 完成包已经产生（插件调用了 done）但还没有在 IO 线程提交。
    ///
    /// 这是"完成投递失败但被保留"这一状态的可观察表示：executor 停止时完成包
    /// 进入 runtime 的待重放队列，Operation 保持未终结且继续持有 caller/provider
    /// lease；实例关闭会因此等到截止时间并进入 CloseFailed（保留 ctx/DSO，可重试），
    /// 而不是静默泄漏。executor 重新绑定后完成包会重放并只提交一次。
    bool completionPending() const {
        std::lock_guard lock(submitMutex_);
        return completionSubmitted_ && state() != PluginOperationState::Completed;
    }

    /// 登记完成回调
    void setCallback(PluginxxOperatorCallback cb, void* ud) noexcept {
        callback_   = cb;
        callbackUd_ = ud;
    }

    /// 主程序已接受的 post/sleep/offload 可复用这个完成处理器。
    /// closure 仅在 IO 线程执行，并且在双方 lease 释放前销毁。
    void setCompletionHandler(std::function<void(int32_t, std::string_view)> handler) {
        completionHandler_ = std::move(handler);
    }

    /// provider 可以同步 done + NULL；只有 NULL 且没有 done 才是真正拒绝。
    /// 错误串被复制并释放，无论成功、拒绝还是违约异常均不泄漏。
    bool start(OpDrive drive, std::string& error) {
        prepareStart(std::move(drive));
        return finishStart(invokePluginStart(), error);
    }

    /// 与 [start] 相同, 但"没受理"按失败结果上报而不是静默 reject
    ///
    /// 用于句柄已经交给插件的入口 (受理前移到调用线程的能力调用等): 拿不回来, 只能当结果。
    bool startReportingFailure(OpDrive drive, std::string& error) {
        prepareStart(std::move(drive));
        return finishStart(invokePluginStart(), error, /*reportWhenNotStarted=*/true);
    }

    /// 受理一次操作 (**IO 侧协程**): 插件那一半投递到插件执行器, 状态机仍在本线程
    ///
    /// 主程序没有配独立插件执行器 (插件代码与 io 同线程) 时退化为同步 [start]。
    /// 一旦配了插件执行器, 就不能在 io 线程上直接调 `drive.start`: 插件可能在里面
    /// 读盘/等网络, 卡住的是整个主程序。
    asio::awaitable<bool> startAsync(OpDrive drive, std::string& error) {
        auto self = shared_from_this(); // 协程帧保活: 本对象在完成包提交前不得释放
        if (!runtime_ || !hasPluginExecutor(runtime_)) {
            co_return start(std::move(drive), error);
        }
        prepareStart(std::move(drive));
        auto target = providerTarget();
        if (!target) {
            // 没有插件目标 (纯主程序驱动, 例如应用实现的能力): 就地执行
            co_return finishStart(invokePluginStart(), error);
        }
        auto wait = std::make_shared<StartWait>(runtime_->executor);
        const bool queued = dispatchToPlugin(
            target,
            label_ + " start",
            [self, wait] {
                wait->outcome = self->invokePluginStart();
                wait->done    = true;
                // 唤醒 io 侧的等待者 (cancel 在 io 上做, 不在插件线程动 timer)
                enqueueRuntimeAction(
                    self->runtime_,
                    [wait] {
                        wait->timer.cancel();
                    },
                    true
                );
            },
            PluginDispatchOptions{.allowClosing = true, .retainWhenStopped = true}
        );
        if (!queued) {
            // 实例已在关闭 / 执行器不可用: 插件不可能受理这次调用
            error = "plugin operation rejected: instance is closing or plugin executor is "
                    "unavailable";
            reject();
            co_return false;
        }
        (void)co_await wait->timer.async_wait(asio::as_tuple(asio::use_awaitable));
        co_return finishStart(std::move(wait->outcome), error);
    }

    /// register_task 与主程序 scheduler 的异步执行没有 provider start 返回值。
    void accept(std::function<void()> cancel = {}) {
        drive_.cancel = [cancel = std::move(cancel)](void*) {
            if (cancel) {
                cancel();
            }
        };
        state_.store(PluginOperationState::Running, std::memory_order_release);
    }

    /// 仅 IO 线程。提交完成和调用 cancel 互斥；同步 cancel→done 可重入。
    /// worker 必须持有自己的输入，且不得在提交 done 之前释放 cancel userdata。
    void cancel() noexcept {
        const auto tid
            = runtime_ ? runtime_->ioThreadId.load(std::memory_order_acquire) : std::thread::id{};
        if (!runtime_ || tid == std::thread::id{} || tid != std::this_thread::get_id()) {
            auto self = shared_from_this();
            if (!enqueueRuntimeAction(
                    runtime_,
                    [self] {
                        self->cancelOnIo();
                    },
                    true
                )) {
                XX_LOGW(
                    "Plugin operation `{}` cancellation could not reach its IO executor",
                    label_
                );
            }
            return;
        }
        cancelOnIo();
    }

private:

    /// 取消与完成提交的线性化协议（违反其中任何一条都会重新引入死锁或重复终态）：
    ///
    /// 1. `completionSubmitted_` 是"done 已被接受"的唯一切换点：任意线程都只在
    ///    持有 `submitMutex_` 时读取与置位，因此重复 done、done 与 cancel/reject
    ///    竞争只会有一个赢家。
    /// 2. 持有 `submitMutex_` 期间**绝不调用插件或调用方代码**。插件可能在自己的
    ///    cancel 实现里同步调用 notify.done，若锁内进入插件就会自锁；因此这里
    ///    用普通 `std::mutex` 也安全（原先的 recursive_mutex 不再需要）。
    /// 3. 终态（Completed/Rejected）与调用方回调只在 IO 线程的 [commit] /
    ///    [reject] 中生效，且只在 `completionSubmitted_` 置位之后；
    ///    [cancelOnIo] 本身不产生终态，只把状态推进到 Cancelling。
    void cancelOnIo() noexcept {
        std::function<void(void*)> cancel;
        void*                      providerHandle = nullptr;
        {
            std::lock_guard lock(submitMutex_);
            const auto      state = state_.load(std::memory_order_acquire);
            if (completionSubmitted_ || state == PluginOperationState::Completed
                || state == PluginOperationState::Rejected
                || state == PluginOperationState::Cancelling) {
                return;
            }
            state_.store(PluginOperationState::Cancelling, std::memory_order_release);
            handle_->canceled.store(true, std::memory_order_release);
            cancel         = drive_.cancel;
            providerHandle = providerHandle_;
        }
        invokePluginCancel(std::move(cancel), providerHandle);
    }

    /// 插件完成回调的目标实例 (回调属于调用方: 能力调用是调用方的回调)
    std::shared_ptr<PluginInstanceBase> callbackTarget() const {
        if (caller_ && caller_->owner) {
            return caller_->owner;
        }
        if (callbackOwner_) {
            return callbackOwner_;
        }
        return providerTarget();
    }

    /// 插件 start/cancel 的目标实例 (被调方)
    std::shared_ptr<PluginInstanceBase> providerTarget() const {
        return provider_ ? provider_->owner : nullptr;
    }

    /// 调一次插件的 cancel (**IO 线程**)
    ///
    /// 配了插件执行器时投递过去 (插件可能在自己的 cancel 里等网络); 没配则就地调。
    /// 不抛异常: cancel 是尽力而为, 失败只记日志。
    void invokePluginCancel(std::function<void(void*)> cancel, void* handle) noexcept {
        if (!cancel) {
            return;
        }
        auto target = providerTarget();
        if (target && runtime_ && hasPluginExecutor(runtime_)) {
            // 投递到插件线程后才真正执行: 这段等待期间操作可能已经完成, 插件侧的
            // cancel 句柄 (工具体里的 `Job` 一类) 已经随完成包释放 —— 那时不能再交给
            // 插件 (否则是插件侧 use-after-free)。所以带上操作自身, 到时先复查终态。
            //
            // 复查用 [submitted] 而不是 `Completed`: 插件调 done 时就在它自己的线程上
            // 置位 `completionSubmitted_` (随后才投递到 IO 提交终态), 而插件侧句柄是
            // 在 done 之后随完成收尾释放的。这两个动作在插件线程上紧邻执行, 因此只要
            // 这里看到 "done 已被接受" 就说明句柄不能再用了; 只看 `Completed` 会放过
            // "done 已接受、IO 还没提交" 这段窗口 (实测 use-after-free)。
            std::weak_ptr<OpCore> weakSelf = weak_from_this();
            const bool            queued    = dispatchToPlugin(
                target,
                label_ + " cancel",
                [cancel = std::move(cancel), handle, weakSelf]() mutable {
                    auto self = weakSelf.lock();
                    if (!self || self->submitted()
                        || self->state() == PluginOperationState::Completed) {
                        return;
                    }
                    try {
                        cancel(handle);
                    } catch (const std::exception& e) {
                        XX_LOGW("Plugin operation cancel threw: {}", e.what());
                    } catch (...) {
                        XX_LOGW("Plugin operation cancel threw unknown exception");
                    }
                },
                PluginDispatchOptions{.allowClosing = true, .measure = false}
            );
            if (queued) {
                return;
            }
            XX_LOGW("Plugin operation `{}` cancel could not be dispatched", label_);
            return;
        }
        try {
            // 不在提交锁内进入插件。插件可能同步调用 notify.done，完成端点
            // 必须能够重新获取同一把锁，否则 cancel/done 会形成自锁。
            cancel(handle);
        } catch (const std::exception& e) {
            XX_LOGW("Plugin operation `{}` cancel threw: {}", label_, e.what());
        } catch (...) {
            XX_LOGW("Plugin operation `{}` cancel threw unknown exception", label_);
        }
    }

public:

    bool submitted() const {
        std::lock_guard lock(submitMutex_);
        return completionSubmitted_;
    }

    /// 已拒绝请求无回调。登记到 provider/caller 的所有记录在这里回滚。
    void reject() {
        {
            std::lock_guard lock(submitMutex_);
            completionSubmitted_ = true;
        }
        state_.store(PluginOperationState::Rejected, std::memory_order_release);
        callback_          = nullptr;
        callbackUd_        = nullptr;
        completionHandler_ = {};
        drive_             = {};
        releaseRecords();
    }

    /// notify 的 host_ud 只指向主程序拥有的完成端点。操作已回收时, 端点也随之
    /// 释放: 这里先按裸指针查弱引用登记表, 查不到就当迟到通知丢弃 —— 既不访问
    /// 已释放内存, 也不会把端点永久留在内存里。
    static void PLUGINXX_CALL
        onEndpointDone(void* ud, int32_t status, const PluginxxStringView* payload) noexcept {
        if (!ud) {
            return;
        }
        std::shared_ptr<PluginxxOperationCompletionEndpoint> endpoint;
        try {
            endpoint = detail::completionEndpointRegistry().find(
                static_cast<const PluginxxOperationCompletionEndpoint*>(ud)
            );
        } catch (...) {
            endpoint = nullptr;
        }
        if (!endpoint) {
            XX_LOGW("Late plugin completion ignored (unknown completion endpoint)");
            return;
        }
        if (auto operation = endpoint->takeOperation()) {
            onDoneCore(operation.get(), status, payload);
        } else {
            XX_LOGW("Late plugin completion ignored after operation cleanup");
        }
    }

    PluginxxOperatorNotify notify() noexcept {
        return {&OpCore::onEndpointDone, completionEndpoint_.get()};
    }

    /// 以失败完成包终结 (**IO 线程**)
    ///
    /// 用于"句柄已经交给插件、但受理不了"的情形 (`sleep` / `offload` / `register_task` /
    /// 能力调用在调用线程上已经返回了句柄): 这时不能 [reject] —— 那会静默收回句柄,
    /// 插件的完成回调永远不会到, 等待方 (kit 的 awaiter / JS 的 Promise) 就挂住了。
    /// 失败当结果上报, 插件侧把它当一次失败的调用处理。
    void pluginFailure(std::string_view error) noexcept {
        PluginxxStringView view{error.data(), static_cast<uint64_t>(error.size())};
        auto               ntf = notify();
        ntf.done(ntf.host_ud, PLUGINXX_OPERATOR_FAILED, &view);
    }

    static void
        onDoneCore(OpCore* self, int32_t status, const PluginxxStringView* payload) noexcept {
        if (!self) {
            return;
        }
        try {
            auto             keep = self->shared_from_this();
            CompletionPacket packet;
            packet.status = status;
            try {
                if (payload && payload->data) {
                    packet.payload.assign(payload->data, static_cast<size_t>(payload->size));
                }
            } catch (...) {
                packet.status = PLUGINXX_OPERATOR_FAILED;
                packet.payload.clear();
            }
            {
                std::lock_guard lock(self->submitMutex_);
                if (self->completionSubmitted_) {
                    XX_LOGW("Plugin operation `{}` duplicate done ignored", self->label_);
                    return;
                }
                // 先置位再投递，避免两个 worker 同时完成时重复接受。
                self->completionSubmitted_ = true;
            }
            auto completion
                = std::make_shared<std::function<void()>>([weak   = std::weak_ptr<OpCore>(keep),
                                                           packet = std::move(packet)]() mutable {
                      if (auto operation = weak.lock()) {
                          operation->commit(std::move(packet));
                      }
                  });
            if (!enqueueRuntimeAction(
                    self->runtime_,
                    [completion] {
                        (*completion)();
                    },
                    true
                )) {
                // 完成线程不得进入插件或调用方代码: runtime 会在 IO executor
                // 停止期间保留已接受的动作, 待恢复后重放。
                XX_LOGE("Unable to enqueue plugin completion; runtime is unavailable");
            }
        } catch (...) {
            XX_LOGE("Plugin completion endpoint failed unexpectedly");
        }
    }

public:

    /// 一个 Operation 只有一个 await 等待者；完成处理器与等待者可同时使用。
    asio::awaitable<void> wait() {
        if (completed()) {
            co_return;
        }
        auto [ec] = co_await finished_.async_wait(asio::as_tuple(asio::use_awaitable));
        if (!completed()) {
            throw utilxx_base::AsioSystemError(
                ec ? ec : OpErrorCode(asio::error::operation_aborted)
            );
        }
    }

private:

    /// 插件 start 那一半的结果 (在插件执行器上算出来, 在 IO 线程上使用)
    struct StartOutcome {
        bool        started        = false; ///< 给出了非空操作句柄 = 已受理
        void*       providerHandle = nullptr;
        std::string error;
        uint64_t    elapsedMicros = 0;
    };

    /// [startAsync] 的等待位: 插件线程写了 outcome 后 post 回 IO 取消 timer
    struct StartWait {
        asio::steady_timer timer;
        StartOutcome       outcome;
        bool               done = false;

        explicit StartWait(const asio::any_io_executor& ex) :
            timer(ex, std::chrono::steady_clock::time_point::max()) {}
    };

    /// IO: 登记驱动 (真正的插件调用在 [invokePluginStart])
    void prepareStart(OpDrive drive) {
        std::lock_guard lock(submitMutex_);
        drive_ = std::move(drive);
    }

    /// **插件执行器**: 只做一次插件调用, 不碰任何 IO 侧状态
    ///
    /// 返回值与错误串都是值语义: 由调用方跨线程带回 IO 线程再用。
    StartOutcome invokePluginStart() {
        StartOutcome out;
        OpDrive      local;
        {
            std::lock_guard lock(submitMutex_);
            local = drive_;
        }
        PluginxxString startError{};
        auto           ntf     = notify();
        const auto     started = std::chrono::steady_clock::now();
        try {
            if (local.start) {
                out.providerHandle = local.start(&ntf, &startError);
            } else {
                out.error = "plugin has no start callback";
            }
        } catch (const std::exception& e) {
            out.error = e.what();
        } catch (...) {
            out.error = "plugin start threw unknown exception";
        }
        if (startError.data) {
            try {
                out.error.assign(startError.data, static_cast<size_t>(startError.size));
            } catch (...) {
                out.error = "plugin start returned an unreadable error";
            }
            hostMemoryFree(startError.data);
        }
        out.elapsedMicros = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started
            )
                .count()
        );
        out.started = out.providerHandle != nullptr;
        return out;
    }

    /// IO: 按插件结论推进状态机 (与原同步 start 的后半段逐字一致)
    ///
    /// `reportWhenNotStarted`: 没受理时不是 [reject], 而是用 [pluginFailure] 上报失败。
    bool finishStart(StartOutcome outcome, std::string& error, bool reportWhenNotStarted = false) {
        if (error.empty()) {
            error = std::move(outcome.error);
        }
        providerHandle_ = outcome.providerHandle;
        if (submitted()) {
            if (!error.empty()) {
                XX_LOGW("Plugin operation `{}` returned error after done: {}", label_, error);
                error.clear();
            }
        } else if (!error.empty() || !providerHandle_) {
            if (error.empty()) {
                error = "protocol violation: null operation without done/error";
            }
            if (reportWhenNotStarted) {
                pluginFailure(error);
                return false;
            }
            reject();
            return false;
        }
        const auto current = state();
        if (!completed() && current != PluginOperationState::Rejected
            && current != PluginOperationState::Cancelling) {
            state_.store(PluginOperationState::Running, std::memory_order_release);
        }
        if (!completed()) {
            if (current == PluginOperationState::Cancelling) {
                // 取消比受理早到 (插件那时还没有操作句柄): 补一次取消
                std::function<void(void*)> cancel;
                {
                    std::lock_guard lock(submitMutex_);
                    cancel = drive_.cancel;
                }
                invokePluginCancel(std::move(cancel), providerHandle_);
            } else if (handle_->canceled.load(std::memory_order_acquire)) {
                cancel();
            }
        }
        return true;
    }

    OpCore(std::shared_ptr<PluginRuntime> runtime, std::string label) :
        runtime_(std::move(runtime)),
        label_(std::move(label)),
        finished_(runtime_->executor, std::chrono::steady_clock::time_point::max()) {}

    /// 唯一终态入口：复制结果→失效取消→回调→清理记录/lease→唤醒等待者。
    void commit(CompletionPacket packet) {
        if (completed() || state() == PluginOperationState::Rejected) {
            return;
        }
        completion_ = std::move(packet);
        state_.store(PluginOperationState::Completed, std::memory_order_release);
        handle_->completed.store(true, std::memory_order_release);
        providerHandle_ = nullptr;
        auto  callback  = std::exchange(callback_, nullptr);
        auto* ud        = std::exchange(callbackUd_, nullptr);
        /// 插件完成回调是**插件代码**: 配了插件执行器时投回去执行 (lease 在派发时取,
        /// 因此回调执行前不会 dlclose)。搬作体很快 (唤醒协程 / 置一个标志), 但它
        /// 可能就是插件自己的用户代码。
        bool callbackDispatched = false;
        if (callback) {
            auto target = callbackTarget();
            if (target && runtime_ && hasPluginExecutor(runtime_)) {
                auto callbackCopy = callback;
                auto* udCopy      = ud;
                auto  status      = completion_.status;
                auto  payload     = completion_.payload;
                // 回调执行期间继续持有本次操作的 lease: 插件代码在回调里可能碰自己的
                // 状态, 因此不能因为 op 已提交终态就允许 dlclose。就地调用时这两个
                // lease 本来就活到回调返回, 投递路径也保持同一语义 (闭包释放 = 回调
                // 结束或投递失败)。
                auto keepProvider = provider_;
                auto keepCaller   = caller_;
                callbackDispatched = dispatchToPlugin(
                    target,
                    label_ + " completion",
                    [callbackCopy, udCopy, status, payload, keepProvider, keepCaller]() mutable {
                        (void)keepProvider;
                        (void)keepCaller;
                        auto sv = PluginxxStringView{
                            payload.data(),
                            static_cast<uint64_t>(payload.size())
                        };
                        callbackCopy(udCopy, status, &sv);
                    },
                    PluginDispatchOptions{.allowClosing = true}
                );
                if (!callbackDispatched) {
                    XX_LOGW(
                        "Plugin operation `{}` completion callback dropped: plugin executor is "
                        "unavailable",
                        label_
                    );
                }
            } else {
                try {
                    auto sv = PluginxxStringView{
                        completion_.payload.data(),
                        static_cast<uint64_t>(completion_.payload.size())
                    };
                    callback(ud, completion_.status, &sv);
                } catch (const std::exception& e) {
                    XX_LOGW("Plugin operation `{}` completion callback threw: {}", label_, e.what());
                } catch (...) {
                    XX_LOGW(
                        "Plugin operation `{}` completion callback threw unknown exception",
                        label_
                    );
                }
            }
        }
        (void)callbackDispatched;
        /// 外部 callback 违约抛异常不能跳过主程序完成处理器（例如 sleep 索引清理）。
        try {
            if (completionHandler_) {
                completionHandler_(completion_.status, completion_.payload);
            }
        } catch (const std::exception& e) {
            XX_LOGW("Plugin operation `{}` completion handler threw: {}", label_, e.what());
        } catch (...) {
            XX_LOGW("Plugin operation `{}` completion handler threw unknown exception", label_);
        }
        completionHandler_ = {};
        drive_             = {};
        if (completionEndpoint_) {
            completionEndpoint_->releaseOperation();
        }
        releaseRecords();
        finished_.cancel();
    }

    void releaseRecords(bool eraseActive = true) {
        if (completionEndpoint_) {
            completionEndpoint_->releaseOperation();
        }
        if (handle_) {
            handle_->completed.store(true, std::memory_order_release);
            if (eraseActive) {
                auto erase = [this](const OpGuardPtr& guard) {
                    if (guard && guard->inst) {
                        std::lock_guard recordsLock(guard->inst->recordsMutex);
                        std::erase(guard->inst->outstandingOps, handle_);
                    }
                };
                erase(provider_);
                erase(caller_);
            }
        }
        {
            std::lock_guard lock(runtime_->operationsMutex);
            runtime_->operations.erase(id_);
        }
        caller_.reset();
        provider_.reset();
    }

    std::shared_ptr<PluginRuntime>    runtime_;
    uint64_t                          id_ = 0;
    std::string                       label_;
    std::atomic<PluginOperationState> state_{PluginOperationState::Accepted};
    /// 取消/完成提交的互斥点。协议见 [cancelOnIo] 上方的说明：锁内不调用插件。
    mutable std::mutex                                   submitMutex_;
    bool                                                 completionSubmitted_ = false;
    CompletionPacket                                     completion_;
    OpDrive                                              drive_;
    void*                                                providerHandle_ = nullptr;
    OpGuardPtr                                           provider_, caller_;
    /// 无主操作 (表调用) 的插件回调目标实例; 空 = 回调就地执行 (主程序自己发起的调用)
    std::shared_ptr<PluginInstanceBase>                  callbackOwner_;
    std::shared_ptr<PluginxxOperatorHandle>              handle_;
    std::shared_ptr<PluginxxOperationCompletionEndpoint> completionEndpoint_;
    PluginxxOperatorCallback                             callback_   = nullptr;
    void*                                                callbackUd_ = nullptr;
    /// `callbackUd_` 是表调用传来的上下文 (一块至少 8 字节的真实内存, 可按指针读)
    std::function<void(int32_t, std::string_view)>       completionHandler_;
    asio::steady_timer                                   finished_;
};

/// 任意线程取消：先按裸指针确认句柄仍存活, 再交给 IO 做完整检查与插件 cancel
///
/// 句柄只在操作未终结时登记在弱引用表里 (见 [detail::LivePointerRegistry]);
/// 查不到说明操作已经结束, 按 ABI 约定调用方不得再使用该指针 —— 安全忽略。
inline void cancelPluginOperation(PluginxxOperatorHandle* handle) noexcept {
    if (!handle) {
        return;
    }
    std::shared_ptr<PluginxxOperatorHandle> keep;
    try {
        keep = detail::operatorHandleRegistry().find(handle);
    } catch (...) {
        keep = nullptr;
    }
    if (!keep) {
        return;
    }
    try {
        if (enqueueRuntimeAction(
                keep->runtime.lock(),
                [keep] {
                    if (!keep->completed.load(std::memory_order_acquire) && keep->cancelFn) {
                        keep->cancelFn();
                    }
                },
                true
            )) {
            return;
        }
    } catch (...) {
        // 落到下方诊断: 在这里调用插件代码会违反 ABI 的 IO 线程约定。
    }
    if (keep) {
        if (auto runtime = keep->runtime.lock()) {
            if (enqueueRuntimeAction(
                    runtime,
                    [keep] {
                        if (!keep->completed.load(std::memory_order_acquire) && keep->cancelFn) {
                            keep->cancelFn();
                        }
                    },
                    true
                )) {
                return;
            }
        }
    }
    XX_LOGE("Unable to enqueue plugin cancellation");
}

/// 未终结 Operation 摘要 (见 [PluginRuntime::pendingOperationSummary])。
/// 完成包在 executor 停止期间保留在待重放队列, Operation 因此仍未终结; 关闭
/// 超时把它作为可观察线索输出。
inline std::string PluginRuntime::pendingOperationSummary() const {
    std::vector<std::string> items;
    {
        std::lock_guard lock(operationsMutex);
        for (const auto& entry : operations) {
            const auto& operation = entry.second;
            if (!operation || operation->completed()) {
                continue;
            }
            std::string item  = operation->label();
            item             += '#';
            item             += std::to_string(entry.first);
            // 完成包已产生但尚未在 IO 线程提交 (executor 停止时保留在待重放
            // 队列): 这是"阻塞关闭"最常见的可诊断形态, 与"插件从未 done"
            // 区分开, 便于卸载超时取证。
            if (operation->completionPending()) {
                item += "(completion-pending)";
            }
            items.push_back(std::move(item));
        }
    }
    std::string out;
    for (const auto& item : items) {
        if (!out.empty()) {
            out += ", ";
        }
        out += item;
    }
    return out;
}

/// 等待一次插件操作的工具参数
/// - `inst` 为主程序的插件实例 (须继承 [pluginxx::PluginInstanceBase] 且已加载
///   [pluginxx::PluginInstanceBase::runtime]);
/// - `cancelToken` 使用统一取消抽象 [utilxx::CancelTokenPtr]: 主程序的取消源
///   (如图引擎取消令牌) 经适配器转换后传入。
struct PluginOpAwaitArgs {
    std::shared_ptr<PluginInstanceBase> inst;
    std::string                         label;
    asio::any_io_executor               ex;
    utilxx::CancelTokenPtr              cancelToken;
    OpDrive                             drive;
};

/// 一次插件 Operation 的终态
/// - 三态原样带回 (含 [PLUGINXX_OPERATOR_CANCELED]), 业务失败**不**转异常:
///   调用方自己决定怎么处理 (工具结果直接取状态, 图节点/通知走
///   `agentxx::util::requirePluginOpOk`)
/// - 等待本身被取消 (协程 cancellation slot / 实例关闭) 仍按原样抛异常
struct PluginOpResult {
    int32_t     status = PLUGINXX_OPERATOR_FAILED;
    std::string payload;

    bool isOk() const noexcept {
        return status == PLUGINXX_OPERATOR_OK;
    }
};

/// 等待一次插件 Operation 结束并返回终态 (不因业务失败抛异常)
inline asio::awaitable<PluginOpResult> awaitPluginOpResult(PluginOpAwaitArgs args) {
    auto runtime = args.inst ? args.inst->runtime.lock() : nullptr;
    if (!runtime || !isRuntimeIoThread(runtime)) {
        throw std::runtime_error("plugin operation requires its IO executor");
    }
    if (!args.inst->enabled || (args.inst->lifetime && !args.inst->lifetime->acceptsOperations())) {
        throw std::runtime_error("plugin is closed or disabled");
    }
    auto        core = OpCore::create(runtime, args.inst, nullptr, args.label);
    std::string error;
    if (!co_await core->startAsync(std::move(args.drive), error)) {
        throw std::runtime_error(
            fmt::format("plugin `{}` op {} failed: {}", args.inst->name, args.label, error)
        );
    }

    utilxx::CancelTokenPtr cancel;
    if (args.cancelToken) {
        cancel = args.cancelToken->fork();
        cancel->bindExecutor(args.ex);
        cancel->slot().assign([weak = std::weak_ptr<OpCore>(core)](asio::cancellation_type) {
            if (auto op = weak.lock()) {
                op->cancel();
            }
        });
        if (cancel->isCanceled()) {
            core->cancel();
        }
    }
    std::exception_ptr abort;
    try {
        co_await core->wait();
    } catch (...) {
        // 清理后原样传播取消/中断；不把协程控制流转换为普通失败。
        abort = std::current_exception();
    }
    if (cancel) {
        cancel->slot().clear();
    }
    if (abort) {
        core->cancel();
        std::rethrow_exception(abort);
    }
    co_return PluginOpResult{core->status(), core->payload()};
}

/// 调用实例生命周期入口 (start/stop), 复用与工具/能力相同的完成协议:
/// - 调用期间持 lifecycle lease, 因此卸载的 idle 等待会覆盖它;
/// - 完成通知必定在管理器的 IO executor 上被观察到, 调用方随后才推进下一阶段。
template<typename HookFn>
inline asio::awaitable<bool> awaitPluginLifecycle(
    const std::shared_ptr<PluginRuntime>&      runtime,
    const std::shared_ptr<PluginInstanceBase>& instance,
    void*                                      pluginCtx,
    HookFn                                     hook,
    std::string_view                           label,
    std::string&                               error
) {
    error.clear();
    // hook 是调用方给的 lambda (永远可用), 只需检查运行时与实例
    if (!runtime || !instance) {
        co_return true;
    }
    std::shared_ptr<OpCore> core;
    try {
        core = OpCore::create(runtime, instance, nullptr, std::string(label), true);
        OpDrive drive;
        drive.start = [hook, pluginCtx](const auto* notify, auto* errorOut) -> void* {
            return hook(pluginCtx, notify, errorOut);
        };
        if (!co_await core->startAsync(std::move(drive), error)) {
            co_return false;
        }
        try {
            co_await core->wait();
        } catch (const std::exception& e) {
            error = e.what();
            co_return false;
        } catch (...) {
            error = "plugin lifecycle wait failed";
            co_return false;
        }
        if (core->status() != PLUGINXX_OPERATOR_OK) {
            error = core->payload().empty() ? "plugin lifecycle hook failed" : core->payload();
            co_return false;
        }
        co_return true;
    } catch (const std::exception& e) {
        if (core && !core->submitted()) {
            core->reject();
        }
        error = e.what();
        co_return false;
    } catch (...) {
        if (core && !core->submitted()) {
            core->reject();
        }
        error = "plugin lifecycle hook failed unexpectedly";
        co_return false;
    }
}

/// 驱动一个"`void` + 完成通知"形态的生命周期入口 (create / stop / destroy)
///
/// 与 [awaitPluginLifecycle] 的唯一差别是入口不再用返回值表示结果:
/// 入口调用本身只负责提交, 结论一律等完成包 (`notify.done`) 交回。
/// 所以驱动回调总是给出一个**非空哨兵句柄**让 Operation 进入 Running, 否则
/// OpCore 会按"既没 done 也没句柄"把它当成拒绝。
///
/// - `call`: `(const PluginxxOperatorNotify*, PluginxxString*) -> void`, 在插件执行线程执行;
/// - 返回 true = 完成包状态为 OK; false = 未受理 / 失败 / 取消 (原因写 `error`)。
template<typename CallFn>
inline asio::awaitable<bool> awaitPluginLifecycleVoid(
    const std::shared_ptr<PluginRuntime>&      runtime,
    const std::shared_ptr<PluginInstanceBase>& instance,
    CallFn&&                                   call,
    std::string_view                           label,
    std::string&                               error
) {
    error.clear();
    if (!runtime || !instance) {
        co_return true;
    }
    std::shared_ptr<OpCore> core;
    try {
        core      = OpCore::create(runtime, instance, nullptr, std::string(label), true);
        OpDrive drive;
        drive.start = [call = std::forward<CallFn>(call)](
                          const PluginxxOperatorNotify* notify,
                          PluginxxString*               errorOut
                      ) mutable -> void* {
            call(notify, errorOut);
            // 非空哨兵: "已受理, 结论看完成包"
            return reinterpret_cast<void*>(static_cast<uintptr_t>(1));
        };
        if (!co_await core->startAsync(std::move(drive), error)) {
            co_return false;
        }
        try {
            co_await core->wait();
        } catch (const std::exception& e) {
            error = e.what();
            co_return false;
        } catch (...) {
            error = "plugin lifecycle wait failed";
            co_return false;
        }
        if (core->status() != PLUGINXX_OPERATOR_OK) {
            error = core->payload().empty() ? "plugin lifecycle hook failed" : core->payload();
            co_return false;
        }
        co_return true;
    } catch (const std::exception& e) {
        if (core && !core->submitted()) {
            core->reject();
        }
        error = e.what();
        co_return false;
    } catch (...) {
        if (core && !core->submitted()) {
            core->reject();
        }
        error = "plugin lifecycle hook failed unexpectedly";
        co_return false;
    }
}

} // namespace pluginxx

#endif /* PLUGINXX_RUNTIME_OP_DRIVER_H */
