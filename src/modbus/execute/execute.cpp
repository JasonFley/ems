#include "logging/logging.h"
#include "modbus/execute/execute.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>
#include <modbus/modbus.h>
#include "modbus/transport/rtu_channel.h"
#include "modbus/transport/tcp_channel.h"

// const 修饰入参表明 只读不做修改，防止误修改，避免不必要的拷贝

namespace modbus::execute {
    namespace {
        constexpr std::size_t kMaxRegistersForBits = 4;

        std::int64_t NowMs() {
            using namespace std::chrono;
            return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        }

        ExecuteOutcome MakeError(const ErrorType type, const std::string &message) {
            ExecuteOutcome outcome;
            outcome.error = ExecuteError{type, message};
            return outcome;
        }

        bool SetResponseTimeout(modbus_t *ctx, std::chrono::milliseconds timeout) {
            if (!ctx) {
                return false;
            }
            const auto total_ms = timeout.count();
            const int sec = static_cast<int>(total_ms / 1000);
            const int usec = static_cast<int>((total_ms % 1000) * 1000);
            return modbus_set_response_timeout(ctx, sec, usec) == 0;
        }

        enum class ByteOrder {
            BigEndian = 0,
            LittleEndian = 1,
            MixedABCD = 2,
            MixedCDAB = 3,
        };

        ByteOrder ByteOrderFromU8(std::uint8_t value) {
            switch (value) {
                case 1:
                    return ByteOrder::LittleEndian;
                case 2:
                    return ByteOrder::MixedABCD;
                case 3:
                    return ByteOrder::MixedCDAB;
                case 0:
                default:
                    return ByteOrder::BigEndian;
            }
        }

        std::uint16_t SwapRegisterBytes(const std::uint16_t reg) {
            return static_cast<std::uint16_t>(((reg & 0xFF) << 8) | ((reg >> 8) & 0xFF));
        }

        std::vector<std::uint16_t> ApplyByteOrderPattern(const std::uint16_t *registers,
                                                         const std::size_t count,
                                                         const ByteOrder order) {
            std::vector<std::uint16_t> result;
            result.reserve(count);
            switch (order) {
                case ByteOrder::BigEndian:
                    result.assign(registers, registers + count);
                    break;
                case ByteOrder::LittleEndian:
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto reg = registers[count - 1 - i];
                        result.push_back(SwapRegisterBytes(reg));
                    }
                    break;
                case ByteOrder::MixedABCD:
                    for (std::size_t i = 0; i < count; ++i) {
                        result.push_back(SwapRegisterBytes(registers[i]));
                    }
                    break;
                case ByteOrder::MixedCDAB:
                    for (std::size_t i = 0; i < count; i += 2) {
                        if (i + 1 < count) {
                            result.push_back(registers[i + 1]);
                            result.push_back(registers[i]);
                        } else {
                            result.push_back(registers[i]);
                        }
                    }
                    break;
            }
            return result;
        }

        std::uint32_t ApplyByteOrderU32(const std::uint16_t *registers, const std::uint8_t order) {
            const auto processed = ApplyByteOrderPattern(registers, 2, ByteOrderFromU8(order));
            return (static_cast<std::uint32_t>(processed[0]) << 16) |
                   static_cast<std::uint32_t>(processed[1]);
        }

        std::uint64_t ApplyByteOrderU64(const std::uint16_t *registers, const std::uint8_t order) {
            const auto processed = ApplyByteOrderPattern(registers, 4, ByteOrderFromU8(order));
            return (static_cast<std::uint64_t>(processed[0]) << 48) |
                   (static_cast<std::uint64_t>(processed[1]) << 32) |
                   (static_cast<std::uint64_t>(processed[2]) << 16) |
                   static_cast<std::uint64_t>(processed[3]);
        }

        std::uint64_t ExtractBitsFromRegisters(const std::uint16_t *registers,
                                               const std::size_t count,
                                               const std::uint16_t bit_position,
                                               const std::uint16_t bit_len) {
            if (bit_len == 0) {
                return 0;
            }
            std::uint64_t all_bits = 0;
            const std::size_t max_regs = std::min<std::size_t>(count, kMaxRegistersForBits);
            for (std::size_t i = 0; i < max_regs; ++i) {
                all_bits |= (static_cast<std::uint64_t>(registers[i]) << (i * 16));
            }
            if (bit_len >= 64) {
                return all_bits >> bit_position;
            }
            const std::uint64_t mask = (bit_len == 64)
                                           ? std::numeric_limits<std::uint64_t>::max()
                                           : ((1ULL << bit_len) - 1ULL);
            return (all_bits >> bit_position) & mask;
        }

        std::int64_t SignExtend(const std::uint64_t value, const std::uint8_t bit_len) {
            if (bit_len == 0 || bit_len >= 64) {
                return static_cast<std::int64_t>(value);
            }
            const std::uint8_t shift = static_cast<std::uint8_t>(64 - bit_len);
            return (static_cast<std::int64_t>(value << shift)) >> shift;
        }

        ExecuteOutcome ExecuteWithContext(modbus_t *ctx,
                                          const protocol::ModbusRequest &req,
                                          bool debug_flag) {
            (void) debug_flag;
            if (!ctx) {
                return MakeError(ErrorType::Business, "modbus context is null");
            }

            if (req.quantity == 0 && req.function_code <= 0x04) {
                return MakeError(ErrorType::Business, "request quantity is zero");
            }

            const std::int64_t timestamp_ms = NowMs();

            switch (req.function_code) {
                case 0x01: {
                    std::vector<std::uint8_t> data(req.quantity);
                    const int rc = modbus_read_bits(ctx, req.register_address, req.quantity, data.data());
                    if (rc == -1) {
                        return MakeError(ErrorType::Io, modbus_strerror(errno));
                    }
                    ExecuteOutcome outcome;
                    outcome.result.data = ParseCoilsData(data, req, timestamp_ms);
                    return outcome;
                }
                case 0x02: {
                    std::vector<std::uint8_t> data(req.quantity);
                    const int rc = modbus_read_input_bits(ctx, req.register_address, req.quantity, data.data());
                    if (rc == -1) {
                        return MakeError(ErrorType::Io, modbus_strerror(errno));
                    }
                    ExecuteOutcome outcome;
                    outcome.result.data = ParseCoilsData(data, req, timestamp_ms);
                    return outcome;
                }
                case 0x03: {
                    std::vector<std::uint16_t> data(req.quantity);
                    const int rc =
                            modbus_read_registers(ctx, req.register_address, req.quantity, data.data());
                    if (rc == -1) {
                        return MakeError(ErrorType::Io, modbus_strerror(errno));
                    }
                    ExecuteOutcome outcome;
                    outcome.result.data = ParseRegisterData(data, req, timestamp_ms);
                    return outcome;
                }
                case 0x04: {
                    std::vector<std::uint16_t> data(req.quantity);
                    const int rc =
                            modbus_read_input_registers(ctx, req.register_address, req.quantity, data.data());
                    if (rc == -1) {
                        return MakeError(ErrorType::Io, modbus_strerror(errno));
                    }
                    ExecuteOutcome outcome;
                    outcome.result.data = ParseRegisterData(data, req, timestamp_ms);
                    return outcome;
                }
                case 0x05: {
                    if (!req.write_value.has_value()) {
                        return MakeError(ErrorType::Business, "write value is missing");
                    }
                    const int value = req.write_value.value() != 0.0 ? 1 : 0;
                    if (modbus_write_bit(ctx, req.register_address, value) == -1) {
                        return MakeError(ErrorType::Io, modbus_strerror(errno));
                    }
                    return ExecuteOutcome{};
                }
                case 0x06: {
                    if (!req.write_value.has_value()) {
                        return MakeError(ErrorType::Business, "write value is missing");
                    }
                    const auto value = static_cast<std::uint16_t>(req.write_value.value());
                    if (modbus_write_register(ctx, req.register_address, value) == -1) {
                        return MakeError(ErrorType::Io, modbus_strerror(errno));
                    }
                    return ExecuteOutcome{};
                }
                case 0x0F:
                case 0x10:
                    return MakeError(ErrorType::Business,
                                     "multiple write is not supported without value array");
                default:
                    return MakeError(ErrorType::Business, "unsupported function code");
            }
        }

        ExecuteOutcome ExecuteByPath(const protocol::ModbusRequest &req,
                                     std::chrono::milliseconds timeout,
                                     bool debug_flag,
                                     connect::ConnectionManager &manager) {
            const connect::ClientKey key{req.path};
            auto client_ctx = manager.Get(key);
            if (!client_ctx) {
                return MakeError(ErrorType::Business, "client context not found");
            }
            if (!client_ctx->context || !client_ctx->context_mutex) {
                return MakeError(ErrorType::Business, "client context is invalid");
            }
            std::lock_guard<std::mutex> guard(*client_ctx->context_mutex);
            modbus_t *ctx = client_ctx->context->handle();
            if (!ctx) {
                return MakeError(ErrorType::Business, "modbus handle is null");
            }
            if (!client_ctx->SetSlave(req.address)) {
                return MakeError(ErrorType::Business, "set slave failed");
            }
            SetResponseTimeout(ctx, timeout);
            return ExecuteWithContext(ctx, req, debug_flag);
        }
    } // namespace

    bool ShouldCollect(const protocol::ModbusRequest &req,
                       const std::int64_t now_ms,
                       const CollectTimeState &state) {
        if (req.points.empty()) {
            return true;
        }
        const auto &point = req.points.front();
        if (point.polling_interval == 0) {
            return true;
        }
        const auto it = state.last_collect_ms.find(point.id);
        if (it == state.last_collect_ms.end()) {
            return true;
        }
        const auto last = it->second;
        if (now_ms >= last) {
            return (now_ms - last) >= static_cast<std::int64_t>(point.polling_interval);
        }
        return true;
    }

    void UpdateCollectTime(const protocol::ModbusRequest &req,
                           const std::int64_t now_ms,
                           CollectTimeState *state) {
        if (!state || req.points.empty()) {
            return;
        }
        const auto &point = req.points.front();
        state->last_collect_ms[point.id] = now_ms;
    }

    ExecuteOutcome ExecuteRtuRequest(const protocol::ModbusRequest &req,
                                     const std::chrono::milliseconds timeout,
                                     const bool debug_flag) {
        return ExecuteByPath(req, timeout, debug_flag, connect::rtu::Manager());
    }

    ExecuteOutcome ExecuteTcpRequest(const protocol::ModbusRequest &req,
                                     const std::chrono::milliseconds timeout,
                                     const bool debug_flag) {
        return ExecuteByPath(req, timeout, debug_flag, connect::tcp::Manager());
    }

    std::vector<TsData> ParseCoilsData(const std::vector<std::uint8_t> &data,
                                       const protocol::ModbusRequest &req,
                                       const std::int64_t timestamp_ms) {
        std::vector<TsData> result;
        result.reserve(req.points.size());
        for (const auto &point: req.points) {
            if (point.register_address < req.register_address) {
                continue;
            }
            const auto offset =
                    static_cast<std::size_t>(point.register_address - req.register_address);
            if (offset >= data.size()) {
                ems::Logger()->warn("coil parse out of range for point {}", point.id);
                continue;
            }
            TsData entry;
            entry.timestamp_ms = timestamp_ms;
            entry.sn = point.sn;
            entry.key = point.key;
            entry.value = data[offset] ? 1.0 : 0.0;
            result.push_back(std::move(entry));
        }
        return result;
    }

    std::vector<TsData> ParseRegisterData(const std::vector<std::uint16_t> &data,
                                          const protocol::ModbusRequest &req,
                                          std::int64_t timestamp_ms) {
        std::vector<TsData> result;
        result.reserve(req.points.size());

        for (const auto &point: req.points) {
            if (point.register_address < req.register_address) {
                continue;
            }
            const auto offset =
                    static_cast<std::size_t>(point.register_address - req.register_address);

            auto get_registers = [&](std::size_t count) -> const std::uint16_t * {
                if (offset + count <= data.size()) {
                    return &data[offset];
                }
                ems::Logger()->warn("register parse out of range for point {}", point.id);
                return nullptr;
            };

            DataType data_type;
            if (!ParseDataType(point.data_type, &data_type)) {
                ems::Logger()->warn("unsupported data type for point {}", point.id);
                continue;
            }

            std::optional<double> raw_value;
            switch (data_type) {
                case DataType::BOOL: {
                    const auto *regs = get_registers(1);
                    if (!regs) {
                        break;
                    }
                    const std::uint16_t bit_len = point.bit_len == 0 ? 1 : point.bit_len;
                    const auto bits = ExtractBitsFromRegisters(regs, 1, point.bit_position, bit_len);
                    raw_value = (bits > 0) ? 1.0 : 0.0;
                    break;
                }
                case DataType::U16: {
                    const auto *regs = get_registers(1);
                    if (!regs) {
                        break;
                    }
                    if (point.bit_position == 0 && point.bit_len == 0) {
                        raw_value = static_cast<double>(regs[0]);
                    } else {
                        const auto bits =
                                ExtractBitsFromRegisters(regs, 1, point.bit_position, point.bit_len);
                        raw_value = static_cast<double>(bits);
                    }
                    break;
                }
                case DataType::I16: {
                    const auto *regs = get_registers(1);
                    if (!regs) {
                        break;
                    }
                    if (point.bit_position == 0 && point.bit_len == 0) {
                        raw_value = static_cast<double>(static_cast<std::int16_t>(regs[0]));
                    } else {
                        const auto bits =
                                ExtractBitsFromRegisters(regs, 1, point.bit_position, point.bit_len);
                        raw_value = static_cast<double>(SignExtend(bits, static_cast<std::uint8_t>(point.bit_len)));
                    }
                    break;
                }
                case DataType::U32: {
                    const auto *regs = get_registers(2);
                    if (!regs) {
                        break;
                    }
                    if (point.bit_position == 0 && point.bit_len == 0) {
                        const auto value = ApplyByteOrderU32(regs, point.byte_order);
                        raw_value = static_cast<double>(value);
                    } else {
                        const auto bits =
                                ExtractBitsFromRegisters(regs, 2, point.bit_position, point.bit_len);
                        raw_value = static_cast<double>(bits);
                    }
                    break;
                }
                case DataType::I32: {
                    const auto *regs = get_registers(2);
                    if (!regs) {
                        break;
                    }
                    if (point.bit_position == 0 && point.bit_len == 0) {
                        const auto value = ApplyByteOrderU32(regs, point.byte_order);
                        raw_value = static_cast<double>(static_cast<std::int32_t>(value));
                    } else {
                        const auto bits =
                                ExtractBitsFromRegisters(regs, 2, point.bit_position, point.bit_len);
                        raw_value = static_cast<double>(SignExtend(bits, static_cast<std::uint8_t>(point.bit_len)));
                    }
                    break;
                }
                case DataType::F32: {
                    const auto *regs = get_registers(2);
                    if (!regs) {
                        break;
                    }
                    if (point.bit_position == 0 && point.bit_len == 0) {
                        const auto value = ApplyByteOrderU32(regs, point.byte_order);
                        float f = 0.0f;
                        std::memcpy(&f, &value, sizeof(float));
                        raw_value = static_cast<double>(f);
                    } else {
                        const auto bits =
                                ExtractBitsFromRegisters(regs, 2, point.bit_position, point.bit_len);
                        if (point.bit_len == 32) {
                            const auto value = static_cast<std::uint32_t>(bits);
                            float f = 0.0f;
                            std::memcpy(&f, &value, sizeof(float));
                            raw_value = static_cast<double>(f);
                        } else {
                            raw_value = static_cast<double>(bits);
                        }
                    }
                    break;
                }
                case DataType::U64: {
                    const auto *regs = get_registers(4);
                    if (!regs) {
                        break;
                    }
                    if (point.bit_position == 0 && point.bit_len == 0) {
                        const auto value = ApplyByteOrderU64(regs, point.byte_order);
                        raw_value = static_cast<double>(value);
                    } else {
                        const auto bits =
                                ExtractBitsFromRegisters(regs, 4, point.bit_position, point.bit_len);
                        raw_value = static_cast<double>(bits);
                    }
                    break;
                }
                case DataType::I64: {
                    const auto *regs = get_registers(4);
                    if (!regs) {
                        break;
                    }
                    if (point.bit_position == 0 && point.bit_len == 0) {
                        const auto value = ApplyByteOrderU64(regs, point.byte_order);
                        raw_value = static_cast<double>(static_cast<std::int64_t>(value));
                    } else {
                        const auto bits =
                                ExtractBitsFromRegisters(regs, 4, point.bit_position, point.bit_len);
                        raw_value = static_cast<double>(SignExtend(bits, static_cast<std::uint8_t>(point.bit_len)));
                    }
                    break;
                }
                case DataType::F64: {
                    const auto *regs = get_registers(4);
                    if (!regs) {
                        break;
                    }
                    if (point.bit_position == 0 && point.bit_len == 0) {
                        const auto value = ApplyByteOrderU64(regs, point.byte_order);
                        double d = 0.0;
                        std::memcpy(&d, &value, sizeof(double));
                        raw_value = d;
                    } else {
                        const auto bits =
                                ExtractBitsFromRegisters(regs, 4, point.bit_position, point.bit_len);
                        if (point.bit_len == 64) {
                            double d = 0.0;
                            std::memcpy(&d, &bits, sizeof(double));
                            raw_value = d;
                        } else {
                            raw_value = static_cast<double>(bits);
                        }
                    }
                    break;
                }
            }

            if (!raw_value.has_value()) {
                continue;
            }

            double final_value = raw_value.value() * point.coefficient + point.offset;
            if (data_type == DataType::BOOL) {
                final_value = final_value != 0.0 ? 1.0 : 0.0;
            }

            TsData entry;
            entry.timestamp_ms = timestamp_ms;
            entry.sn = point.sn;
            entry.key = point.key;
            entry.value = final_value;
            result.push_back(std::move(entry));
        }

        return result;
    }
} // namespace modbus::execute
