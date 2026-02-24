#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "modbus/connect/manager.h"
#include "modbus/point/point.h"
#include "modbus/protocol/protocol.h"

namespace ems::launch {
    // 配置变更类型：用于任务调度的增删改识别。
    enum class ChangeType { Added, Modified, Removed };

    // 任务运行状态：用于监控连接与采集生命周期。
    enum class TaskStatus { Initializing, Connecting, Running, Stopping, Failed };

    // 线程安全的状态存储与读取。
    struct StatusState {
        // 设置当前状态与可选提示信息。
        void Set(TaskStatus new_status, std::string message = {});

        // 获取当前状态。
        TaskStatus Get() const;

        // 获取当前状态附带消息。
        std::string Message() const;

    private:
        mutable std::mutex mutex_;
        TaskStatus status_ = TaskStatus::Initializing;
        std::string message_;
    };

    // 时序数据结构（示例），实际可按业务扩展字段。
    struct TsData {
        std::string key;
        double value = 0.0;
        std::int64_t timestamp_ms = 0;
    };

    // 采集错误类型：用于区分是否需要重连。
    enum class CollectErrorType { None, Io, Business, Other };

    // 采集错误信息承载结构。
    struct CollectError {
        CollectErrorType type = CollectErrorType::None;
        std::string message;
    };

    // 采集结果：成功时携带数据，失败时携带错误。
    struct CollectOutcome {
        std::vector<TsData> data;
        std::optional<CollectError> error;
        bool ok() const { return !error.has_value(); }
    };

    // 轻量停止令牌：用于跨线程停止信号。
    class StopToken {
    public:
        // 请求停止。
        void RequestStop();

        // 查询是否请求停止。
        bool StopRequested() const;

    private:
        std::atomic<bool> stop_{false};
    };

    // Modbus 连接参数封装：支持 RTU/TCP 两种。
    struct ProtocolParam {
        modbus::ProtocolType type = modbus::ProtocolType::RTU;
        modbus::RtuConnection rtu;
        modbus::TcpConnection tcp;

        // 快捷构造 RTU 参数。
        static ProtocolParam Rtu(modbus::RtuConnection rtu_param);

        // 快捷构造 TCP 参数。
        static ProtocolParam Tcp(modbus::TcpConnection tcp_param);

        // 返回用于任务标识的字符串（RTU path 或 TCP socket）。
        std::string Identifier() const;

        // 访问 RTU 参数（不做类型检查）。
        const modbus::RtuConnection &AsRtu() const;

        // 访问 TCP 参数（不做类型检查）。
        const modbus::TcpConnection &AsTcp() const;
    };

    // 采集器函数签名：输入请求队列与超时，输出采集结果。
    using Collector = std::function<CollectOutcome(
        const std::string &identifier,
        std::deque<modbus::protocol::ModbusRequest> requests,
        std::chrono::milliseconds timeout)>;

    // RTU/TCP 采集器集合。
    struct CollectorBundle {
        Collector rtu;
        Collector tcp;
    };

    class ConfigStore;
    class DataHandlerContext;

    // 任务句柄：管理生产者、消费者和连接线程。
    struct JobHandle {
        std::thread producer;
        std::thread consumer;
        std::thread connector;
        std::shared_ptr<StopToken> stop_token;
        std::shared_ptr<StatusState> status;

        JobHandle() = default;

        JobHandle(JobHandle &&) noexcept = default;

        JobHandle &operator=(JobHandle &&) noexcept = default;

        JobHandle(const JobHandle &) = delete;

        JobHandle &operator=(const JobHandle &) = delete;

        ~JobHandle();

        // 请求停止并等待线程结束。
        void Stop();
    };

    // Modbus 任务启动器：对外创建完整的生产/消费链路。
    class ModbusTaskSpawner {
    public:
        JobHandle SpawnTask(const std::string &job_id,
                            const ProtocolParam &param,
                            DataHandlerContext *data_handler,
                            ConfigStore *config_store,
                            const CollectorBundle &collectors) const;
    };

    // 任务管理器：根据配置变更增删改任务。
    class TaskManager {
    public:
        TaskManager(ConfigStore *config_store, CollectorBundle collectors);

        // 根据变更列表进行任务协调。
        void ReconcileJobs(const std::vector<std::pair<ProtocolParam, ChangeType> > &changes);

        // 停止全部任务并关闭数据处理器。
        void ShutdownAll();

        // 访问全局数据处理器。
        DataHandlerContext &data_handler();

    private:
        void SpawnJob(const ProtocolParam &param);

        void StopJob(const std::string &job_id);

        std::string ExtractJobId(const ProtocolParam &param) const;

        ConfigStore *config_store_ = nullptr;
        CollectorBundle collectors_;
        std::unique_ptr<DataHandlerContext> data_handler_;
        std::mutex mutex_;
        std::unordered_map<std::string, JobHandle> jobs_;
    };

    // 提供点位配置并在变更时通知监听者。
    class ConfigStore {
    public:
        using Listener = std::function<void()>;
        using ListenerId = std::uint64_t;

        // 设置 RTU 点位列表。
        void SetRtuPoints(std::vector<modbus::Point> points);

        // 设置 TCP 点位列表。
        void SetTcpPoints(std::vector<modbus::Point> points);

        // 获取指定协议的点位列表。
        std::vector<modbus::Point> GetPoints(modbus::ProtocolType type) const;

        // 订阅指定设备标识的变更通知。
        ListenerId RegisterListener(const std::string &identifier, Listener listener);

        // 取消订阅。
        void UnregisterListener(const std::string &identifier, ListenerId listener_id);

        // 主动触发变更通知。
        void NotifyChanged(const std::string &identifier);

    private:
        mutable std::mutex mutex_;
        std::vector<modbus::Point> rtu_points_;
        std::vector<modbus::Point> tcp_points_;
        std::unordered_map<std::string, std::unordered_map<ListenerId, Listener> > listeners_;
        std::atomic<ListenerId> next_listener_id_{1};
    };

    // 全局数据处理器：对采集结果做批量聚合与下游分发。
    class DataHandlerContext {
    public:
        explicit DataHandlerContext(std::size_t capacity = 2048);

        ~DataHandlerContext();

        // 非阻塞提交采集结果。
        bool TrySubmit(std::string job_id, CollectOutcome outcome);

        // 触发停止并等待处理线程退出。
        void Shutdown();

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
} // namespace ems::launch
