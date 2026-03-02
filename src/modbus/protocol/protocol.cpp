#include "logging/logging.h"
#include "modbus/protocol/protocol.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace modbus::protocol {
    namespace {
        // 单个请求允许的最大寄存器数量（协议限制）。
        // constexpr 要求在编译器期计算出来
        constexpr std::uint16_t kMaxRegistersPerRequest = 123;

        // 以路径、从站地址、轮询周期与功能码为分组键。
        struct GroupKey {
            std::string path;
            std::uint8_t address = 0;
            std::uint32_t polling_interval = 0;
            std::uint8_t function_code = 0;

            // 运算符重载，自定义类型，便于 结构体比较，不需要写多个字段逐个比较，
            // 搭配 STL 容器使用，unordered_map,map,sort,find
            bool operator==(const GroupKey &other) const {
                return path == other.path && address == other.address &&
                       polling_interval == other.polling_interval &&
                       function_code == other.function_code;
            }
        };

        // GroupKey 的哈希函数，便于作为 unordered_map 的 key。
        struct GroupKeyHash {
            std::size_t operator()(const GroupKey &key) const {
                const std::size_t h1 = std::hash<std::string>{}(key.path);
                const std::size_t h2 = std::hash<std::uint8_t>{}(key.address);
                const std::size_t h3 = std::hash<std::uint32_t>{}(key.polling_interval);
                const std::size_t h4 = std::hash<std::uint8_t>{}(key.function_code);
                return (((h1 ^ (h2 << 1)) >> 1) ^ (h3 << 1)) ^ (h4 << 2);
            }
        };

        // 点位对应的寄存器范围信息。
        struct RegisterRange {
            std::uint16_t start = 0;
            std::uint16_t end = 0;
            std::uint16_t data_type_size = 0;
            const Point *point = nullptr;
        };

        // 统一输出告警信息。
        void Warn(std::string_view message) {
            ems::Logger()->warn("modbus.protocol: {}", message);
        }

        // 从点位连接配置中提取访问路径（RTU 或 TCP）。
        bool GetPathForPoint(const Point &point, std::string *path) {
            if (point.connection_config.IsRtu()) {
                *path = point.connection_config.AsRtu().path;
                return true;
            }
            if (point.connection_config.IsTcp()) {
                *path = point.connection_config.AsTcp().socket_address;
                return true;
            }
            return false;
        }

        // 合并重叠或相邻的寄存器范围，减少请求数量。
        std::vector<std::pair<std::uint16_t, std::uint16_t> > MergeRanges(
            const std::vector<RegisterRange> &ranges) {
            if (ranges.empty()) {
                return {};
            }

            std::vector<RegisterRange> sorted = ranges;
            // C++ lambda 表达式
            std::sort(sorted.begin(), sorted.end(),
                      [](const RegisterRange &a, const RegisterRange &b) {
                          return a.start < b.start;
                      });

            std::vector<std::pair<std::uint16_t, std::uint16_t> > merged;
            std::uint16_t current_start = sorted.front().start;
            std::uint16_t current_end = sorted.front().end;

            for (std::size_t i = 1; i < sorted.size(); ++i) {
                // static_cast 是静态类型转换
                if (sorted[i].start <= static_cast<std::uint16_t>(current_end + 1)) {
                    current_end = std::max(current_end, sorted[i].end);
                } else {
                    // emplace_back 是指在 vector后方零拷贝的追加一个函数
                    merged.emplace_back(current_start, current_end);
                    current_start = sorted[i].start;
                    current_end = sorted[i].end;
                }
            }
            merged.emplace_back(current_start, current_end);
            return merged;
        }

        // 将一个连续范围按最大长度切分为多个请求片段。
        std::vector<std::pair<std::uint16_t, std::uint16_t> > ChunkRange(
            const std::uint16_t start,
            const std::uint16_t end) {
            std::vector<std::pair<std::uint16_t, std::uint16_t> > chunks;
            if (start > end) {
                return chunks;
            }

            std::uint16_t current_start = start;
            while (current_start <= end) {
                std::uint16_t current_end =
                        static_cast<std::uint16_t>(current_start + kMaxRegistersPerRequest - 1);
                if (current_end > end) {
                    current_end = end;
                }
                chunks.emplace_back(current_start, current_end);
                if (current_end == std::numeric_limits<std::uint16_t>::max()) {
                    break;
                }
                current_start = static_cast<std::uint16_t>(current_end + 1);
            }

            return chunks;
        }

        // 收集与指定寄存器区间相交的点位列表。
        // auto 用法推荐在类型或变量名过长的时候使用
        // for 循环遍历的时候
        // lambda 表达式
        std::vector<Point> CollectPoints(const std::vector<RegisterRange> &ranges,
                                         const std::uint16_t start,
                                         const std::uint16_t end) {
            std::vector<Point> points;
            for (const auto &range: ranges) {
                if (range.start <= end && range.end >= start) {
                    if (range.point) {
                        points.push_back(*range.point);
                    }
                }
            }
            return points;
        }
    } // namespace

    // 对请求按控制优先级、地址、功能码等排序，形成执行队列。
    RequestQueue BuildDeviceQueue(std::vector<ModbusRequest> requests) {
        std::sort(requests.begin(), requests.end(),
                  [](const ModbusRequest &a, const ModbusRequest &b) {
                      bool a_is_control = a.cmd.has_value();
                      bool b_is_control = b.cmd.has_value();
                      if (a_is_control != b_is_control) {
                          return a_is_control > b_is_control;
                      }
                      if (a.address != b.address) {
                          return a.address < b.address;
                      }
                      if (a.function_code != b.function_code) {
                          return a.function_code < b.function_code;
                      }
                      if (a.register_address != b.register_address) {
                          return a.register_address < b.register_address;
                      }
                      return a.polling_interval < b.polling_interval;
                  });

        return RequestQueue(requests.begin(), requests.end());
    }

    // 生成某个设备的请求队列：分组 -> 合并范围 -> 切片 -> 构建请求。
    RequestQueue GenerateRequest(const std::string_view identifier,
                                 const std::vector<Point> &points,
                                 const ProtocolType protocol_type) {
        std::unordered_map<GroupKey, std::vector<RegisterRange>, GroupKeyHash> grouped;

        for (const auto &point: points) {
            if (point.protocol_type != protocol_type) {
                continue;
            }

            std::string path;
            if (!GetPathForPoint(point, &path)) {
                Warn("point missing connection path");
                continue;
            }

            if (std::string_view(path) != identifier) {
                continue;
            }

            DataType data_type;
            if (!ParseDataType(point.data_type, &data_type)) {
                Warn(std::string("invalid data type: ") + point.data_type);
                continue;
            }

            // 将点位转为寄存器范围并按分组键汇总。
            const std::uint16_t data_type_size =
                    static_cast<std::uint16_t>(RegisterCount(data_type));
            RegisterRange range;
            range.start = point.register_address;
            range.end =
                    static_cast<std::uint16_t>(point.register_address + data_type_size - 1);
            range.data_type_size = data_type_size;
            range.point = std::addressof(point);

            GroupKey key{path, point.address, point.polling_interval, point.function_code};
            grouped[key].push_back(range);
        }

        std::vector<ModbusRequest> requests;
        for (auto &entry: grouped) {
            const GroupKey &key = entry.first;
            auto &ranges = entry.second;

            // 按起始地址排序，便于范围合并。
            std::sort(ranges.begin(), ranges.end(),
                      [](const RegisterRange &a, const RegisterRange &b) {
                          return a.start < b.start;
                      });

            // 先合并连续范围，再按最大长度切片。
            for (const auto &merged: MergeRanges(ranges)) {
                for (const auto &chunk: ChunkRange(merged.first, merged.second)) {
                    ModbusRequest req;
                    req.path = key.path;
                    req.address = key.address;
                    req.function_code = key.function_code;
                    req.register_address = chunk.first;
                    req.quantity = static_cast<std::uint16_t>(chunk.second - chunk.first + 1);
                    req.polling_interval = key.polling_interval;
                    req.points = CollectPoints(ranges, chunk.first, chunk.second);
                    req.write_value = std::nullopt;
                    req.cmd = std::nullopt;
                    requests.push_back(std::move(req));
                }
            }
        }

        return BuildDeviceQueue(std::move(requests));
    }
} // namespace modbus::protocol
