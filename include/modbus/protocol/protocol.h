#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "modbus/point/point.h"

namespace modbus::protocol {
    // 单次 Modbus 请求的描述，包含读写范围与关联点位。
    struct ModbusRequest {
        std::string path; // 连接路径（串口路径或 TCP host:port）。
        std::uint8_t address = 0; // 从站地址。
        std::uint8_t function_code = 0; // 功能码。
        std::uint16_t register_address = 0; // 起始寄存器地址。
        std::uint16_t quantity = 0; // 寄存器数量。
        std::uint32_t polling_interval = 0; // 轮询周期（毫秒）。
        std::vector<Point> points; // 本次请求覆盖的点位列表。
        std::optional<double> write_value; // 写入值（仅写请求使用）。
        std::optional<std::string> cmd; // 控制命令字符串（用于优先级排序）。
    };

    // 设备请求队列，按执行优先级排列。
    using RequestQueue = std::deque<ModbusRequest>;

    // 对设备级请求进行排序与整理，形成统一队列。
    [[nodiscard]] RequestQueue BuildDeviceQueue(std::vector<ModbusRequest> requests);

    // 根据点位列表生成某个设备的请求队列（按协议过滤与分组）。
    [[nodiscard]] RequestQueue GenerateRequest(
        std::string_view identifier,
        const std::vector<Point> &points,
        ProtocolType protocol_type);
} // namespace modbus::protocol