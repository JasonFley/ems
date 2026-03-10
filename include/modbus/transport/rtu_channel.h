#pragma once

#include <optional>
#include <string>

#include "modbus/transport/channel.h"
#include "modbus/point/point.h"

namespace modbus::connect::rtu {
    // RTU 连接参数别名。
    using RtuParam = RtuConnection;

    // RTU 连接管理器的单例入口。
    channel::ConnectionManager &Manager();

    class RtuConnector {
    public:
        // 使用 RTU 参数建立连接，成功返回连接结果。
        static std::optional<channel::ConnectOutcome> Connect(const RtuParam &param,
                                                              std::string *error);
    };
} // namespace modbus::connect::rtu