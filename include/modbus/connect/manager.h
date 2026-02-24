#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>
#include <modbus/modbus.h>


namespace modbus::connect {
    enum class State { Connected, Disconnected, Reconnecting };

    /// 标识一个已连接的 Modbus 端点（RTU 路径或 TCP 端点）。
    struct ClientKey {
        std::string path;

        explicit ClientKey(std::string value = {}) : path(std::move(value)) {
        }

        bool operator==(const ClientKey &other) const { return path == other.path; }
    };

    struct ClientKeyHash {
        std::size_t operator()(const ClientKey &key) const {
            return std::hash<std::string>{}(key.path);
        }
    };

    /// 封装 libmodbus 句柄，析构时确保关闭并释放资源。
    class Context {
    public:
        // 构造函数：可传入标识与已有句柄，拷贝构造函数一般都默认加上 explicit
        explicit Context(std::string id = {}, modbus_t *handle = nullptr);

        ~Context();

        Context(const Context &) = delete;

        Context &operator=(const Context &) = delete;

        modbus_t *handle() const { return handle_; }
        // 设置或替换底层句柄（慎用）。
        void SetHandle(modbus_t *handle) { handle_ = handle; }

        // 断开连接并释放资源，返回是否成功。
        bool Disconnect(const std::string *error);

    private:
        std::string identifier_;
        modbus_t *handle_ = nullptr;
    };

    /// 保存 libmodbus 上下文与并发同步对象。
    struct ClientContext {
        std::shared_ptr<Context> context;
        std::shared_ptr<std::mutex> context_mutex;
        std::shared_ptr<std::atomic<State> > state;

        // 设置当前从站地址。
        bool SetSlave(std::uint8_t slave) const;

        ClientContext();

        explicit ClientContext(std::shared_ptr<Context> ctx,
                               State initial_state = State::Connected);
    };

    /// 表示一次成功连接的结果。
    struct ConnectOutcome {
        ClientKey key;
        ClientContext context;
    };

    // 连接函数：成功返回 ConnectOutcome，失败返回空并填充错误信息。
    using ConnectFn = std::function<std::optional<ConnectOutcome>(std::string * error)>;
    // 停止检查函数：返回 true 表示应停止重试。
    using StopChecker = std::function<bool()>;

    class ConnectionManager {
    public:
        ConnectionManager();

        /// 添加客户端上下文，若 key 已存在则替换。
        void Add(std::vector<std::pair<ClientKey, ClientContext> > clients);

        /// 获取指定 key 的客户端上下文（不存在返回空）。
        std::shared_ptr<ClientContext> Get(const ClientKey &key) const;

        /// 更新客户端连接状态。
        bool UpdateState(const ClientKey &key, State new_state);

        /// 获取客户端连接状态（不存在返回空）。
        std::optional<State> GetState(const ClientKey &key) const;

        /// 清理指定 key（或全部）的客户端，并关闭其连接。
        void Clear(const std::vector<ClientKey> *keys);

        /// 判断是否为空。
        bool IsEmpty() const;

    private:
        mutable std::shared_mutex mutex_;
        std::unordered_map<ClientKey, std::shared_ptr<ClientContext>, ClientKeyHash> clients_;
    };

    // 持续重试连接直到成功或收到停止信号。
    bool EstablishConnectionWithRetry(std::string_view identifier,
                                      const ConnectFn &connect_fn,
                                      ConnectionManager *manager,
                                      const StopChecker &should_stop,
                                      std::string *error);

    // 发生传输错误后，先清理旧连接再重连。
    bool ReconnectOnTransportError(std::string_view identifier,
                                   const ConnectFn &connect_fn,
                                   const ClientKey &client_key,
                                   ConnectionManager *manager,
                                   const StopChecker &should_stop,
                                   std::string *error);
} // namespace modbus::connect