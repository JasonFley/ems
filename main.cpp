#include <atomic>
#include <csignal>
#include <chrono>
#include <thread>
#include <unordered_set>

#include "launch/config_watcher.h"
#include "launch/task_manager.h"
#include "logging/logging.h"
#include "task/modbus.h"

namespace {
    // 进程停止标记，由信号处理函数修改。
    std::atomic<bool> g_stop{false};

    // 捕获 Ctrl+C / 终止信号，通知主循环退出。
    void HandleSignal(int) {
        g_stop.store(true);
    }

    // 构造一份默认的 RTU/TCP 点位配置，用于演示主流程。
    ems::launch::GlobalConfig BuildDefaultConfig() {
        ems::launch::GlobalConfig config;

        // RTU 示例点位。
        modbus::Point rtu_point;
        rtu_point.id = "rtu-demo-1";
        rtu_point.protocol_type = modbus::ProtocolType::RTU;
        rtu_point.connection_config = modbus::ConnectionConfig::Rtu(
            modbus::RtuConnection{
                "COM1", 9600, modbus::SerialDataBits::Eight,
                modbus::SerialStopBits::One, modbus::SerialParity::None
            });
        rtu_point.address = 1;
        rtu_point.function_code = 3;
        rtu_point.register_address = 0;
        rtu_point.polling_interval = 1000;
        rtu_point.data_type = "U16";
        rtu_point.key = "rtu_demo_value";
        rtu_point.unit = "unit";
        config.rtu_points.push_back(rtu_point);

        // TCP 示例点位。
        modbus::Point tcp_point;
        tcp_point.id = "tcp-demo-1";
        tcp_point.protocol_type = modbus::ProtocolType::TCP;
        tcp_point.connection_config = modbus::ConnectionConfig::Tcp(
            modbus::TcpConnection{"127.0.0.1:502"});
        tcp_point.address = 1;
        tcp_point.function_code = 3;
        tcp_point.register_address = 0;
        tcp_point.polling_interval = 1000;
        tcp_point.data_type = "U16";
        tcp_point.key = "tcp_demo_value";
        tcp_point.unit = "unit";
        config.tcp_points.push_back(tcp_point);

        return config;
    }

    // 将配置写入 ConfigStore，并通知对应设备标识发生变更。
    void ApplyConfig(ems::launch::ConfigStore &store, const ems::launch::GlobalConfig &config) {
        store.SetRtuPoints(config.rtu_points);
        store.SetTcpPoints(config.tcp_points);

        // 生成变更通知的设备标识集合（RTU path / TCP socket）。
        std::unordered_set<std::string> identifiers;
        for (const auto &point: config.rtu_points) {
            if (point.connection_config.IsRtu()) {
                identifiers.insert(point.connection_config.AsRtu().path);
            }
        }
        for (const auto &point: config.tcp_points) {
            if (point.connection_config.IsTcp()) {
                identifiers.insert(point.connection_config.AsTcp().socket_address);
            }
        }
        for (const auto &id: identifiers) {
            store.NotifyChanged(id);
        }
    }

    // 创建一个示例采集器，仅打印请求信息。
    ems::launch::Collector MakeCollector(const std::string &tag) {
        return [tag](const std::string &identifier,
                     std::deque<modbus::protocol::ModbusRequest> requests,
                     std::chrono::milliseconds timeout) -> ems::launch::CollectOutcome {
            ems::Logger()->info("[{}] collect identifier={} requests={} timeout_ms={}",
                                tag,
                                identifier,
                                requests.size(),
                                timeout.count());
            return ems::launch::CollectOutcome{};
        };
    }
} // namespace

int main() {
    // 注册退出信号。
    std::signal(SIGINT, HandleSignal);
    std::signal(SIGTERM, HandleSignal);

    // 启动时先初始化 logging，确保所有日志都按配置输出。
    ems::InitLogging("config/logging.toml");

    // 准备配置存储与采集器。
    ems::launch::ConfigStore config_store;
    ems::launch::CollectorBundle collectors;
    collectors.rtu = MakeCollector("RTU");
    collectors.tcp = MakeCollector("TCP");

    // 创建任务管理器（内部会管理 Modbus 任务生命周期）。
    auto task_manager =
            std::make_shared<ems::launch::TaskManager>(&config_store, collectors);

    // 配置拉取/解析回调：这里用默认配置模拟，实际可接入 JSON/DB/HTTP。
    const auto config = BuildDefaultConfig();
    auto fetch_fn = [config](nlohmann::json *out, std::string *error) -> bool {
        if (!out) {
            if (error) {
                *error = "output json is null";
            }
            return false;
        }
        // 用固定 JSON 作为哈希去重的基准。
        nlohmann::json j;
        j["seed"] = "default-config";
        j["rtu_count"] = config.rtu_points.size();
        j["tcp_count"] = config.tcp_points.size();
        *out = std::move(j);
        return true;
    };
    auto classify_fn = [config](const nlohmann::json &,
                                ems::launch::GlobalConfig *out,
                                std::string *error) -> bool {
        if (!out) {
            if (error) {
                *error = "output config is null";
            }
            return false;
        }
        // 将默认配置作为解析结果。
        *out = config;
        return true;
    };
    auto config_sink = [&config_store](const ems::launch::GlobalConfig &cfg) {
        ApplyConfig(config_store, cfg);
    };

    // 创建 ConfigWatcher，并获取配置变更通道。
    auto watcher_pair = ems::launch::ConfigWatcher::Create(
        fetch_fn, classify_fn, config_sink, std::chrono::seconds(10));
    auto config_watcher = watcher_pair.first;
    auto config_channel = watcher_pair.second;

    // 首次初始化拉取，生成并下发任务。
    std::string init_error;
    if (!config_watcher->WatchConfigChanges(ems::launch::FetchMode::Init, &init_error)) {
        ems::Logger()->error("ConfigWatcher init failed: {}", init_error);
        return 1;
    }

    // 启动 TaskManagerRunner，持续消费配置变更。
    ems::launch::TaskManagerRunner runner(task_manager, config_channel);
    std::thread runner_thread([&runner] { runner.Run(); });

    // 定时触发 Update 模式拉取（模拟配置热更新）。
    std::thread update_thread([&config_watcher] {
        while (!g_stop.load()) {
            config_watcher->WatchConfigChanges(ems::launch::FetchMode::Update);
            std::this_thread::sleep_for(std::chrono::seconds(5));
        }
    });

    // 主线程阻塞等待退出信号。
    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    // 触发退出：停止 runner 并关闭通道。
    runner.Stop();
    config_channel->Close();

    if (update_thread.joinable()) {
        update_thread.join();
    }
    if (runner_thread.joinable()) {
        runner_thread.join();
    }

    ems::Logger()->info("Exit.");
    return 0;
}
