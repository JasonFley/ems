#include "logging/logging.h"
#include "modbus/protocol/rtu_parser.h"

namespace modbus::protocol::rtu {
    std::optional<RtuGroupKey> RtuHandler::CreateGroupKey(const Point &point) {
        if (!point.connection_config.IsRtu()) {
            ems::Logger()->warn("modbus.protocol.rtu: not rtu config");
            return std::nullopt;
        }
        const auto &rtu = point.connection_config.AsRtu();
        // 以路径、地址、周期、功能码构造分组键。
        RtuGroupKey key;
        key.path = rtu.path;
        key.address = point.address;
        key.polling_interval = point.polling_interval;
        key.function_code = point.function_code;
        return key;
    }

    RtuHandler::DeviceQueue RtuHandler::BuildDeviceQueue(
        std::vector<ModbusRequest> requests) {
        // 复用通用队列排序逻辑。
        return protocol::BuildDeviceQueue(std::move(requests));
    }

    const std::string &RtuHandler::Path(const RtuGroupKey &key) {
        return key.path;
    }

    std::uint8_t RtuHandler::Address(const RtuGroupKey &key) {
        return key.address;
    }

    std::uint8_t RtuHandler::FunctionCode(const RtuGroupKey &key) {
        return key.function_code;
    }

    std::uint32_t RtuHandler::PollingInterval(const RtuGroupKey &key) {
        return key.polling_interval;
    }

    RtuHandler::QueueType RtuHandler::GenerateQueue(
        const std::string_view identifier,
        const std::vector<Point> &points) {
        // 根据设备标识与点位列表生成 RTU 请求队列。
        return GenerateRequest(identifier, points, kProtocol);
    }
} // namespace modbus::protocol::rtu
