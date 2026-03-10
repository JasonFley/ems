#include "logging/logging.h"
#include "modbus/protocol/tcp_parser.h"

namespace modbus::protocol::tcp {
    std::optional<TcpGroupKey> TcpHandler::CreateGroupKey(const Point &point) {
        if (!point.connection_config.IsTcp()) {
            ems::Logger()->warn("modbus.protocol.tcp: not tcp config");
            return std::nullopt;
        }
        const auto &tcp = point.connection_config.AsTcp();
        // 以 socket 地址、地址、周期、功能码构造分组键。
        TcpGroupKey key;
        key.path = tcp.socket_address;
        key.address = point.address;
        key.polling_interval = point.polling_interval;
        key.function_code = point.function_code;
        return key;
    }

    TcpHandler::DeviceQueue TcpHandler::BuildDeviceQueue(
        std::vector<ModbusRequest> requests) {
        // 复用通用队列排序逻辑。
        return protocol::BuildDeviceQueue(std::move(requests));
    }

    const std::string &TcpHandler::Path(const TcpGroupKey &key) {
        return key.path;
    }

    std::uint8_t TcpHandler::Address(const TcpGroupKey &key) {
        return key.address;
    }

    std::uint8_t TcpHandler::FunctionCode(const TcpGroupKey &key) {
        return key.function_code;
    }

    std::uint32_t TcpHandler::PollingInterval(const TcpGroupKey &key) {
        return key.polling_interval;
    }

    TcpHandler::QueueType TcpHandler::GenerateQueue(
        const std::string_view identifier,
        const std::vector<Point> &points) {
        // 根据设备标识与点位列表生成 TCP 请求队列。
        return GenerateRequest(identifier, points, kProtocol);
    }
} // namespace modbus::protocol::tcp
