#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "modbus/point/point.h"
#include "modbus/protocol/protocol.h"

namespace modbus::protocol::rtu {
    // RTU 请求分组键：用于将点位合并为同一请求。
    struct RtuGroupKey {
        std::string path; // 串口路径。
        std::uint8_t address = 0; // 从站地址。
        std::uint32_t polling_interval = 0; // 轮询周期。
        std::uint8_t function_code = 0; // 功能码。

        bool operator==(const RtuGroupKey &other) const {
            return path == other.path && address == other.address &&
                   polling_interval == other.polling_interval &&
                   function_code == other.function_code;
        }
    };

    // RTU 请求处理器：提供分组与队列生成逻辑。
    struct RtuHandler {
        static constexpr ProtocolType kProtocol = ProtocolType::RTU;
        using DeviceQueue = std::deque<ModbusRequest>;
        using QueueType = std::deque<ModbusRequest>;

        // 根据点位生成分组键，非 RTU 点位返回空。
        static std::optional<RtuGroupKey> CreateGroupKey(const Point &point);

        // 构建设备级请求队列（排序与优先级处理）。
        static DeviceQueue BuildDeviceQueue(std::vector<ModbusRequest> requests);

        // 访问分组键中的各字段。
        static const std::string &Path(const RtuGroupKey &key);

        static std::uint8_t Address(const RtuGroupKey &key);

        static std::uint8_t FunctionCode(const RtuGroupKey &key);

        static std::uint32_t PollingInterval(const RtuGroupKey &key);

        // 生成某个设备的 RTU 请求队列。
        static QueueType GenerateQueue(std::string_view identifier,
                                       const std::vector<Point> &points);
    };
} // namespace modbus::protocol::rtu