/// 声明式界面表: 声明项 (entry / menu / 音效 / 可选样式)、内容 (按需生成并存到插槽上的
/// UI JSON) 以及插槽。
///
/// 主程序从自己的缓存渲染, 绘制时不会同步调用插件: 没有内容时 insert 插槽什么都不画,
/// replace 插槽画内置 UI, `UISlot` 画它的 `fallback`。
///
/// - **声明项**只带数据 (没有 UI 树): 长什么样由主程序决定;
/// - **内容**按插槽注册, 带一个生成函数; 主程序在插槽被使用、插件请求刷新、变量变化时向它要内容;
/// - 插件可以**声明自己的插槽** (`plugin.<pluginId>.ui.<name>`), 让别的插件
///   往里放内容。
///
/// 插槽 id 与变量 id 是项目数据: 主程序注入自己的目录
/// (`pluginxx/host/ui_slots.h`), 本头只固定传输形状。
///
/// IID 按共享表的约定 (`PLUGINXX_APP_ID("ui")` → `<app>.ui`)。
#ifndef PLUGINXX_API_UI_H
#define PLUGINXX_API_UI_H

#include "pluginxx/api/abi.h"
#include "pluginxx/api/app.h"
#include "pluginxx/api/result.h"

/* 结构体 8 字节对齐: pack 放在 include 之后、extern "C" 之外 */
#pragma pack(push, 8)

#ifdef __cplusplus
extern "C" {
#endif

#define PLUGINXX_IFACE_UI PLUGINXX_APP_ID("ui")
/// v3: 内容与插槽从声明项里拆出 (去掉 `update_entry`)
/// v4: 成员与生成函数改用异步操作约定
#define PLUGINXX_IFACE_UI_VERSION 4
#define PLUGINXX_IFACE_UI_MIN_VERSION 4
/* 基线: 复位时等于完整布局; 之后停在新追加成员之前的位置。 */
#define PLUGINXX_IFACE_UI_BASELINE_SIZE sizeof(PluginxxUiIface)

/* UI 项动作 (`data.action`); 措辞与界面描述层一致。 */
/// 打开声明式插件页面: {"kind":"route","route":"ext://<pluginId>/<contentId>"}
#define PLUGINXX_UI_ACTION_ROUTE "route"
/// 调用能力: {"kind":"call","name":"<name>","args":{...},"timeoutMs":?}
/// 纯字符串 `"<name>"` 表示同样的意思。
#define PLUGINXX_UI_ACTION_CALL "call"
/// 没有动作 (只展示)。
#define PLUGINXX_UI_ACTION_NONE "none"

/// 声明项注册规格 (entry / menu / 音效 / 可选样式元数据)。
///
/// `item_id` 可以是插件命名空间里的短名 (框架会补上
/// `plugin.<pluginId>.`), 也可以是属于本插件的完整名。
/// `data_json` 是各类型自己的数据 (JSON 对象); UI 内容不放这里,
/// 需要显示界面时注册内容 (`register_content`)。
typedef struct PluginxxUiEntrySpec {
    int32_t  version;      ///< == 1
    uint32_t struct_size;  ///< == sizeof(PluginxxUiEntrySpec)

    PluginxxStringView item_id;   ///< "card" or "plugin.ad_skipper.card"
    PluginxxStringView type;      ///< 主程序目录里的插槽 id
    PluginxxStringView data_json; ///< JSON object

    int32_t order;  ///< 排序权重 (小的在前; 权重相同按注册顺序)
    int32_t flags;  ///< 保留 (必须为 0)
} PluginxxUiEntrySpec;

/// 一条内容的注册规格。
///
/// 生成函数把声明的变量转成 UI JSON: 它收到 `context`
/// (按 `deps` 里列的变量组成的 JSON 对象), 回答
/// `{"json": <ui json>, "data": <任意 json, 原样保存>}`。
/// 它必须够快: 要等网络或文件时, 先返回一个占位内容, 数据到了再调
/// `push_content`。
///
/// `title` / `depict` 是给人看的: 可选插槽在任何内容存在之前就得列出候选,
/// 所以名字必须在注册时给。
typedef struct PluginxxUiContentSpec {
    int32_t  version;      ///< == 1
    uint32_t struct_size;  ///< == sizeof(PluginxxUiContentSpec)

    PluginxxStringView id;        ///< 短 id (同一插件、同一插槽内唯一)
    PluginxxStringView slot;      ///< 完整或短的插槽 id; 可以是 plugin.<self>.ui.<name>
    /// 显示名 (内容存在之前, 可选插槽用它列候选; 空 = 用 id)
    PluginxxStringView title;
    /// 一行说明 (在可选插槽里作为副标题; 可以为空)
    PluginxxStringView depict;
    /// 内容适用的页面路由 (JSON 数组; 只对页面背景有意义)
    ///
    /// 注册时就需要: 客户端要在任何内容存在之前挑出"这一页画哪一个"。
    /// 为空或不给 = 适用于所有普通页面。
    PluginxxStringView routes_json;
    PluginxxStringView deps_json; ///< 变量 id 的 JSON 数组 (只订阅并传入这些)
    int32_t            order;     ///< 排序权重 (小的在前)
    int32_t min_interval_ms;      ///< 0 = 不限时间; > 0 = 两次生成之间的最小间隔
    int32_t            flags;     ///< 保留 (必须为 0)

    /// 生成函数: `ctx_json` 是上下文对象; 通过 `notify` 恰好回答一次
    ///
    /// - 成功: `notify->done(host_ud, PLUGINXX_OPERATOR_OK, {"json":…,"data":…})`;
    /// - 可以立即完成, 也可以稍后完成 (协程 / 异步请求);
    /// - 失败: `notify->done(host_ud, PLUGINXX_OPERATOR_FAILED, "reason")`
    ///   (主程序保留最后一份有效内容, 并记一条日志);
    /// - 它必须够快: 主程序不会为了等它而停下绘制。
    ///
    /// 完成协议与能力处理函数相同: 参数顺序是
    /// `(host, ctx, user_data, notify, error_out)`。
    void(PLUGINXX_CALL *generate)(
        const PluginxxHost*           host,
        const PluginxxStringView*     ctx_json,
        void*                         user_data,
        const PluginxxOperatorNotify* notify,
        PluginxxString*               error_out
    );
    void* user_data; ///< 生成函数的上下文 (可以为空)
} PluginxxUiContentSpec;

/// 插件声明的插槽 (只允许 `insert` / `replace`)。
typedef struct PluginxxUiSlotSpec {
    int32_t  version;      ///< == 1
    uint32_t struct_size;  ///< == sizeof(PluginxxUiSlotSpec)

    PluginxxStringView id;   ///< plugin.<self>.ui.<name>
    PluginxxStringView kind; ///< "insert" / "replace"
    int32_t            flags; ///< 保留 (必须为 0)
} PluginxxUiSlotSpec;

typedef struct PluginxxUiIface {
    int32_t  version;     ///< the host fills PLUGINXX_IFACE_UI_VERSION
    uint32_t struct_size;

    /* ---- entries ---- */

    /// 注册 / 替换一个声明项。
    ///
    /// 完成时: `status = OK` 且没有结果数据; 失败时文本说明原因
    /// (`arg` / `state` / `unknown_type` / `namespace`)。
    PluginxxOperatorHandle*(PLUGINXX_CALL* register_entry)(
        const PluginxxHost*       host,
        const PluginxxUiEntrySpec* spec,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );

    /// 注销一个声明项 (必须属于本插件; 不存在时以 `not_found` 失败)。
    PluginxxOperatorHandle*(PLUGINXX_CALL* unregister_entry)(
        const PluginxxHost*       host,
        const PluginxxStringView* item_id,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );

    /// 列出本插件注册的声明项 (JSON 数组)。
    PluginxxOperatorHandle*(PLUGINXX_CALL* list_entries)(
        const PluginxxHost*       host,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );

    /* ---- content ---- */

    /// 注册 / 替换一条内容。
    /// - 同一个 (slot, 短 id) 再注册一次会替换那一条 (deps / order /
    ///   生成函数也一并替换);
    /// - 完成时: `status = OK` 且没有结果数据; 失败时文本说明原因
    ///   (`arg` / `state` / `unknown_slot` / `namespace`)。
    PluginxxOperatorHandle*(PLUGINXX_CALL* register_content)(
        const PluginxxHost*         host,
        const PluginxxUiContentSpec* spec,
        PluginxxOperatorCallback    cb,
        void*                       cb_ud,
        PluginxxString*             error_out
    );

    /// 注销一条内容 (短 id 或完整名; 不存在时以 `not_found` 失败)。
    PluginxxOperatorHandle*(PLUGINXX_CALL* unregister_content)(
        const PluginxxHost*       host,
        const PluginxxStringView* content_id,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );

    /// 直接发布内容, 不用等主程序来要:
    /// `content_json = {"json":…,"data":…}`。
    ///
    /// 框架只是把它入队 (不会回调进插件, 没有重入);
    /// 版本计数照常前进, 与生成出来的结果一样。
    PluginxxOperatorHandle*(PLUGINXX_CALL* push_content)(
        const PluginxxHost*       host,
        const PluginxxStringView* content_id,
        const PluginxxStringView* content_json,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );

    /// 列出本插件注册的内容 (JSON 数组: slot / id / deps / order)。
    PluginxxOperatorHandle*(PLUGINXX_CALL* list_contents)(
        const PluginxxHost*       host,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );

    /// 让主程序用当前变量重新生成 (插槽没有挂载也生效)。
    ///
    /// - `slot`: 插槽 id (短的或完整的);
    /// - `ids_json`: 本插件内容短 id 的数组; 空或 `[]` = 该插槽上本插件的
    ///   所有内容。
    /// 结果经项目的 content 事件到达主程序。
    PluginxxOperatorHandle*(PLUGINXX_CALL* update_slot)(
        const PluginxxHost*       host,
        const PluginxxStringView* slot,
        const PluginxxStringView* ids_json,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );

    /* ---- 插件声明的插槽 ---- */

    /// 声明一个插槽 (id 必须是 `plugin.<self>.ui.<name>`; kind 只能是 insert / replace)。
    PluginxxOperatorHandle*(PLUGINXX_CALL* define_slot)(
        const PluginxxHost*      host,
        const PluginxxUiSlotSpec* spec,
        PluginxxOperatorCallback cb,
        void*                    cb_ud,
        PluginxxString*          error_out
    );

    /// 撤销本插件声明的插槽 (它上面的内容也随之失效)。
    PluginxxOperatorHandle*(PLUGINXX_CALL* undefine_slot)(
        const PluginxxHost*       host,
        const PluginxxStringView* slot,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );

    /// 列出插槽表: 主程序保留的加上插件声明的。
    PluginxxOperatorHandle*(PLUGINXX_CALL* list_slots)(
        const PluginxxHost*       host,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );

    /* ---- notifications ---- */

    /// 显示一条消息 (等价于 toast 能力; 发出去就不管结果)。
    PluginxxOperatorHandle*(PLUGINXX_CALL* notify)(
        const PluginxxHost*       host,
        const PluginxxStringView* message_json,
        PluginxxOperatorCallback  cb,
        void*                     cb_ud,
        PluginxxString*           error_out
    );
} PluginxxUiIface;

#ifdef __cplusplus
}
#endif

#pragma pack(pop)

#endif /* PLUGINXX_API_UI_H */
