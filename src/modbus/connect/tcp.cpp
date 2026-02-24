#include "logging/logging.h"
#include "modbus/connect/tcp.h"

#include <cerrno>

#include <modbus/modbus.h>

namespace modbus::connect::tcp {
    ConnectionManager &Manager() {
        // TCP 连接管理器单例。
        static ConnectionManager manager;
        return manager;
    }

    namespace {
        // 将 host:port 或 [ipv6]:port 拆解成 host 和 port。
        bool ParseSocketAddress(std::string_view socket_address,
                                std::string *host,
                                int *port,
                                std::string *error) {
            if (!host || !port) {
                if (error) {
                    *error = "output pointer is null";
                }
                return false;
            }
            if (socket_address.empty()) {
                if (error) {
                    *error = "socket address is empty";
                }
                return false;
            }

            std::string_view host_view;
            std::string_view port_view;
            if (socket_address.front() == '[') {
                auto end = socket_address.find(']');
                if (end == std::string_view::npos || end + 1 >= socket_address.size() ||
                    socket_address[end + 1] != ':') {
                    if (error) {
                        *error = "socket address format is invalid";
                    }
                    return false;
                }
                host_view = socket_address.substr(1, end - 1);
                port_view = socket_address.substr(end + 2);
            } else {
                auto pos = socket_address.rfind(':');
                if (pos == std::string_view::npos || pos == 0 || pos + 1 >= socket_address.size()) {
                    if (error) {
                        *error = "socket address format is invalid";
                    }
                    return false;
                }
                host_view = socket_address.substr(0, pos);
                port_view = socket_address.substr(pos + 1);
            }

            if (host_view.empty() || port_view.empty()) {
                if (error) {
                    *error = "socket address format is invalid";
                }
                return false;
            }

            int parsed_port = 0;
            try {
                size_t idx = 0;
                parsed_port = std::stoi(std::string(port_view), &idx);
                if (idx != port_view.size()) {
                    if (error) {
                        *error = "socket address port is invalid";
                    }
                    return false;
                }
            } catch (...) {
                if (error) {
                    *error = "socket address port is invalid";
                }
                return false;
            }

            if (parsed_port <= 0 || parsed_port > 65535) {
                if (error) {
                    *error = "socket address port out of range";
                }
                return false;
            }

            *host = std::string(host_view);
            *port = parsed_port;
            return true;
        }
    } // namespace

    // 使用 libmodbus 按 socket_address 建立 TCP 连接。
    std::optional<ConnectOutcome> TcpConnector::Connect(const TcpParam &param,
                                                        std::string *error) const {
        std::string host;
        int port = 0;
        std::string parse_error;
        if (!ParseSocketAddress(param.socket_address, &host, &port, &parse_error)) {
            if (error) {
                *error = parse_error;
            }
            ems::Logger()->error("modbus.connect.tcp: invalid socket address");
            return std::nullopt;
        }

        modbus_t *raw = modbus_new_tcp(host.c_str(), port);
        if (!raw) {
            if (error) {
                *error = "modbus_new_tcp failed";
            }
            ems::Logger()->error("modbus.connect.tcp: modbus_new_tcp failed");
            return std::nullopt;
        }

        if (modbus_connect(raw) == -1) {
            if (error) {
                *error = modbus_strerror(errno);
            }
            ems::Logger()->error("modbus.connect.tcp: connect failed");
            modbus_free(raw);
            return std::nullopt;
        }

        // 创建受管上下文，交由 ConnectionManager 维护。
        auto ctx = std::make_shared<Context>(param.socket_address, raw);
        ClientContext client_ctx(std::move(ctx), State::Connected);
        ConnectOutcome outcome{ClientKey(param.socket_address), std::move(client_ctx)};
        return outcome;
    }
} // namespace modbus::connect::tcp
