#pragma once

#include <atomic>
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

namespace modbus::channel {
    // 连接状态枚举
    enum class State { Connected, Disconnected, Reconnecting };

    /// 标识一个已连接的 Modbus 端点（RTU 路径或 TCP 端点）。
    struct ClientKey {

        std::string path;
        // exlict 关键字的作用：
        // 没有 explict 的时候，当构造函数只有一个参数（或多个参数但有默认值）时，编译器会自动调用它进行隐式类型转换。
        // 建议所有单参数的构造函数都默认加上 explict,这样可以避免隐式类型转换
        // 用法： 构造函数，类型转换符，拷贝构造函数
        // 类型转换运算符和构造函数一样，都属于类的成员函数，用于将类的对象作为另外一种类型使用
        explicit ClientKey(std::string value = {}) : path(std::move(value)) {
        }
        // 运算符重载有两种重载方式
        //   成员函数
        //   普通全局函数
        // 当前为成员函数用以对比 两个 ClientKey
        // 这里的const 是承诺修饰this 指针，也就是CLientKey，承诺不修改他的值
        bool operator==(const ClientKey &other) const { return path == other.path; }
    };

    struct ClientKeyHash {
        std::size_t operator()(const ClientKey &key) const {
            return std::hash<std::string>{}(key.path);
        }
    };

    /// 封装 libmodbus 句柄，析构时确保关闭并释放资源。
    /// /// @class Context
    /// @brief 管理单个 Modbus 设备连接上下文的智能包装器
    ///
    /// 采用 RAII 模式：构造时获取资源，析构时自动释放。
    /// 禁止拷贝（独占资源），支持显式设置底层句柄（高级用法）。
    ///
    /// @note 本类不拥有底层句柄的创建逻辑，句柄应由外部创建后传入，
    ///       或由派生类/工厂函数负责创建。
    class Context {
    public:
        // 构造函数：可传入标识与已有句柄，拷贝构造函数一般都默认加上 explicit
        /// @brief 构造函数：初始化上下文标识与可选的已有句柄
        ///
        /// @param id 设备标识符，用于日志和调试（可选，默认为空）
        /// @param handle 已有的 modbus_t* 句柄（可选，默认为 nullptr）
        ///               如果传入非空句柄，本类将接管其生命周期管理
        ///
        /// @note
        /// - 使用 explicit 防止隐式转换（如 Context ctx = "id";）
        /// - 如果传入 handle，请确保它尚未被其他对象管理，避免重复释放
        /// - 本构造函数不自动调用 modbus_connect()，连接需显式调用
        ///
        /// @example
        /// ```cpp
        /// // 方式 1：仅创建标识，句柄后续设置
        /// Context ctx("device-001");
        ///
        /// // 方式 2：创建时传入已有句柄
        /// modbus_t* raw = modbus_new_tcp("192.168.1.10", 502);
        /// Context ctx("device-002", raw);
        /// ```
        explicit Context(std::string id = {}, modbus_t *handle = nullptr);

        /// @brief 析构函数：自动关闭连接并释放底层资源
        ///
        /// 如果 handle_ 非空，按顺序执行：
        /// 1. modbus_close()：关闭 socket/串口文件描述符
        /// 2. modbus_free()：释放 modbus_t 结构体内存
        ///
        /// @note
        /// - 声明为 noexcept，避免析构时抛出异常导致程序终止
        /// - 即使构造函数抛出异常，已初始化的成员也会被正确清理
        /// - 如果外部已手动调用 Disconnect()，此处会安全跳过（handle_ 为 nullptr）
        ~Context() noexcept;

        /// @brief 禁用拷贝构造：防止浅拷贝导致重复释放
        /// @note modbus_t* 是独占资源，拷贝会导致两个对象指向同一内存，析构时崩溃
        /// 声明为 =delete 是禁用拷贝构造，C++ 11 之后的写法
        Context(const Context &) = delete;

        /// @brief 禁用拷贝赋值：同上
        Context &operator=(const Context &) = delete;

        /// @brief 获取底层 libmodbus 句柄（只读访问）
        /// @return modbus_t* 原始句柄，如果未初始化则返回 nullptr
        ///
        /// @note
        /// - 返回裸指针是为了兼容 libmodbus 的 C 接口
        /// - 调用者不应手动调用 modbus_free() 或 modbus_close()，应由本类管理
        /// - 线程安全：返回的指针本身是 const，但底层句柄的读写操作需外部同步
        ///
        /// @example
        /// ```cpp
        /// Context ctx("device");
        /// if (auto* handle = ctx.handle()) {
        ///     modbus_set_slave(handle, 1);  // 调用底层 C API
        /// }
        /// ```
        [[nodiscard]] modbus_t *handle() const { return handle_; }

        /// @brief 设置或替换底层句柄（高级用法，慎用）
        /// @param handle 新的 modbus_t* 句柄，如果为 nullptr 则清空当前句柄
        ///
        /// @warning
        /// - 调用前请确保当前句柄已被正确清理（如已调用 Disconnect()）
        /// - 新句柄不应被其他对象管理，避免生命周期冲突
        /// - 本方法不自动调用 modbus_connect()，连接需显式调用
        ///
        /// @note 典型场景：热切换设备、重新绑定新连接、测试注入
        ///
        /// @example
        /// ```cpp
        /// Context ctx("device");
        ///
        /// // 首次绑定
        /// modbus_t* h1 = modbus_new_tcp("192.168.1.10", 502);
        /// ctx.SetHandle(h1);
        /// ctx.Connect();
        ///
        /// // 切换设备（先断开旧连接）
        /// ctx.Disconnect();
        /// modbus_t* h2 = modbus_new_tcp("192.168.1.11", 502);
        /// ctx.SetHandle(h2);  // ✅ 安全替换
        /// ```
        // 设置或替换底层句柄（慎用）。
        void SetHandle(modbus_t *handle) { handle_ = handle; }

        /// @brief 断开连接并释放资源（主动清理）
        /// @return bool 是否成功断开（如果句柄为空或已关闭，也返回 true）
        ///
        /// @note
        /// - 成功调用后，handle_ 会被置为 nullptr，对象可重新绑定新句柄
        /// - 如果连接已断开或句柄为空，本方法幂等返回 true
        /// - 错误信息格式："[identifier] modbus_close failed: xxx"
        ///
        /// @example
        /// ```cpp
        /// Context ctx("device");
        /// // ... 使用 ...
        ///
        /// std::string err;
        /// if (!ctx.Disconnect(&err)) {
        ///     LOG_ERROR << "Disconnect failed: " << err;
        /// }
        ///
        /// // 可重新连接
        /// ctx.SetHandle(modbus_new_tcp("10.0.0.1", 502));
        /// ctx.Connect();
        // 断开连接并释放资源，返回是否成功。
        void Disconnect() noexcept;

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
        [[nodiscard]] bool SetSlave(std::uint8_t slave) const;

        ClientContext();

        explicit ClientContext(std::shared_ptr<Context> ctx,
                               State initial_state = State::Connected);
    };

    /// 重连结果
    struct ConnectOutcome {
        ClientKey key;
        ClientContext context;
    };

    // 连接函数：成功返回 ConnectOutcome，失败返回空并填充错误信息。
    using ConnectFn = std::function<std::optional<ConnectOutcome>(std::string *error)>;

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
        void UpdateState(const ClientKey &key, State new_state) const;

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
}
