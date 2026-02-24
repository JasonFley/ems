#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "modbus/point/point.h"
#include "modbus/protocol/protocol.h"

namespace modbus::execute {
    struct TsData {
        std::int64_t timestamp_ms = 0;
        std::string sn;
        std::string key;
        double value = 0.0;
    };

    enum class ErrorType { Io, Business, Other };

    struct ExecuteError {
        ErrorType type = ErrorType::Other;
        std::string message;
    };

    struct ExecuteResult {
        std::vector<TsData> data;
        std::string rx_hex;
    };

    struct ExecuteOutcome {
        ExecuteResult result;
        std::optional<ExecuteError> error;
        bool ok() const { return !error.has_value(); }
    };

    struct CollectTimeState {
        std::unordered_map<std::string, std::int64_t> last_collect_ms;
    };

    bool ShouldCollect(const protocol::ModbusRequest &req,
                       std::int64_t now_ms,
                       const CollectTimeState &state);

    void UpdateCollectTime(const protocol::ModbusRequest &req,
                           std::int64_t now_ms,
                           CollectTimeState *state);

    ExecuteOutcome ExecuteRtuRequest(const protocol::ModbusRequest &req,
                                     std::chrono::milliseconds timeout,
                                     bool debug_flag);

    ExecuteOutcome ExecuteTcpRequest(const protocol::ModbusRequest &req,
                                     std::chrono::milliseconds timeout,
                                     bool debug_flag);

    std::vector<TsData> ParseRegisterData(const std::vector<std::uint16_t> &data,
                                          const protocol::ModbusRequest &req,
                                          std::int64_t timestamp_ms);

    std::vector<TsData> ParseCoilsData(const std::vector<std::uint8_t> &data,
                                       const protocol::ModbusRequest &req,
                                       std::int64_t timestamp_ms);
} // namespace modbus::execute