#pragma once

#include <optional>
#include <string>

#include "modbus/connect/manager.h"
#include "modbus/point/point.h"

namespace modbus::connect::tcp {
    // TCP 连接参数别名。
    using TcpParam = modbus::TcpConnection;

    // TCP 连接管理器的单例入口。
    ConnectionManager &Manager();

    class TcpConnector {
    public:
        // 使用 TCP 参数建立连接，成功返回连接结果。
        std::optional<ConnectOutcome> Connect(const TcpParam &param,
                                              std::string *error) const;
    };
} // namespace modbus::connect::tcp