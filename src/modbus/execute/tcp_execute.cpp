#include "logging/logging.h"
#include "modbus/execute/execute.h"

#include <iterator>
#include <thread>

namespace modbus::execute {
    namespace {
        constexpr auto kTcpCollectInterval = std::chrono::milliseconds(50);

        std::int64_t NowMs() {
            using namespace std::chrono;
            return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        }
    } // namespace

    ExecuteOutcome CollectTcpRequests(const std::string &path,
                                      std::deque<protocol::ModbusRequest> requests,
                                      std::chrono::milliseconds timeout,
                                      CollectTimeState *state) {
        (void) path;
        ExecuteOutcome outcome;
        if (!state) {
            ExecuteOutcome error_outcome;
            error_outcome.error =
                    ExecuteError{ErrorType::Business, "collect state is null"};
            return error_outcome;
        }

        const auto now_ms = NowMs();
        for (auto &req: requests) {
            if (!ShouldCollect(req, now_ms, *state)) {
                continue;
            }
            UpdateCollectTime(req, now_ms, state);

            auto exec_outcome = ExecuteTcpRequest(req, timeout, true);
            if (exec_outcome.ok()) {
                auto &data = exec_outcome.result.data;
                outcome.result.data.insert(outcome.result.data.end(),
                                           std::make_move_iterator(data.begin()),
                                           std::make_move_iterator(data.end()));
            } else if (exec_outcome.error &&
                       exec_outcome.error->type == ErrorType::Io) {
                return exec_outcome;
            } else if (exec_outcome.error) {
                ems::Logger()->error("tcp collect error: {}", exec_outcome.error->message);
            }

            std::this_thread::sleep_for(kTcpCollectInterval);
        }

        return outcome;
    }
} // namespace modbus::execute
