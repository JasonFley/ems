#include "logging/logging.h"
#include "modbus/connect/manager.h"

#include <chrono>
#include <thread>

#include <modbus/modbus.h>

namespace modbus::connect {
    Context::Context(std::string id, modbus_t *handle)
        : identifier_(std::move(id)), handle_(handle) {
    }

    Context::~Context() {
        std::string error;
        // 析构时确保释放底层连接资源。
        Disconnect(&error);
    }

    bool Context::Disconnect(const std::string *error) {
        (void) error;
        if (!handle_) {
            return true;
        }
        // 关闭连接并释放 libmodbus 句柄。
        modbus_close(handle_);
        modbus_free(handle_);
        handle_ = nullptr;
        return true;
    }

    ClientContext::ClientContext()
        : context(std::make_shared<Context>()),
          context_mutex(std::make_shared<std::mutex>()),
          state(std::make_shared<std::atomic<State> >(State::Disconnected)) {
    }

    ClientContext::ClientContext(std::shared_ptr<Context> ctx,
                                 State initial_state)
        : context(std::move(ctx)),
          context_mutex(std::make_shared<std::mutex>()),
          state(std::make_shared<std::atomic<State> >(initial_state)) {
    }

    bool ClientContext::SetSlave(std::uint8_t slave) const {
        if (!context || !context->handle()) {
            return false;
        }
        // 设置当前从站地址，失败返回 false。
        return modbus_set_slave(context->handle(), slave) != -1;
    }

    ConnectionManager::ConnectionManager() = default;

    // 插入或替换客户端上下文。
    void ConnectionManager::Add(std::vector<std::pair<ClientKey, ClientContext> > clients) {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        for (auto &entry: clients) {
            const ClientKey &key = entry.first;
            auto ctx = std::make_shared < ClientContext > (std::move(entry.second));
            if (clients_.find(key) != clients_.end()) {
                ems::Logger()->info("modbus.connect: replacing client {}", key.path);
            }
            clients_[key] = std::move(ctx);
        }
    }

    // 获取指定客户端上下文，不存在返回空。
    std::shared_ptr<ClientContext> ConnectionManager::Get(const ClientKey &key) const {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        auto it = clients_.find(key);
        if (it == clients_.end()) {
            return nullptr;
        }
        return it->second;
    }

    // 更新客户端上下文中的状态标记。
    bool ConnectionManager::UpdateState(const ClientKey &key, State new_state) {
        auto ctx = Get(key);
        if (!ctx || !ctx->state) {
            return false;
        }
        ctx->state->store(new_state);
        return true;
    }

    // 获取客户端当前状态。
    std::optional<State> ConnectionManager::GetState(const ClientKey &key) const {
        auto ctx = Get(key);
        if (!ctx || !ctx->state) {
            return std::nullopt;
        }
        return ctx->state->load();
    }

    // 关闭并移除指定客户端（若未指定则移除全部）。
    void ConnectionManager::Clear(const std::vector<ClientKey> *keys) {
        std::vector<ClientKey> keys_to_remove;
        {
            std::shared_lock<std::shared_mutex> lock(mutex_);
            if (keys && !keys->empty()) {
                keys_to_remove = *keys;
            } else {
                keys_to_remove.reserve(clients_.size());
                for (const auto &entry: clients_) {
                    keys_to_remove.push_back(entry.first);
                }
            }
        }

        for (const auto &key: keys_to_remove) {
            std::shared_ptr < ClientContext > ctx;
            {
                std::unique_lock<std::shared_mutex> lock(mutex_);
                auto it = clients_.find(key);
                if (it == clients_.end()) {
                    continue;
                }
                ctx = std::move(it->second);
                clients_.erase(it);
            }

            if (!ctx) {
                continue;
            }
            // 进入互斥区，安全断开连接并释放资源。
            std::lock_guard<std::mutex> guard(*ctx->context_mutex);
            std::string error;
            if (!ctx->context || !ctx->context->Disconnect(&error)) {
                if (error.empty()) {
                    ems::Logger()->error("modbus.connect: disconnect failed for {}", key.path);
                } else {
                    ems::Logger()->error("modbus.connect: disconnect failed for {}: {}", key.path, error);
                }
            } else {
                ems::Logger()->info("modbus.connect: disconnected {}", key.path);
            }
        }
    }

    // 查询当前是否还有已注册的客户端。
    bool ConnectionManager::IsEmpty() const {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        return clients_.empty();
    }

    // 重试循环：持续调用 connect_fn 直到成功或收到停止信号。
    bool EstablishConnectionWithRetry(std::string_view identifier,
                                      const ConnectFn &connect_fn,
                                      ConnectionManager *manager,
                                      const StopChecker &should_stop,
                                      std::string *error) {
        if (!manager) {
            if (error) {
                *error = "connection manager is null";
            }
            return false;
        }
        if (!connect_fn) {
            if (error) {
                *error = "connect function is empty";
            }
            return false;
        }

        constexpr auto base_interval = std::chrono::seconds(2);
        constexpr auto max_interval = std::chrono::seconds(30);
        int retry_count = 0;

        while (true) {
            if (should_stop && should_stop()) {
                if (error) {
                    *error = "stop requested";
                }
                return false;
            }

            std::string connect_error;
            auto outcome = connect_fn(&connect_error);
            if (outcome) {
                manager->Add({{outcome->key, std::move(outcome->context)}});
                ems::Logger()->info("modbus.connect: connected {} after retries={}", identifier, retry_count);
                return true;
            }

            ++retry_count;
            if (connect_error.empty()) {
                ems::Logger()->warn("modbus.connect: connect failed {} attempt={}",
                                    identifier,
                                    retry_count);
            } else {
                ems::Logger()->warn("modbus.connect: connect failed {} attempt={} error={}",
                                    identifier,
                                    retry_count,
                                    connect_error);
            }

            auto wait_duration = base_interval * retry_count;
            if (wait_duration > max_interval) {
                wait_duration = max_interval;
            }

            if (retry_count % 10 == 1) {
                ems::Logger()->info("modbus.connect: retry in {}s for {}", wait_duration.count(), identifier);
            }

            // 以较小步长 sleep，便于及时响应停止信号。
            auto deadline = std::chrono::steady_clock::now() + wait_duration;
            while (std::chrono::steady_clock::now() < deadline) {
                if (should_stop && should_stop()) {
                    if (error) {
                        *error = "stop requested";
                    }
                    return false;
                }
                auto now = std::chrono::steady_clock::now();
                auto remaining = deadline - now;
                auto step = std::chrono::milliseconds(200);
                if (remaining < step) {
                    step = std::chrono::duration_cast<std::chrono::milliseconds>(remaining);
                }
                if (step.count() > 0) {
                    std::this_thread::sleep_for(step);
                }
            }
        }
    }

    // 清理旧连接后，重新尝试建立连接。
    bool ReconnectOnTransportError(std::string_view identifier,
                                   const ConnectFn &connect_fn,
                                   const ClientKey &client_key,
                                   ConnectionManager *manager,
                                   const StopChecker &should_stop,
                                   std::string *error) {
        if (!manager) {
            if (error) {
                *error = "connection manager is null";
            }
            return false;
        }

        ems::Logger()->info("modbus.connect: reconnect start {}", identifier);

        manager->UpdateState(client_key, State::Reconnecting);
        std::vector<ClientKey> keys{client_key};
        manager->Clear(&keys);

        if (!EstablishConnectionWithRetry(identifier, connect_fn, manager, should_stop, error)) {
            return false;
        }

        manager->UpdateState(client_key, State::Connected);
        ems::Logger()->info("modbus.connect: reconnect success {}", identifier);
        return true;
    }
} // namespace modbus::connect
