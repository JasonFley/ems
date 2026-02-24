#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace modbus {
    // 支持的协议类型，与数据库枚举值保持一致。
    enum class ProtocolType : std::uint8_t {
        RTU = 1, // 串口 RTU 模式
        TCP = 2, // 以太网 TCP 模式
        IEC104 = 3 // IEC 60870-5-104
    };

    // 将数据库中的整数值转换为协议类型。
    inline std::optional<ProtocolType> convert_from_db(std::int32_t value) {
        switch (value) {
            case 1:
                return ProtocolType::RTU;
            case 2:
                return ProtocolType::TCP;
            case 3:
                return ProtocolType::IEC104;
            default:
                return std::nullopt;
        }
    }

    // 串口数据位配置。
    enum class SerialDataBits : std::uint8_t {
        Five = 5,
        Six = 6,
        Seven = 7,
        Eight = 8
    };

    // 串口校验方式。
    enum class SerialParity : std::uint8_t {
        None = 0,
        Odd = 1,
        Even = 2
    };

    // 串口停止位配置。
    enum class SerialStopBits : std::uint8_t {
        One = 1,
        Two = 2
    };

    // 点位数据类型（用于决定寄存器数量与解析方式）。
    enum class DataType {
        BOOL, // 单 bit 或线圈
        U16, // 无符号 16 位
        I16, // 有符号 16 位
        U32, // 无符号 32 位
        I32, // 有符号 32 位
        F32, // 32 位浮点
        U64, // 无符号 64 位
        I64, // 有符号 64 位
        F64 // 64 位浮点
    };

    // 返回某个数据类型对应的 Modbus 寄存器数量。
    inline int RegisterCount(DataType type) {
        switch (type) {
            case DataType::BOOL:
            case DataType::U16:
            case DataType::I16:
                return 1;
            case DataType::U32:
            case DataType::I32:
            case DataType::F32:
                return 2;
            case DataType::U64:
            case DataType::I64:
            case DataType::F64:
                return 4;
        }
        return 1;
    }

    // 从字符串解析数据类型，成功返回 true 并写入 out。
    inline bool ParseDataType(const std::string &value, DataType *out) {
        if (!out) {
            return false;
        }
        if (value == "BOOL") {
            *out = DataType::BOOL;
        } else if (value == "U16") {
            *out = DataType::U16;
        } else if (value == "I16") {
            *out = DataType::I16;
        } else if (value == "U32") {
            *out = DataType::U32;
        } else if (value == "I32") {
            *out = DataType::I32;
        } else if (value == "F32") {
            *out = DataType::F32;
        } else if (value == "U64") {
            *out = DataType::U64;
        } else if (value == "I64") {
            *out = DataType::I64;
        } else if (value == "F64") {
            *out = DataType::F64;
        } else {
            return false;
        }
        return true;
    }

    // RTU 串口连接参数。
    struct RtuConnection {
        std::string path; // 串口路径，例如 COM1 或 /dev/ttyUSB0。
        std::uint32_t baudrate = 9600; // 波特率。
        SerialDataBits databits = SerialDataBits::Eight; // 数据位。
        SerialStopBits stopbits = SerialStopBits::One; // 停止位。
        SerialParity parity = SerialParity::None; // 校验位。
    };

    // TCP 连接参数。
    struct TcpConnection {
        std::string socket_address; // 形如 "host:port" 或 "[ipv6]:port"。
    };

    // 抽象的连接配置（RTU 或 TCP）。
    struct ConnectionConfig {
        std::variant<RtuConnection, TcpConnection> config;

        // 便捷构造器：生成 RTU 配置。
        static ConnectionConfig Rtu(const RtuConnection &rtu) { return {rtu}; }
        // 便捷构造器：生成 TCP 配置。
        static ConnectionConfig Tcp(const TcpConnection &tcp) { return {tcp}; }

        // 判断当前配置类型。
        bool IsRtu() const { return std::holds_alternative<RtuConnection>(config); }
        bool IsTcp() const { return std::holds_alternative<TcpConnection>(config); }

        // 获取当前配置（不做类型检查，需先 IsRtu/IsTcp）。
        const RtuConnection &AsRtu() const { return std::get<RtuConnection>(config); }
        const TcpConnection &AsTcp() const { return std::get<TcpConnection>(config); }
    };

    // 点位配置，用于构建 Modbus 请求与解析数据。
    struct Point {
        std::string id; // 点位唯一标识。
        ProtocolType protocol_type = ProtocolType::RTU; // 所属协议类型。
        ConnectionConfig connection_config; // 连接参数（RTU/TCP）。
        std::string sn; // 设备序列号。
        std::string product; // 产品型号或名称。
        std::uint32_t polling_interval = 0; // 轮询周期（毫秒）。
        std::uint8_t byte_order = 0; // 字节序配置（业务约定值）。
        std::string key; // 点位键名或字段名。
        std::string data_type; // 数据类型字符串（如 U16/I32）。
        std::string rule; // 解析或告警规则字符串。
        std::uint8_t function_code = 0; // Modbus 功能码。
        std::string unit; // 物理量单位。
        double coefficient = 1.0; // 系数（读取值 * coefficient）。
        std::uint16_t register_address = 0; // 寄存器地址起始。
        std::uint16_t bit_position = 0; // bit 起始位置（用于 BOOL/位域）。
        std::uint16_t bit_len = 0; // bit 长度（用于位域）。
        double offset = 0.0; // 偏移量（读取值 + offset）。
        std::uint8_t address = 0; // 从站地址。
    };
} // namespace modbus