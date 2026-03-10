#include "logging/logging.h"
#include "modbus/transport/rtu_channel.h"
#include "modbus/transport/channel.h"

#include <cerrno>

#include <modbus/modbus.h>

namespace modbus::connect::rtu {
    ConnectionManager &Manager() {
        // RTU 连接管理器单例。
        static ConnectionManager manager;
        return manager;
    }

    namespace {
        // 将枚举校验位转换为 libmodbus 需要的字符。
        char ToParity(const SerialParity parity) {
            switch (parity) {
                case modbus::SerialParity::Odd:
                    return 'O';
                case modbus::SerialParity::Even:
                    return 'E';
                case modbus::SerialParity::None:
                default:
                    return 'N';
            }
        }

        // 将数据位枚举转换为数值。
        int ToDataBits(modbus::SerialDataBits data_bits) {
            switch (data_bits) {
                case modbus::SerialDataBits::Five:
                    return 5;
                case modbus::SerialDataBits::Six:
                    return 6;
                case modbus::SerialDataBits::Seven:
                    return 7;
                case modbus::SerialDataBits::Eight:
                default:
                    return 8;
            }
        }

        // 将停止位枚举转换为数值。
        int ToStopBits(modbus::SerialStopBits stop_bits) {
            switch (stop_bits) {
                case modbus::SerialStopBits::Two:
                    return 2;
                case modbus::SerialStopBits::One:
                default:
                    return 1;
            }
        }
    } // namespace

    // 使用 libmodbus 建立 RTU 连接并返回受管上下文。
    std::optional<ConnectOutcome> RtuConnector::Connect(const RtuParam &param,
                                                        std::string *error) {
        if (param.path.empty()) {
            if (error) {
                *error = "rtu path is empty";
            }
            ems::Logger()->error("modbus.connect.rtu: empty path");
            return std::nullopt;
        }

        const char parity = ToParity(param.parity);
        const int data_bits = ToDataBits(param.databits);
        const int stop_bits = ToStopBits(param.stopbits);

        // 创建 RTU 连接并按参数配置串口。
        modbus_t *raw = modbus_new_rtu(param.path.c_str(),
                                       static_cast<int>(param.baudrate),
                                       parity,
                                       data_bits,
                                       stop_bits);
        if (!raw) {
            if (error) {
                *error = "modbus_new_rtu failed";
            }
            ems::Logger()->error("modbus.connect.rtu: modbus_new_rtu failed");
            return std::nullopt;
        }

        if (modbus_set_slave(raw, 1) == -1) {
            if (error) {
                *error = modbus_strerror(errno);
            }
            ems::Logger()->error("modbus.connect.rtu: set slave failed");
            modbus_free(raw);
            return std::nullopt;
        }

        if (modbus_connect(raw) == -1) {
            if (error) {
                *error = modbus_strerror(errno);
            }
            ems::Logger()->error("modbus.connect.rtu: connect failed");
            modbus_free(raw);
            return std::nullopt;
        }

        // 创建受管上下文，交由 ConnectionManager 维护。
        auto ctx = std::make_shared<Context>(param.path, raw);
        ClientContext client_ctx(std::move(ctx), State::Connected);
        ConnectOutcome outcome{ClientKey(param.path), std::move(client_ctx)};
        return outcome;
    }
} // namespace modbus::connect::rtu
