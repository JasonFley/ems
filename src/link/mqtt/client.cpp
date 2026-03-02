#include "logging/logging.h"

#include <mqtt/async_client.h>

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

namespace ems::link::mqtt {
    namespace {
        void SetError(std::string *error, const std::string &message) {
            if (error) {
                *error = message;
            }
        }
    } // namespace

    struct ClientConfig {
        std::string server_uri;
        std::string client_id;
        std::string username;
        std::string password;
        int keep_alive_interval = 20;
        int qos = 1;
        bool clean_session = true;
        bool automatic_reconnect = true;
    };

    struct PublishOptions {
        int qos = 1;
        bool retained = false;
        std::chrono::milliseconds timeout{5000};
    };

    struct Message {
        std::string topic;
        std::string payload;
        int qos = 0;
        bool retained = false;
    };

    class Client {
    public:
        using MessageHandler = std::function<void(const Message &)>;
        using ConnectionHandler = std::function<void(bool)>;

        explicit Client(ClientConfig config)
                : config_(std::move(config)),
                  client_(config_.server_uri, config_.client_id),
                  callback_(this) {
            client_.set_callback(callback_);
        }

        ~Client() { Disconnect(); }

        bool Connect(std::string *error = nullptr) {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (client_.is_connected()) {
                return true;
            }
            if (config_.server_uri.empty()) {
                SetError(error, "server_uri is empty");
                return false;
            }
            mqtt::connect_options options;
            options.set_clean_session(config_.clean_session);
            options.set_keep_alive_interval(config_.keep_alive_interval);
            if (!config_.username.empty()) {
                options.set_user_name(config_.username);
            }
            if (!config_.password.empty()) {
                options.set_password(config_.password);
            }
            if (config_.automatic_reconnect) {
                options.set_automatic_reconnect(true);
            }
            try {
                client_.connect(options)->wait();
                NotifyConnected(true);
                return true;
            } catch (const mqtt::exception &ex) {
                ems::Logger()->error("MQTT connect failed: {}", ex.what());
                SetError(error, ex.what());
                return false;
            }
        }

        void Disconnect() {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!client_.is_connected()) {
                return;
            }
            try {
                client_.disconnect()->wait();
            } catch (const mqtt::exception &ex) {
                ems::Logger()->warn("MQTT disconnect failed: {}", ex.what());
            }
            NotifyConnected(false);
        }

        bool Publish(const std::string &topic,
                     const std::string &payload,
                     PublishOptions options = {},
                     std::string *error = nullptr) {
            if (topic.empty()) {
                SetError(error, "topic is empty");
                return false;
            }
            if (!client_.is_connected()) {
                SetError(error, "client is not connected");
                return false;
            }
            try {
                auto token = client_.publish(topic, payload, options.qos, options.retained);
                if (options.timeout.count() > 0) {
                    token->wait_for(options.timeout);
                } else {
                    token->wait();
                }
                return true;
            } catch (const mqtt::exception &ex) {
                ems::Logger()->error("MQTT publish failed: {}", ex.what());
                SetError(error, ex.what());
                return false;
            }
        }

        bool Subscribe(const std::string &topic,
                       int qos,
                       std::string *error = nullptr) {
            if (topic.empty()) {
                SetError(error, "topic is empty");
                return false;
            }
            if (!client_.is_connected()) {
                SetError(error, "client is not connected");
                return false;
            }
            try {
                client_.subscribe(topic, qos)->wait();
                return true;
            } catch (const mqtt::exception &ex) {
                ems::Logger()->error("MQTT subscribe failed: {}", ex.what());
                SetError(error, ex.what());
                return false;
            }
        }

        bool Unsubscribe(const std::string &topic,
                         std::string *error = nullptr) {
            if (topic.empty()) {
                SetError(error, "topic is empty");
                return false;
            }
            if (!client_.is_connected()) {
                SetError(error, "client is not connected");
                return false;
            }
            try {
                client_.unsubscribe(topic)->wait();
                return true;
            } catch (const mqtt::exception &ex) {
                ems::Logger()->error("MQTT unsubscribe failed: {}", ex.what());
                SetError(error, ex.what());
                return false;
            }
        }

        void SetMessageHandler(MessageHandler handler) {
            std::lock_guard<std::mutex> lock(handler_mutex_);
            message_handler_ = std::move(handler);
        }

        void SetConnectionHandler(ConnectionHandler handler) {
            std::lock_guard<std::mutex> lock(handler_mutex_);
            connection_handler_ = std::move(handler);
        }

        bool IsConnected() const { return client_.is_connected(); }

    private:
        class Callback : public mqtt::callback {
        public:
            explicit Callback(Client *owner) : owner_(owner) {}

            void connection_lost(const std::string &cause) override {
                if (owner_) {
                    owner_->OnConnectionLost(cause);
                }
            }

            void message_arrived(mqtt::const_message_ptr msg) override {
                if (owner_) {
                    owner_->OnMessage(std::move(msg));
                }
            }

            void delivery_complete(mqtt::delivery_token_ptr token) override {
                if (owner_) {
                    owner_->OnDelivery(std::move(token));
                }
            }

        private:
            Client *owner_;
        };

        void OnConnectionLost(const std::string &cause) {
            ems::Logger()->warn("MQTT connection lost: {}", cause);
            NotifyConnected(false);
        }

        void OnMessage(const mqtt::const_message_ptr &msg) {
            MessageHandler handler;
            {
                std::lock_guard<std::mutex> lock(handler_mutex_);
                handler = message_handler_;
            }
            if (!handler || !msg) {
                return;
            }
            Message mapped;
            mapped.topic = msg->get_topic();
            mapped.payload = msg->to_string();
            mapped.qos = msg->get_qos();
            mapped.retained = msg->is_retained();
            handler(mapped);
        }

        void OnDelivery(const mqtt::delivery_token_ptr &token) {
            (void) token;
        }

        void NotifyConnected(bool connected) {
            ConnectionHandler handler;
            {
                std::lock_guard<std::mutex> lock(handler_mutex_);
                handler = connection_handler_;
            }
            if (handler) {
                handler(connected);
            }
        }

        ClientConfig config_;
        mqtt::async_client client_;
        Callback callback_;
        std::mutex state_mutex_;
        std::mutex handler_mutex_;
        MessageHandler message_handler_;
        ConnectionHandler connection_handler_;
    };
} // namespace ems::link::mqtt
