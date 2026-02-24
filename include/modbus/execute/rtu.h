#pragma once

#include <chrono>
#include <deque>
#include <string>

#include "modbus/execute/execute.h"

namespace modbus::execute {
    ExecuteOutcome CollectRtuRequests(const std::string &path,
                                      std::deque<protocol::ModbusRequest> requests,
                                      std::chrono::milliseconds timeout,
                                      CollectTimeState *state);
} // namespace modbus::execute