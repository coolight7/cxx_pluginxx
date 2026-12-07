/// pluginxx 纯 C ABI 约定 (插件框架的跨边界部分; 与主程序业务无关)
///
/// 内容:
/// - 导出符号控制 (`PLUGINXX_EXPORT`) 与调用约定 (`PLUGINXX_CALL`)
/// - 全局 API 版本、结构体对齐 (8 字节)、定长基础类型约定
/// - 跨边界字符串类型 (`PluginxxStringView` / `PluginxxString`)
/// - 统一异步操作原语 (完成通知器 / 回调 / 取消令牌 / 句柄)
/// - 核心主程序函数表 (`PluginxxHostVtable` / `PluginxxHost`)
/// - 入口函数指针类型 (元信息填表 + 生命周期"调用 → 恰好一次完成通知")
///   (入口**符号名**由主程序提供, 见 `pluginxx/api/entry.h`)
///
/// 约定稳定性: 本头中的 **C 符号名 / 结构体名 / 宏名 / 表名一律冻结**,
/// 改动即破坏已编译的插件二进制。通用接口表的 IID 由**应用名 + 表名**拼出
/// (见 `pluginxx/api/app.h` 的 [PLUGINXX_APP_ID]), **表名部分冻结、应用名由构建配置给出**;
/// 业务接口表 (工具/权限/回调/会话/模型/提示词/资源/图 等与主程序业务相关的表)
/// 由主程序自行定义; 本头只包含与业务无关的通用部分。
#ifndef PLUGINXX_API_ABI_H
#define PLUGINXX_API_ABI_H

#include "pluginxx/api/app.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 结构体 8 字节对齐: pack 放在 include 之后、extern "C" 之外 (链接块不影响 #pragma),
   作用范围从这里一直到文件末尾的 pop */
#pragma pack(push, 8)

#ifdef __cplusplus
extern "C" {
#endif

/* ==================== 插件导出符号控制与调用约定 ==================== */

#if defined(PLUGINXX_BUILTIN)
#define PLUGINXX_EXPORT
#elif defined(_WIN32)
#define PLUGINXX_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define PLUGINXX_EXPORT __attribute__((visibility("default")))
#else
#define PLUGINXX_EXPORT
#endif

#if defined(_WIN32)
#define PLUGINXX_CALL __stdcall
#elif defined(__GNUC__) || defined(__clang__)
#if defined(__i386__)
#define PLUGINXX_CALL __attribute__((stdcall))
#else
#define PLUGINXX_CALL
#endif
#else
#define PLUGINXX_CALL
#endif

/// 全局 API 版本 (本框架的 SDK 版本, 用于展示与新增能力判定)
///
/// - 代码里的默认值保持 1: 本库被多个主程序共用, 默认值不跟随某一个主程序的约定;
/// - 需要更高约定的主程序在**自己的**构建参数里覆盖 (见 CMake 选项
///   `PLUGINXX_API_VERSION` / `PLUGINXX_MIN_API_VERSION`), 同一份源码编出来的
///   框架与插件因此总是看到同一个值。
#ifndef PLUGINXX_API_VERSION
#define PLUGINXX_API_VERSION 1
#endif

/// 框架支持的最低插件 API 版本 (默认 1; 覆盖方式同 [PLUGINXX_API_VERSION])
///
/// 版本协商只看插件自己填的 `PluginxxInfo.min_api_version`:
/// 加载时校验 `min_api_version <= PLUGINXX_API_VERSION` (填 0 = 不检查),
/// 不再拿全局常量与插件声明直接比 —— 每个插件要求的版本可能不同。
/// 本宏保留给构建配置与诊断输出使用。
#ifndef PLUGINXX_MIN_API_VERSION
#define PLUGINXX_MIN_API_VERSION 1
#endif

/* ==================== 字符串视图 (跨边界只读参数统一形态) ==================== */

/// 只读字符串视图: 指向调用方内存 (UTF-8), 不要求 NUL 结尾
/// - C ABI: data(8) + size(8) 纯 POD, 恒按指针/出参传递 (不按值跨边界)
typedef struct PluginxxStringView {
    const char* data; ///< 指向 UTF-8 字节序列 (可含任意字节, 不必 NUL 结尾)
    uint64_t    size; ///< 字节数 (明确定长 64 位)
} PluginxxStringView;

typedef struct PluginxxHost PluginxxHost;

/* ==================== 跨边界堆分配字符串 (具有显式所有权) ==================== */

/// 跨 CRT 堆分配的 UTF-8 字符串 (显式所有权: 由主程序分配, 调用方接管并负责释放)
typedef struct PluginxxString {
    char* data; ///< 指向主程序堆分配的 UTF-8 字节序列 (以 \0 结尾; 空串或 NULL 时可为 NULL)
    uint64_t size; ///< 字节数 (不含结尾 \0; O(1) 访问)
} PluginxxString;

/// ==================== 主程序作用域引用 ====================

/// 主程序侧作用域的引用 (作用域由主程序定义: 一次挂载 / 一次会话 / 一个子任务)
///
/// 凡是需要落到某个具体作用域的接口都带一个本结构体指针, 由调用方显式说明
/// "这是哪个作用域"; 主程序不保存"当前是哪个作用域"这类隐式状态。
///
/// - `id` 是**借用视图**, 指向调用方自己的内存, 只要本次调用期间有效即可;
/// - `seq` 是挂载时下发的单调序号: 同一 id 卸载后重新挂载会拿到新序号,
///   上一轮留在调用方里的旧引用自动失效 (否则上一轮的状态会写进新的一轮);
///   0 = 不校验序号;
/// - 结构体带 `struct_size`: 以后追加字段时老调用方传旧长度, 主程序只读基线以内的字段。
typedef struct PluginxxScopeRef {
    uint32_t           struct_size; ///< sizeof(PluginxxScopeRef)
    uint32_t           flags;       ///< 预留 (0)
    PluginxxStringView id;          ///< 作用域标识 (UTF-8; 借用调用方内存)
    uint64_t           seq;         ///< 作用域序号; 0 = 不校验
} PluginxxScopeRef;

/// 基线: 重置时 = 完整布局; 以后追加字段保持不变 (改为 offsetof(第一个追加字段))
#define PLUGINXX_SCOPE_REF_BASELINE_SIZE sizeof(PluginxxScopeRef)

/// 引用是否可读 (为空或长度不足基线时返回 0)
static inline int32_t pluginxx_scope_ref_ok(const PluginxxScopeRef* ref) {
    if (!ref) {
        return 0;
    }
    return (ref->struct_size == 0 || ref->struct_size >= PLUGINXX_SCOPE_REF_BASELINE_SIZE) ? 1
                                                                                          : 0;
}

/// ==================== 插件元信息 ====================

/// - 框架在调用 `get_info` 前先填好 `api_version` 与 `struct_size`, 插件只写其余字段;
/// - 版本协商用插件自己填的 `min_api_version`: 高于框架支持的版本就直接拒绝加载,
///   因此老主程序不会把新插件加载起来再用错布局;
/// - 结构体带 `struct_size`: 以后追加字段时老插件只写基线以内的部分, 框架按长度读。
typedef struct PluginxxInfo {
    int32_t                 api_version;     ///< 框架写入: 当前主程序的插件 API 版本
    int32_t                 min_api_version; ///< 插件写入: 需要的最低 API 版本 (0 = 不检查)
    uint32_t                struct_size;     ///< 框架写入: sizeof(PluginxxInfo)
    uint32_t                flags;           ///< 插件写入: 预留, 填 0
    PluginxxStringView name;        ///< 唯一标识 (只读借用)
    PluginxxStringView version;     ///< 插件版本 (只读借用, 可空)
    PluginxxStringView description; ///< 一句话说明 (只读借用, 可空)
} PluginxxInfo;

/// 基线: 重置时 = 完整布局; 以后追加字段保持不变 (改为 offsetof(第一个追加字段))
#define PLUGINXX_INFO_BASELINE_SIZE sizeof(PluginxxInfo)

/// ==================== 统一异步操作原语 ====================

/// 操作终结状态 (PluginxxOperatorNotify.done 的 status 参数)
#define PLUGINXX_OPERATOR_OK        0 ///< 成功 (payload = 结果数据)
#define PLUGINXX_OPERATOR_CANCELED 1 ///< 已取消 (payload 可为 NULL/空)
#define PLUGINXX_OPERATOR_FAILED    2 ///< 失败 (payload = 错误信息)

/// 完成通知器 (主程序实现并随 start 下发; 操作终结时被调方须【恰好回调一次】)
/// - payload: 只读借用字符串视图指针 (可为 NULL/空)
/// - 线程安全: 可从被调方的任意线程回调, 主程序内部投递回 io 线程唤醒等待协程
typedef struct PluginxxOperatorNotify {
    void(PLUGINXX_CALL*
             done)(void* host_ud, int32_t status, const PluginxxStringView* payload);
    void* host_ud;
} PluginxxOperatorNotify;

/// 完成回调 (统一形态; 主程序保证在主程序 io 线程派发)
/// payload 只读借用指针, 生命周期仅覆盖本次回调
typedef void(PLUGINXX_CALL* PluginxxOperatorCallback)(
    void*                          ud,
    int32_t                        status,
    const PluginxxStringView* payload
);

/// 不透明句柄 (本头只有前向声明; 定义留在实现侧, 插件只当不透明指针用)
///
/// 用法与约束 (下面几个句柄同样适用):
/// - 插件里只能声明指针、传参、比较, 不能 `sizeof` / 解引用 / new / delete (不完整类型, 写了会
///   直接编译报错);
/// - 身份由主程序托管, 伪造或过期的指针由主程序按进程内登记表安全忽略 (只当空操作);
/// - **定义必须留在实现侧, 且只能留在全局命名空间、只能有一种拼写**。把定义搬进本头等于把 C++
///   布局抬成 ABI (容器 / 智能指针 / 编译器与 CRT 版本全部耦合), 改名或放进命名空间则会让
///   插件与主程序看到两个不同的类型。
/// - 也不要为了“省事”把它们换成 `void*`: 不同句柄会变成同一个类型, 混用不再报错。

/// 异步调用句柄 (仅用于取消; 不可轮询/收尸; 主程序托管生命周期)
typedef struct PluginxxOperatorHandle PluginxxOperatorHandle;

/// 单次驱动请求 (主程序托管生命周期; 插件只持有裸指针用于取消)
///
/// 语义 (见 `pluginxx.scheduler` 接口表的 `request_driver` / `cancel_driver`):
/// - 一次 ticket 至多执行一次 drive_once 回调, 且永不内联执行 (主程序异步投递);
/// - ticket 持有插件实例的执行 lease, 因此 dlclose 不会越过它;
/// - 主程序保证 `cancel_driver` 之后该 ticket 不再执行回调。
typedef struct PluginxxDriver PluginxxDriver;

/// 驱动回调: 插件在此推进本地运行时一个有限步骤
/// - **不得阻塞、不得等待事件、不得同步调用主程序业务接口**;
/// - 在主程序 IO 线程执行 (可用 `is_io_thread` 校验);
/// - 异常必须由插件自行捕获 (跨越 C ABI 的异常是未定义行为)。
typedef void(PLUGINXX_CALL* PluginxxDriveOnceFn)(void* user_data);

/// 不透明协作式取消令牌。
/// 令牌只在当前受管工作函数执行期间有效；插件不得保存该指针。
typedef struct PluginxxCancelToken PluginxxCancelToken;
typedef int32_t(PLUGINXX_CALL* PluginxxCancelIsRequestedFn)(
    const PluginxxCancelToken* token
);

struct PluginxxCancelToken {
    PluginxxCancelIsRequestedFn is_requested;
    void*                            host_ud;
};

static inline int32_t pluginxx_cancel_is_requested(const PluginxxCancelToken* token) {
    return token && token->is_requested ? token->is_requested(token) : 0;
}

/// 协作式取消请求函数 (【主程序 io 线程调用】, 非阻塞):
typedef void(PLUGINXX_CALL* PluginxxOperatorCancelFunction)(void* user_data, void* op);

/* ==================== 事件订阅句柄 / 前向声明 ==================== */

typedef struct PluginxxSubscription PluginxxSubscription;

/// 能力方法处理器启动函数 (操作约定):
typedef void*(PLUGINXX_CALL* PluginxxCapabilityStartFunction)(
    void*                              ctx,
    const PluginxxHost*           caller_host,
    const PluginxxStringView*     method,
    const PluginxxStringView*     args_json,
    const PluginxxOperatorNotify* notify,
    PluginxxString*               error_out
);

/* ==================== 核心主程序函数表 ==================== */

/// 核心表版本 (主程序填进 `PluginxxHostVtable.version`)
///
/// 表头与其它接口表同一套规矩: 成员只能追加在表尾, 追加时 `_VERSION` +1、
/// `_BASELINE_SIZE` 不变; `_MIN_VERSION` 是本头这份代码能与之配合工作的最低版本。
#define PLUGINXX_HOST_VTABLE_VERSION     1
#define PLUGINXX_HOST_VTABLE_MIN_VERSION 1
#define PLUGINXX_HOST_VTABLE_BASELINE_SIZE sizeof(PluginxxHostVtable)

/// 核心 vtable: 极简正交基 (内存操作 + COM 风格接口表查询)
///
/// - **表头在最前**: 读成员之前先用 [pluginxx_host_vtable_usable] 判一眼, 追加段成员
///   还要判 `struct_size` 覆盖到那个成员 (C++ 侧用 `pluginxx::ifaceHas`);
/// - **三个成员是冻结的基线**: 新能力一律 `query_interface` 查新表, 不要往这里加函数; 真要加,
///   只能追加在表尾并跟上表头规矩, 否则新插件对老主程序会越过表尾读到相邻内存;
/// - 表头偏移在本头末尾做了编译期自检 (0 / 4 / 8), 写错布局不会拖到运行期才暴露。
typedef struct PluginxxHostVtable {
    uint32_t struct_size; ///< 主程序填 sizeof(PluginxxHostVtable)
    int32_t  version;     ///< 主程序填 [PLUGINXX_HOST_VTABLE_VERSION]

    /* ---- 内存 (跨 CRT 堆边界的唯一分配通道; 任意线程可调用) ---- */
    void*(PLUGINXX_CALL* alloc)(uint64_t size);
    void(PLUGINXX_CALL* free)(void* ptr);

    /* ---- COM 风格接口表查询 (QueryInterface; 任意线程可调用) ---- */
    const void*(PLUGINXX_CALL* query_interface)(
        const PluginxxHost*       host,
        const PluginxxStringView* iid
    );
} PluginxxHostVtable;

struct PluginxxHost {
    const PluginxxHostVtable* vtable; ///< 核心函数表 (主程序静态)
    void* opaque; ///< 主程序内部 (指向插件实例状态, 插件不得使用)
};

/* ==================== 核心表入口 (插件侧统一从这里调用) ==================== */

/// 核心表是否可用: 表存在、版本达到最低要求、表长覆盖基线
///
/// - `struct_size = 0` 表示主程序没有填表头, 按**不可用**处理 (宁可插件降级, 不要读错位置);
/// - 插件侧不要直接解引用成员指针, 一律走下面三个入口。
static inline int32_t pluginxx_host_vtable_usable(const PluginxxHostVtable* vtable) {
    if (!vtable) {
        return 0;
    }
    return vtable->version >= PLUGINXX_HOST_VTABLE_MIN_VERSION
                && vtable->struct_size >= PLUGINXX_HOST_VTABLE_BASELINE_SIZE
            ? 1
            : 0;
}

/// 申请主程序堆内存 (表不可用或分配失败返回 NULL)
static inline void* pluginxx_host_alloc(const PluginxxHost* host, uint64_t size) {
    if (!host || !pluginxx_host_vtable_usable(host->vtable) || !host->vtable->alloc) {
        return NULL;
    }
    return host->vtable->alloc(size);
}

/// 释放主程序堆内存 (空指针与不可用表都是空操作)
static inline void pluginxx_host_free(const PluginxxHost* host, void* ptr) {
    if (!ptr || !host || !pluginxx_host_vtable_usable(host->vtable) || !host->vtable->free) {
        return;
    }
    host->vtable->free(ptr);
}

/// 查接口表 (表不可用或主程序不实现该 IID 时返回 NULL)
static inline const void* pluginxx_host_query_interface(
    const PluginxxHost*       host,
    const PluginxxStringView* iid
) {
    if (!host || !iid || !pluginxx_host_vtable_usable(host->vtable)
        || !host->vtable->query_interface) {
        return NULL;
    }
    return host->vtable->query_interface(host, iid);
}

/* 表头偏移固定在 0 / 4, 成员从 8 开始: 任何一方的头文件或编译选项写错,
   都在编译期报错, 而不是在插件加载后变成奇怪的崩溃。32/64 位都成立。 */
#if defined(__cplusplus)
static_assert(offsetof(PluginxxHostVtable, struct_size) == 0, "核心表表头必须在最前");
static_assert(offsetof(PluginxxHostVtable, version) == 4, "核心表 version 紧跟 struct_size");
static_assert(offsetof(PluginxxHostVtable, alloc) == 8, "核心表成员必须从表头之后开始");
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(offsetof(PluginxxHostVtable, struct_size) == 0, "核心表表头必须在最前");
_Static_assert(offsetof(PluginxxHostVtable, version) == 4, "核心表 version 紧跟 struct_size");
_Static_assert(offsetof(PluginxxHostVtable, alloc) == 8, "核心表成员必须从表头之后开始");
#endif

/* ==================== 插件入口符号 (dlsym) ==================== */

/// 元信息入口: 框架填好 `api_version` / `struct_size`, 插件填其余字段并返回 0
/// - 返回非 0 或 `name` 为空 = 元信息不可用, 加载失败;
/// - 这是唯一个**同步**入口: 只写几个常量字段, 不读盘、不建对象。
typedef int32_t(PLUGINXX_CALL* PluginxxGetInfoFn)(PluginxxInfo* out);

/// 实例创建入口 (构造 + 注册合为一体; 在插件执行线程上调用)
///
/// 协议 (与其它生命周期入口一致): **调用 → 恰好一次 `notify->done`**。
/// - `*plugin_ctx`: 入参为已有的插件上下文 (首次创建时为 NULL), **出参必须同步写出**;
///   插件在这里 `new Ctx` + `init(host)`, 把指针存进 `*plugin_ctx`;
/// - 然后可以直接 `notify->done(OK)` 表示同步完成, 也可以先返回、稍后
///   (协程/工作线程) 再 done —— 主程序会等到完成包才继续加载;
/// - 失败: `notify->done(FAILED, 原因)` (或 `error_out`), 主程序撤销已生效的注册、
///   调一次 `destroy` 然后关库。
///
/// **可重入**: 同一个实例第二次调用 `create` (禁用后再启用) 时 `*plugin_ctx` 已是
/// 上次的上下文 (非 NULL), 插件据此只做注册、不要重建上下文:
/// ```c
/// if (*plugin_ctx == NULL) { ctx = new Ctx(); ctx->init(host); *plugin_ctx = ctx; }
/// else { ctx = static_cast<Ctx*>(*plugin_ctx); }
/// // 然后做注册事务
/// ```
typedef void(PLUGINXX_CALL* PluginxxCreateFn)(
    const PluginxxHost*           host,
    void**                        plugin_ctx,
    const PluginxxOperatorNotify* notify,
    PluginxxString*               error_out
);

/// 停用入口: 撤销注册与自管资源 (线程/定时器/订阅), **保留插件上下文**
/// - 可重复调用 (已停用时直接 done(OK));
/// - 停止后可再次 `create` 重新注册 (上下文不重建)。
typedef void(PLUGINXX_CALL* PluginxxStopFn)(
    void*                         plugin_ctx,
    const PluginxxOperatorNotify* notify,
    PluginxxString*               error_out
);

/// 销毁入口: 释放本地对象 (**在插件执行线程上调用, 可以慢**)
/// - 完成后主程序才在工作线程 `dlclose`, 所以入口里**不要**自己关库;
/// - 完成后 `plugin_ctx` 即失效, 主程序不再使用它。
typedef void(PLUGINXX_CALL* PluginxxDestroyFn)(
    void*                         plugin_ctx,
    const PluginxxOperatorNotify* notify,
    PluginxxString*               error_out
);

/// 全部生命周期入口的公共约定:
/// - `create` / `stop` / `destroy` 一律 `void` + 完成通知, 不用"返回值表示成败";
/// - 只有每作用域的 `mount` 返回 user data (否则 `unmount` 拿不到它);
/// - 异常必须由插件自己捕获 (跨越 C ABI 抛异常是未定义行为), SDK 的导出宏处理了这一层。

/* ==================== 插件入口符号名 (由主程序定义, 见 pluginxx/api/entry.h) ==================== */

/// 插件框架**不**定义入口符号名常量: 符号名属于主程序命名空间
/// (形如 `<主程序前缀>_plugin_agent_*` / `<主程序前缀>_plugin_client_*`)。
/// - 主程序侧: 覆写 `pluginxx::PluginHostLifecycle::entrySymbols()` 交出符号名;
/// - 插件侧: 用 `PLUGINXX_EXPORT_PLUGIN(SymbolPrefix, ...)` (见 kit.h) 生成入口。

/// 内置插件描述 (合并编译进主程序二进制的插件; 静态数组, 进程生命周期有效)
typedef struct PluginxxBuiltinInfo {
    PluginxxStringView name; ///< 插件唯一名 (如 "example_plugin"); NULL = 空表占位
    PluginxxGetInfoFn get_info; ///< 可空 (加载前元信息校验, 与 dlsym 可选符号同语义)
    PluginxxCreateFn create; ///< 必需 (实例创建 = 构造 + 注册, 与 get_info 同一导出宏生成)
    PluginxxStopFn  stop;  ///< 可空 (关闭事务, destroy 前调用)
    PluginxxDestroyFn destroy; ///< 可空 (实例销毁)
    /// 主程序的"每作用域挂载"入口 (可空; 类型由主程序解释, 框架只原样转发)
    void* mount;
    void* unmount;
} PluginxxBuiltinInfo;

// 与 PluginxxBuiltinInfo 同步生成于主程序侧的内置插件清单源码
typedef struct PluginxxBuiltinManifest {
    PluginxxStringView name; ///< 插件名
    PluginxxStringView yaml; ///< plugin.yaml 原文 (UTF-8, 静态只读)
} PluginxxBuiltinManifest;

/* ==================== 内置插件清单 (主程序提供) ==================== */

/// 内置插件 (合并编译进主程序二进制的插件) 的描述数组与内嵌清单数组由**主程序**定义,
/// 并在启动早期经 `pluginxx::setBuiltinPluginProvider` 注册给插件框架
/// (见 `pluginxx/host/manifest.h`); 插件框架因此不引用任何主程序导出的符号。

#ifdef __cplusplus
}
#endif

#pragma pack(pop)

#endif /* PLUGINXX_API_ABI_H */
