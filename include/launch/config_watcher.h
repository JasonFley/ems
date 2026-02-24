#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "task/modbus.h"

namespace ems::launch {
    // 配置拉取模式：Init 用于首次全量加载，Update 用于增量刷新。
    enum class FetchMode { Init, Update };

    // 仅包含 Modbus 侧的全局配置（RTU/TCP 点位列表）。
    struct GlobalConfig {
        std::vector<modbus::Point> rtu_points;
        std::vector<modbus::Point> tcp_points;
    };

    // 变更列表：协议参数 + 变更类型（新增/删除/修改）。
    using ConfigChange = std::vector<std::pair<ProtocolParam, ChangeType> >;

    // 简易线程安全通道，用于传递配置变更列表。
    class ConfigChangeChannel {
    public:
        // 发送变更列表到队列，队列关闭返回 false。
        bool Send(ConfigChange changes);

        // 带超时的接收；超时或队列空返回 false。
        bool Receive(ConfigChange *out, std::chrono::milliseconds timeout);

        // 关闭通道，唤醒所有等待者。
        void Close();

        // 是否已关闭。
        bool closed() const;

    private:
        mutable std::mutex mutex_;
        std::condition_variable cond_;
        std::queue<ConfigChange> queue_;
        bool closed_ = false;
    };

    class ConfigWatcher {
    public:
        // 拉取配置：将原始 JSON 输出到 out。
        using FetchFn = std::function<bool(nlohmann::json * out, std::string * error)>;
        // 解析配置：将原始 JSON 转为 GlobalConfig。
        using ClassifyFn =
        std::function<bool(const nlohmann::json & raw, GlobalConfig * out, std::string * error)>;
        // 配置落地回调：用于更新全局配置存储。
        using ConfigSink = std::function<void(const GlobalConfig &config)>;

        // 创建 ConfigWatcher，同时返回变更通道。
        static std::pair<std::shared_ptr<ConfigWatcher>, std::shared_ptr<ConfigChangeChannel> > Create(
            FetchFn fetch_fn,
            ClassifyFn classify_fn,
            ConfigSink config_sink,
            std::chrono::milliseconds retry_interval);

        // 执行一次拉取与比较流程，mode 决定 Init/Update 的行为。
        bool WatchConfigChanges(FetchMode mode, std::string *error = nullptr);

        // 访问变更通道。
        std::shared_ptr<ConfigChangeChannel> channel() const;

    private:
        // 协议参数哈希：用于去重比较。
        struct ProtocolParamHash {
            std::size_t operator()(const ProtocolParam &param) const;
        };

        // 协议参数相等比较：严格比较 RTU/TCP 的关键字段。
        struct ProtocolParamEqual {
            bool operator()(const ProtocolParam &lhs, const ProtocolParam &rhs) const;
        };

        using ProtocolParamSet = std::unordered_set<ProtocolParam, ProtocolParamHash, ProtocolParamEqual>;

        ConfigWatcher(FetchFn fetch_fn,
                      ClassifyFn classify_fn,
                      ConfigSink config_sink,
                      std::chrono::milliseconds retry_interval,
                      std::shared_ptr<ConfigChangeChannel> channel);

        // 内部流程：拉取 -> 去重 -> 解析 -> 比较 -> 通知 -> 落地。
        bool DoFetchAndUpdate(FetchMode mode, std::string *error);

        // 拉取配置。
        bool FetchConfig(nlohmann::json *out, std::string *error);

        // 解析配置。
        bool ClassifyConfig(const nlohmann::json &raw, GlobalConfig *out, std::string *error);

        // 根据模式比较新旧配置，生成变更列表。
        ConfigChange CompareAndUpdate(const GlobalConfig &new_config, FetchMode mode);

        // 将变更列表发送到通道。
        bool Notify(const ConfigChange &changes, std::string *error);

        // 从点位列表提取协议参数集合。
        static ProtocolParamSet ExtractProtocolParams(const std::vector<modbus::Point> &points);

        // 对配置 JSON 计算哈希，用于快速去重。
        static std::size_t CalculateHash(const nlohmann::json &data);

        FetchFn fetch_fn_;
        ClassifyFn classify_fn_;
        ConfigSink config_sink_;
        std::chrono::milliseconds retry_interval_;

        std::shared_ptr<ConfigChangeChannel> channel_;
        std::mutex fetch_mutex_;
        // Init 过程中阻止 Update 竞争。
        std::atomic<bool> init_in_progress_{false};

        // 用于保存上一次配置的状态（哈希与参数集合）。
        mutable std::mutex state_mutex_;
        std::optional<std::size_t> last_config_hash_;
        ProtocolParamSet last_protocol_params_;
    };
} // namespace ems::launch