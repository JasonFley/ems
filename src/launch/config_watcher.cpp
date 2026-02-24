#include "launch/config_watcher.h"

#include <thread>

namespace ems::launch {
    // ==================== ConfigChangeChannel ====================

    bool ConfigChangeChannel::Send(ConfigChange changes) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closed_) {
            return false;
        }
        queue_.push(std::move(changes));
        cond_.notify_one();
        return true;
    }

    bool ConfigChangeChannel::Receive(ConfigChange *out, std::chrono::milliseconds timeout) {
        if (!out) {
            return false;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        cond_.wait_for(lock, timeout, [this] { return closed_ || !queue_.empty(); });
        if (queue_.empty()) {
            return false;
        }
        *out = std::move(queue_.front());
        queue_.pop();
        return true;
    }

    void ConfigChangeChannel::Close() {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
        cond_.notify_all();
    }

    bool ConfigChangeChannel::closed() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return closed_;
    }

    // ==================== ConfigWatcher ====================

    std::pair<std::shared_ptr<ConfigWatcher>, std::shared_ptr<ConfigChangeChannel> >
    ConfigWatcher::Create(FetchFn fetch_fn,
                          ClassifyFn classify_fn,
                          ConfigSink config_sink,
                          std::chrono::milliseconds retry_interval) {
        auto channel = std::make_shared<ConfigChangeChannel>();
        auto watcher = std::shared_ptr<ConfigWatcher>(new ConfigWatcher(
            std::move(fetch_fn), std::move(classify_fn), std::move(config_sink), retry_interval,
            channel));
        return {watcher, channel};
    }

    bool ConfigWatcher::WatchConfigChanges(FetchMode mode, std::string *error) {
        // Init 模式：独占执行，避免并发 Update 干扰。
        if (mode == FetchMode::Init) {
            init_in_progress_.store(true);
            std::unique_lock<std::mutex> lock(fetch_mutex_);
            const bool ok = DoFetchAndUpdate(mode, error);
            init_in_progress_.store(false);
            return ok;
        }

        // Update 模式：若 Init 进行中则直接跳过。
        if (init_in_progress_.load()) {
            return true;
        }

        // Update 模式：非阻塞尝试获取锁，避免并发拉取。
        std::unique_lock<std::mutex> lock(fetch_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) {
            return true;
        }
        return DoFetchAndUpdate(mode, error);
    }

    std::shared_ptr<ConfigChangeChannel> ConfigWatcher::channel() const {
        return channel_;
    }

    std::size_t ConfigWatcher::ProtocolParamHash::operator()(const ProtocolParam &param) const {
        // 根据协议类型拼装哈希，便于集合去重。
        std::size_t seed = 0;
        auto hash_combine = [&seed](std::size_t value) {
            seed ^= value + 0x9e3779b9 + (seed << 6) + (seed >> 2);
        };

        hash_combine(std::hash<int>{}(static_cast<int>(param.type)));
        if (param.type == modbus::ProtocolType::RTU) {
            hash_combine(std::hash<std::string>{}(param.rtu.path));
            hash_combine(std::hash<std::uint32_t>{}(param.rtu.baudrate));
            hash_combine(std::hash<int>{}(static_cast<int>(param.rtu.databits)));
            hash_combine(std::hash<int>{}(static_cast<int>(param.rtu.stopbits)));
            hash_combine(std::hash<int>{}(static_cast<int>(param.rtu.parity)));
        } else if (param.type == modbus::ProtocolType::TCP) {
            hash_combine(std::hash<std::string>{}(param.tcp.socket_address));
        }
        return seed;
    }

    bool ConfigWatcher::ProtocolParamEqual::operator()(const ProtocolParam &lhs,
                                                       const ProtocolParam &rhs) const {
        // 仅比较关键字段，确保连接级别的唯一性。
        if (lhs.type != rhs.type) {
            return false;
        }
        if (lhs.type == modbus::ProtocolType::RTU) {
            return lhs.rtu.path == rhs.rtu.path && lhs.rtu.baudrate == rhs.rtu.baudrate &&
                   lhs.rtu.databits == rhs.rtu.databits && lhs.rtu.stopbits == rhs.rtu.stopbits &&
                   lhs.rtu.parity == rhs.rtu.parity;
        }
        if (lhs.type == modbus::ProtocolType::TCP) {
            return lhs.tcp.socket_address == rhs.tcp.socket_address;
        }
        return false;
    }

    ConfigWatcher::ConfigWatcher(FetchFn fetch_fn,
                                 ClassifyFn classify_fn,
                                 ConfigSink config_sink,
                                 std::chrono::milliseconds retry_interval,
                                 std::shared_ptr<ConfigChangeChannel> channel)
        : fetch_fn_(std::move(fetch_fn)),
          classify_fn_(std::move(classify_fn)),
          config_sink_(std::move(config_sink)),
          retry_interval_(retry_interval),
          channel_(std::move(channel)) {
    }

    bool ConfigWatcher::DoFetchAndUpdate(FetchMode mode, std::string *error) {
        while (true) {
            // 1) 拉取原始配置
            nlohmann::json raw;
            std::string fetch_error;
            if (!FetchConfig(&raw, &fetch_error)) {
                if (error) {
                    *error = fetch_error;
                }
                std::this_thread::sleep_for(retry_interval_);
                continue;
            }

            // 2) 哈希去重：与上一次相同则直接返回。
            const std::size_t current_hash = CalculateHash(raw);
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                if (last_config_hash_.has_value() && last_config_hash_.value() == current_hash) {
                    return true;
                }
            }

            // 3) 解析配置为点位集合
            GlobalConfig new_config;
            std::string classify_error;
            if (!ClassifyConfig(raw, &new_config, &classify_error)) {
                if (error) {
                    *error = classify_error;
                }
                std::this_thread::sleep_for(retry_interval_);
                continue;
            }

            // 4) Init 模式若配置为空则继续重试。
            if (new_config.rtu_points.empty() && new_config.tcp_points.empty()) {
                if (mode == FetchMode::Init) {
                    std::this_thread::sleep_for(retry_interval_);
                    continue;
                }
            }

            // 5) 比较差异并发送通知。
            auto changes = CompareAndUpdate(new_config, mode);
            if (!Notify(changes, error)) {
                return false;
            }

            // 6) 通知成功后更新全局配置存储。
            if (config_sink_) {
                config_sink_(new_config);
            }

            // 7) 记录新哈希，结束本次流程。
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                last_config_hash_ = current_hash;
            }

            return true;
        }
    }

    bool ConfigWatcher::FetchConfig(nlohmann::json *out, std::string *error) {
        // 由外部提供拉取函数。
        if (!fetch_fn_) {
            if (error) {
                *error = "fetch function is not set";
            }
            return false;
        }
        return fetch_fn_(out, error);
    }

    bool ConfigWatcher::ClassifyConfig(const nlohmann::json &raw,
                                       GlobalConfig *out,
                                       std::string *error) {
        // 由外部提供解析函数。
        if (!classify_fn_) {
            if (error) {
                *error = "classify function is not set";
            }
            return false;
        }
        return classify_fn_(raw, out, error);
    }

    ConfigChange ConfigWatcher::CompareAndUpdate(const GlobalConfig &new_config, FetchMode mode) {
        // 从点位列表中提取连接级别的协议参数集合。
        ProtocolParamSet new_params;
        auto rtu_params = ExtractProtocolParams(new_config.rtu_points);
        auto tcp_params = ExtractProtocolParams(new_config.tcp_points);
        new_params.insert(rtu_params.begin(), rtu_params.end());
        new_params.insert(tcp_params.begin(), tcp_params.end());

        ConfigChange changes;
        std::lock_guard<std::mutex> lock(state_mutex_);

        // Init 模式：所有参数视为新增。
        if (mode == FetchMode::Init) {
            for (const auto &param: new_params) {
                changes.emplace_back(param, ChangeType::Added);
            }
            last_protocol_params_ = std::move(new_params);
            return changes;
        }

        // Update 模式：新参数 -> Added。
        for (const auto &param: new_params) {
            if (last_protocol_params_.find(param) == last_protocol_params_.end()) {
                changes.emplace_back(param, ChangeType::Added);
            }
        }

        // Update 模式：缺失参数 -> Removed。
        for (const auto &param: last_protocol_params_) {
            if (new_params.find(param) == new_params.end()) {
                changes.emplace_back(param, ChangeType::Removed);
            }
        }

        last_protocol_params_ = std::move(new_params);
        return changes;
    }

    bool ConfigWatcher::Notify(const ConfigChange &changes, std::string *error) {
        // 无变化则不发送。
        if (changes.empty()) {
            return true;
        }
        if (!channel_ || !channel_->Send(changes)) {
            if (error) {
                *error = "failed to send config changes";
            }
            return false;
        }
        return true;
    }

    ConfigWatcher::ProtocolParamSet ConfigWatcher::ExtractProtocolParams(
        const std::vector<modbus::Point> &points) {
        // 依据点位连接配置提取连接级别的参数。
        ProtocolParamSet params;
        for (const auto &point: points) {
            if (point.connection_config.IsRtu()) {
                params.insert(ProtocolParam::Rtu(point.connection_config.AsRtu()));
            } else if (point.connection_config.IsTcp()) {
                params.insert(ProtocolParam::Tcp(point.connection_config.AsTcp()));
            }
        }
        return params;
    }

    std::size_t ConfigWatcher::CalculateHash(const nlohmann::json &data) {
        // 使用 JSON 序列化字符串进行快速哈希。
        std::hash<std::string> hasher;
        return hasher(data.dump());
    }
} // namespace ems::launch