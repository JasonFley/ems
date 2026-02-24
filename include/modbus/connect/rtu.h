#pragma once

#include <optional>
#include <string>

#include "modbus/connect/manager.h"
#include "modbus/point/point.h"

namespace modbus::connect::rtu {
    // RTU 连接参数别名。
    using RtuParam = modbus::RtuConnection;

    // RTU 连接管理器的单例入口。
    ConnectionManager &Manager();

    class RtuConnector {
    public:
        // 使用 RTU 参数建立连接，成功返回连接结果。
        std::optional<ConnectOutcome> Connect(const RtuParam &param,
                                              std::string *error) const;
    };
} // namespace modbus::connect::rtu