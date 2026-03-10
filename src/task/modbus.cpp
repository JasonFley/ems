#include "task/modbus.h"

#include <condition_variable>
#include <iterator>

#include "logging/logging.h"
#include "modbus/transport/rtu_channel.h"
#include "modbus/transport/tcp_channel.h"

namespace ems::launch {
    namespace {
        // Modbus 采集超时参数（参考 Rust 版本配置）。
        constexpr auto kModbusRtuTimeout = std::chrono::milliseconds(300);
        constexpr auto kModbusTcpTimeout = std::chrono::milliseconds(1500);
        // Producer 生产频率，避免请求构建过密。
        constexpr auto kProducerInterval = std::chrono::milliseconds(100);

        template<typename T>
        class BlockingQueue {
        public:
            // 有界阻塞队列，capacity 用于背压控制。
            explicit BlockingQueue(std::size_t capacity) : capacity_(capacity) {
            }

            // 非阻塞入队，队列满则返回 false。
            bool TryPush(T value) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (closed_ || queue_.size() >= capacity_) {
                    return false;
                }
                queue_.push_back(std::move(value));
                cond_.notify_one();
                return true;
            }

            // 带超时的阻塞出队。
            bool Pop(T *out, std::chrono::milliseconds timeout) {
                if (!out) {
                    return false;
                }
                std::unique_lock<std::mutex> lock(mutex_);
                cond_.wait_for(lock, timeout, [this] { return closed_ || !queue_.empty(); });
                if (queue_.empty()) {
                    return false;
                }
                *out = std::move(queue_.front());
                queue_.pop_front();
                return true;
            }

            // 非阻塞出队。
            bool TryPop(T *out) {
                if (!out) {
                    return false;
                }
                std::lock_guard<std::mutex> lock(mutex_);
                if (queue_.empty()) {
                    return false;
                }
                *out = std::move(queue_.front());
                queue_.pop_front();
                return true;
            }

            // 关闭队列，唤醒等待线程。
            void Close() {
                std::lock_guard<std::mutex> lock(mutex_);
                closed_ = true;
                cond_.notify_all();
            }

            bool closed() const {
                std::lock_guard<std::mutex> lock(mutex_);
                return closed_;
            }

        private:
            std::size_t capacity_;
            std::deque<T> queue_;
            bool closed_ = false;
            mutable std::mutex mutex_;
            std::condition_variable cond_;
        };

        struct TaskContext {
            // 任务共享上下文，供 producer/consumer/connector 线程使用。
            std::shared_ptr<StopToken> stop;
            std::shared_ptr<StatusState> status;
            std::shared_ptr<BlockingQueue<std::deque<modbus::protocol::ModbusRequest> > > queue;
            ConfigStore *config_store = nullptr;
            DataHandlerContext *data_handler = nullptr;
            Collector collector;
            ProtocolParam param;
            std::string job_id;
            std::string identifier;
            modbus::ProtocolType protocol = modbus::ProtocolType::RTU;
            ConfigStore::ListenerId listener_id = 0;
        };

        // 建立初始连接，失败会在内部重试直到停止信号。
        bool EstablishConnection(const TaskContext &ctx, std::string *error) {
            if (ctx.protocol == modbus::ProtocolType::RTU) {
                modbus::connect::rtu::RtuConnector connector;
                auto connect_fn = [&connector, param = ctx.param](std::string *err) {
                    return connector.Connect(param.AsRtu(), err);
                };
                auto should_stop = [&ctx]() { return ctx.stop && ctx.stop->StopRequested(); };
                auto &manager = modbus::connect::rtu::Manager();
                return modbus::connect::EstablishConnectionWithRetry(
                    ctx.identifier, connect_fn, &manager, should_stop, error);
            }
            if (ctx.protocol == modbus::ProtocolType::TCP) {
                modbus::connect::tcp::TcpConnector connector;
                auto connect_fn = [&connector, param = ctx.param](std::string *err) {
                    return connector.Connect(param.AsTcp(), err);
                };
                auto should_stop = [&ctx]() { return ctx.stop && ctx.stop->StopRequested(); };
                auto &manager = modbus::connect::tcp::Manager();
                return modbus::connect::EstablishConnectionWithRetry(
                    ctx.identifier, connect_fn, &manager, should_stop, error);
            }
            if (error) {
                *error = "unsupported protocol";
            }
            return false;
        }

        // 传输层错误后的重连逻辑。
        bool ReconnectOnIoError(const TaskContext &ctx,
                                const modbus::connect::ClientKey &key,
                                std::string *error) {
            if (ctx.protocol == modbus::ProtocolType::RTU) {
                modbus::connect::rtu::RtuConnector connector;
                auto connect_fn = [&connector, param = ctx.param](std::string *err) {
                    return connector.Connect(param.AsRtu(), err);
                };
                auto should_stop = [&ctx]() { return ctx.stop && ctx.stop->StopRequested(); };
                auto &manager = modbus::connect::rtu::Manager();
                return modbus::connect::ReconnectOnTransportError(
                    ctx.identifier, connect_fn, key, &manager, should_stop, error);
            }
            if (ctx.protocol == modbus::ProtocolType::TCP) {
                modbus::connect::tcp::TcpConnector connector;
                auto connect_fn = [&connector, param = ctx.param](std::string *err) {
                    return connector.Connect(param.AsTcp(), err);
                };
                auto should_stop = [&ctx]() { return ctx.stop && ctx.stop->StopRequested(); };
                auto &manager = modbus::connect::tcp::Manager();
                return modbus::connect::ReconnectOnTransportError(
                    ctx.identifier, connect_fn, key, &manager, should_stop, error);
            }
            if (error) {
                *error = "unsupported protocol";
            }
            return false;
        }

        // 根据协议类型选择超时。
        std::chrono::milliseconds TimeoutFor(modbus::ProtocolType protocol) {
            return (protocol == modbus::ProtocolType::RTU) ? kModbusRtuTimeout : kModbusTcpTimeout;
        }
    } // namespace

    void StatusState::Set(TaskStatus new_status, std::string message) {
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = new_status;
        message_ = std::move(message);
    }

    TaskStatus StatusState::Get() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return status_;
    }

    std::string StatusState::Message() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return message_;
    }

    void StopToken::RequestStop() {
        stop_.store(true);
    }

    bool StopToken::StopRequested() const {
        return stop_.load();
    }

    ProtocolParam ProtocolParam::Rtu(modbus::RtuConnection rtu_param) {
        ProtocolParam param;
        param.type = modbus::ProtocolType::RTU;
        param.rtu = std::move(rtu_param);
        return param;
    }

    ProtocolParam ProtocolParam::Tcp(modbus::TcpConnection tcp_param) {
        ProtocolParam param;
        param.type = modbus::ProtocolType::TCP;
        param.tcp = std::move(tcp_param);
        return param;
    }

    std::string ProtocolParam::Identifier() const {
        if (type == modbus::ProtocolType::RTU) {
            return rtu.path;
        }
        if (type == modbus::ProtocolType::TCP) {
            return tcp.socket_address;
        }
        return {};
    }

    const modbus::RtuConnection &ProtocolParam::AsRtu() const {
        return rtu;
    }

    const modbus::TcpConnection &ProtocolParam::AsTcp() const {
        return tcp;
    }

    JobHandle::~JobHandle() {
        Stop();
    }

    void JobHandle::Stop() {
        if (stop_token) {
            stop_token->RequestStop();
        }
        if (producer.joinable()) {
            producer.join();
        }
        if (consumer.joinable()) {
            consumer.join();
        }
        if (connector.joinable()) {
            connector.join();
        }
    }

    JobHandle ModbusTaskSpawner::SpawnTask(
        const std::string &job_id,
        const ProtocolParam &param,
        DataHandlerContext *data_handler,
        ConfigStore *config_store,
        const CollectorBundle &collectors) const {
        JobHandle handle;
        handle.stop_token = std::make_shared<StopToken>();
        handle.status = std::make_shared<StatusState>();

        // 构建共享上下文，供三类线程协作。
        auto ctx = std::make_shared<TaskContext>();
        ctx->stop = handle.stop_token;
        ctx->status = handle.status;
        ctx->queue = std::make_shared<BlockingQueue<std::deque<modbus::protocol::ModbusRequest> > >(2);
        ctx->config_store = config_store;
        ctx->data_handler = data_handler;
        ctx->param = param;
        ctx->job_id = job_id;
        ctx->identifier = param.Identifier();
        ctx->protocol = param.type;
        ctx->collector = (param.type == modbus::ProtocolType::RTU) ? collectors.rtu : collectors.tcp;

        handle.status->Set(TaskStatus::Connecting);

        // 连接线程：后台建立初始连接，失败会按重试策略等待。
        handle.connector = std::thread([ctx] {
            std::string error;
            if (!EstablishConnection(*ctx, &error)) {
                ems::Logger()->error("[modbus.connect] initial connection failed: {}", error);
            } else {
                ems::Logger()->info("[modbus.connect] connected: {}", ctx->identifier);
            }
        });

        // Producer：周期性生成请求队列，同时支持配置热更新。
        handle.producer = std::thread([ctx] {
            if (!ctx->config_store) {
                ems::Logger()->error("[modbus.producer] missing config store");
                return;
            }

            // 监听配置变更：仅标记 dirty，在循环中重建请求模板。
            auto config_dirty = std::make_shared<std::atomic<bool> >(false);
            ctx->listener_id = ctx->config_store->RegisterListener(
                ctx->identifier, [config_dirty] { config_dirty->store(true); });

            auto points = ctx->config_store->GetPoints(ctx->protocol);
            auto request_template =
                    modbus::protocol::GenerateRequest(ctx->identifier, points, ctx->protocol);

            std::uint64_t drop_count = 0;
            while (!ctx->stop->StopRequested()) {
                // 配置变更时重新生成请求模板。
                if (config_dirty->exchange(false)) {
                    auto new_points = ctx->config_store->GetPoints(ctx->protocol);
                    request_template =
                            modbus::protocol::GenerateRequest(ctx->identifier, new_points, ctx->protocol);
                }

                std::this_thread::sleep_for(kProducerInterval);
                if (ctx->stop->StopRequested()) {
                    break;
                }

                // 尝试投递请求模板，队列满则记录丢弃次数。
                if (!ctx->queue->TryPush(request_template)) {
                    ++drop_count;
                    if (drop_count % 10 == 1) {
                        ems::Logger()->warn("[modbus.producer] queue full, dropping request template");
                    }
                }
            }

            // 停止时取消监听并关闭队列。
            ctx->config_store->UnregisterListener(ctx->identifier, ctx->listener_id);
            ctx->queue->Close();
        });

        // Consumer：拉取请求队列并执行采集，同时处理重连。
        handle.consumer = std::thread([ctx] {
            if (!ctx->collector) {
                ems::Logger()->error("[modbus.consumer] collector is not set");
                return;
            }

            ctx->status->Set(TaskStatus::Running);
            bool first_success = true;
            modbus::connect::ClientKey client_key{ctx->identifier};
            const auto timeout = TimeoutFor(ctx->protocol);

            while (!ctx->stop->StopRequested()) {
                std::deque<modbus::protocol::ModbusRequest> devices;
                if (!ctx->queue->Pop(&devices, std::chrono::milliseconds(200))) {
                    continue;
                }

                // 调用具体协议采集器。
                auto outcome = ctx->collector(ctx->identifier, std::move(devices), timeout);
                if (outcome.ok()) {
                        if (first_success) {
                            first_success = false;
                            ctx->status->Set(TaskStatus::Running);
                            ems::Logger()->info("[modbus.consumer] ready: {}", ctx->identifier);
                        }
                    if (ctx->data_handler) {
                        // 采集结果非阻塞提交到全局数据处理器。
                        if (!ctx->data_handler->TrySubmit(ctx->job_id, std::move(outcome))) {
                            ems::Logger()->warn("[modbus.consumer] data handler queue full");
                        }
                    }
                    continue;
                }

                // 传输层错误：触发重连。
                if (outcome.error && outcome.error->type == CollectErrorType::Io) {
                    ctx->status->Set(TaskStatus::Failed,
                                     "transport error, reconnecting: " + outcome.error->message);
                    std::string reconnect_error;
                    if (ReconnectOnIoError(*ctx, client_key, &reconnect_error)) {
                        ctx->status->Set(TaskStatus::Running);
                        ems::Logger()->info("[modbus.consumer] reconnected: {}", ctx->identifier);
                        continue;
                    }
                    ctx->status->Set(TaskStatus::Failed, reconnect_error);
                    ems::Logger()->error("[modbus.consumer] reconnect failed: {}", reconnect_error);
                    break;
                }

                // 业务错误：记录并继续采集。
                if (outcome.error && outcome.error->type == CollectErrorType::Business) {
                    ems::Logger()->warn("[modbus.consumer] business error: {}", outcome.error->message);
                    continue;
                }

                // 其他错误：记录日志。
                    if (outcome.error) {
                        ems::Logger()->error("[modbus.consumer] error: {}", outcome.error->message);
                    }
            }

            ctx->status->Set(TaskStatus::Stopping);
            std::vector<modbus::connect::ClientKey> keys{client_key};
            if (ctx->protocol == modbus::ProtocolType::RTU) {
                modbus::connect::rtu::Manager().Clear(&keys);
            } else if (ctx->protocol == modbus::ProtocolType::TCP) {
                modbus::connect::tcp::Manager().Clear(&keys);
            }
        });

        return handle;
    }

    TaskManager::TaskManager(ConfigStore *config_store, CollectorBundle collectors)
        : config_store_(config_store),
          collectors_(std::move(collectors)),
          data_handler_(std::make_unique<DataHandlerContext>()) {
    }

    void TaskManager::ReconcileJobs(
        const std::vector<std::pair<ProtocolParam, ChangeType> > &changes) {
        std::vector<ProtocolParam> to_add;
        std::vector<std::pair<std::string, ProtocolParam> > to_restart;
        std::vector<std::string> to_remove;

        for (const auto &entry: changes) {
            const auto &param = entry.first;
            const auto job_id = ExtractJobId(param);
            switch (entry.second) {
                case ChangeType::Added:
                    to_add.push_back(param);
                    break;
                case ChangeType::Modified:
                    to_restart.emplace_back(job_id, param);
                    break;
                case ChangeType::Removed:
                    to_remove.push_back(job_id);
                    break;
            }
        }

        for (const auto &job_id: to_remove) {
            StopJob(job_id);
        }

        for (const auto &item: to_restart) {
            StopJob(item.first);
            SpawnJob(item.second);
        }

        for (const auto &param: to_add) {
            SpawnJob(param);
        }
    }

    void TaskManager::ShutdownAll() {
        std::vector<std::string> job_ids;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto &entry: jobs_) {
                job_ids.push_back(entry.first);
            }
        }

        for (const auto &job_id: job_ids) {
            StopJob(job_id);
        }

        if (data_handler_) {
            data_handler_->Shutdown();
        }
    }

    DataHandlerContext &TaskManager::data_handler() {
        return *data_handler_;
    }

    void TaskManager::SpawnJob(const ProtocolParam &param) {
        if (!config_store_) {
            ems::Logger()->error("[task.manager] missing config store");
            return;
        }

        const auto job_id = ExtractJobId(param);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (jobs_.find(job_id) != jobs_.end()) {
                ems::Logger()->warn("[task.manager] job already exists: {}", job_id);
                return;
            }
        }

        // 目前仅实现 Modbus 任务启动器。
        ModbusTaskSpawner spawner;
        auto handle = spawner.SpawnTask(job_id, param, data_handler_.get(), config_store_, collectors_);

        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.emplace(job_id, std::move(handle));
    }

    void TaskManager::StopJob(const std::string &job_id) {
        std::unique_lock<std::mutex> lock(mutex_);
        auto it = jobs_.find(job_id);
        if (it == jobs_.end()) {
            ems::Logger()->warn("[task.manager] job not found: {}", job_id);
            return;
        }
        JobHandle handle = std::move(it->second);
        jobs_.erase(it);
        lock.unlock();
        handle.Stop();
    }

    std::string TaskManager::ExtractJobId(const ProtocolParam &param) const {
        return param.Identifier();
    }

    void ConfigStore::SetRtuPoints(std::vector<modbus::Point> points) {
        std::lock_guard<std::mutex> lock(mutex_);
        rtu_points_ = std::move(points);
    }

    void ConfigStore::SetTcpPoints(std::vector<modbus::Point> points) {
        std::lock_guard<std::mutex> lock(mutex_);
        tcp_points_ = std::move(points);
    }

    std::vector<modbus::Point> ConfigStore::GetPoints(modbus::ProtocolType type) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (type == modbus::ProtocolType::RTU) {
            return rtu_points_;
        }
        if (type == modbus::ProtocolType::TCP) {
            return tcp_points_;
        }
        return {};
    }

    ConfigStore::ListenerId ConfigStore::RegisterListener(const std::string &identifier,
                                                          Listener listener) {
        if (!listener) {
            return 0;
        }
        const auto id = next_listener_id_.fetch_add(1);
        std::lock_guard<std::mutex> lock(mutex_);
        listeners_[identifier][id] = std::move(listener);
        return id;
    }

    void ConfigStore::UnregisterListener(const std::string &identifier, ListenerId listener_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = listeners_.find(identifier);
        if (it == listeners_.end()) {
            return;
        }
        it->second.erase(listener_id);
        if (it->second.empty()) {
            listeners_.erase(it);
        }
    }

    void ConfigStore::NotifyChanged(const std::string &identifier) {
        std::unordered_map<ListenerId, Listener> callbacks;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = listeners_.find(identifier);
            if (it != listeners_.end()) {
                callbacks = it->second;
            }
        }
        for (auto &entry: callbacks) {
            if (entry.second) {
                entry.second();
            }
        }
    }

    struct DataHandlerContext::Impl {
        using Payload = std::pair<std::string, CollectOutcome>;

        // 启动后台线程处理批量数据。
        explicit Impl(std::size_t capacity)
            : queue(capacity), stop(false), worker(&Impl::Run, this) {
        }

        ~Impl() { Shutdown(); }

        // 非阻塞提交采集结果。
        bool TrySubmit(std::string job_id, CollectOutcome outcome) {
            return queue.TryPush(Payload{std::move(job_id), std::move(outcome)});
        }

        // 请求停止并等待线程退出。
        void Shutdown() {
            bool expected = false;
            if (stop.compare_exchange_strong(expected, true)) {
                queue.Close();
                if (worker.joinable()) {
                    worker.join();
                }
            }
        }

        // 批量处理主循环：合并多次采集结果并输出统计。
        void Run() {
            constexpr std::size_t kMinBatchCount = 2;
            constexpr std::size_t kMaxTryRecvCount = 10;

            std::uint64_t total_batches = 0;
            std::uint64_t total_data = 0;
            std::uint64_t single_batches = 0;
            std::uint64_t multi_batches = 0;

            while (!stop.load()) {
                Payload payload;
                if (!queue.Pop(&payload, std::chrono::milliseconds(200))) {
                    continue;
                }

                // 收集首个批次数据。
                std::vector<std::vector<TsData> > batch_buffer;
                if (payload.second.ok() && !payload.second.data.empty()) {
                    batch_buffer.push_back(std::move(payload.second.data));
                } else if (payload.second.error) {
                    ems::Logger()->warn("[data.handler] collect error: {}", payload.second.error->message);
                }

                // 非阻塞收集更多批次，避免过多等待。
                std::size_t try_count = 0;
                while (batch_buffer.size() < kMinBatchCount && try_count < kMaxTryRecvCount) {
                    Payload extra;
                    if (!queue.TryPop(&extra)) {
                        break;
                    }
                    if (extra.second.ok() && !extra.second.data.empty()) {
                        batch_buffer.push_back(std::move(extra.second.data));
                    } else if (extra.second.error) {
                        ems::Logger()->warn("[data.handler] collect error: {}", extra.second.error->message);
                    }
                    ++try_count;
                }

                if (batch_buffer.empty()) {
                    continue;
                }

                // 更新批量统计。
                if (batch_buffer.size() >= kMinBatchCount) {
                    ++multi_batches;
                } else {
                    ++single_batches;
                }

                std::vector<TsData> all_data;
                for (auto &batch: batch_buffer) {
                    all_data.insert(all_data.end(),
                                    std::make_move_iterator(batch.begin()),
                                    std::make_move_iterator(batch.end()));
                }

                total_data += all_data.size();
                ++total_batches;

                // 每 100 批打印一次统计数据。
                if (total_batches % 100 == 0) {
                    const double batch_rate =
                            (total_batches == 0) ? 0.0 : (static_cast<double>(multi_batches) / total_batches) * 100.0;
                    ems::Logger()->info("[data.handler] batches={} data={} batch_rate={} single={} multi={}",
                                        total_batches,
                                        total_data,
                                        batch_rate,
                                        single_batches,
                                        multi_batches);
                }

                // 实际下游分发逻辑在此处接入（目前仅输出大小）。
                ems::Logger()->info("[data.handler] dispatch batch size={}", all_data.size());
            }
        }

        BlockingQueue<Payload> queue;
        std::atomic<bool> stop;
        std::thread worker;
    };

    DataHandlerContext::DataHandlerContext(std::size_t capacity)
        : impl_(std::make_unique<Impl>(capacity)) {
    }

    DataHandlerContext::~DataHandlerContext() {
        Shutdown();
    }

    bool DataHandlerContext::TrySubmit(std::string job_id, CollectOutcome outcome) {
        if (!impl_) {
            return false;
        }
        return impl_->TrySubmit(std::move(job_id), std::move(outcome));
    }

    void DataHandlerContext::Shutdown() {
        if (impl_) {
            impl_->Shutdown();
        }
    }
} // namespace ems::launch
