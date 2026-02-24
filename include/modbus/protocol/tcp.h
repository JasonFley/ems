#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "modbus/point/point.h"
#include "modbus/protocol/protocol.h"

namespace modbus::protocol::tcp {
    // TCP 请求分组键：用于将点位合并为同一请求。
    struct TcpGroupKey {
        std::string path; // socket 地址（host:port）。
        std::uint8_t address = 0; // 从站地址。
        std::uint32_t polling_interval = 0; // 轮询周期。
        std::uint8_t function_code = 0; // 功能码。

        bool operator==(const TcpGroupKey &other) const {
            return path == other.path && address == other.address &&
                   polling_interval == other.polling_interval &&
                   function_code == other.function_code;
        }
    };

    // TCP 请求处理器：提供分组与队列生成逻辑。
    struct TcpHandler {
        static constexpr modbus::ProtocolType kProtocol = modbus::ProtocolType::TCP;
        using DeviceQueue = std::deque<modbus::protocol::ModbusRequest>;
        using QueueType = std::deque<modbus::protocol::ModbusRequest>;

        // 根据点位生成分组键，非 TCP 点位返回空。
        static std::optional<TcpGroupKey> CreateGroupKey(const modbus::Point &point);

        // 构建设备级请求队列（排序与优先级处理）。
        static DeviceQueue BuildDeviceQueue(std::vector<modbus::protocol::ModbusRequest> requests);

        // 访问分组键中的各字段。
        static const std::string &Path(const TcpGroupKey &key);

        static std::uint8_t Address(const TcpGroupKey &key);

        static std::uint8_t FunctionCode(const TcpGroupKey &key);

        static std::uint32_t PollingInterval(const TcpGroupKey &key);

        // 生成某个设备的 TCP 请求队列。
        static QueueType GenerateQueue(std::string_view identifier,
                                       const std::vector<modbus::Point> &points);
    };
} // namespace modbus::protocol::tcp