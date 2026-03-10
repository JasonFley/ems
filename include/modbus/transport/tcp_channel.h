#pragma once

#include <optional>
#include <string>

#include "modbus/transport/channel.h"
#include "modbus/point/point.h"

namespace modbus::connect::tcp {
    // TCP 连接参数别名。
    using TcpParam = TcpConnection;

    // TCP 连接管理器的单例入口。
    channel::ConnectionManager &Manager();

    class TcpConnector {
    public:
        // 使用 TCP 参数建立连接，成功返回连接结果。
        static std::optional<channel::ConnectOutcome> Connect(const TcpParam &param,
                                                              std::string *error);
    };
} // namespace modbus::connect::tcp