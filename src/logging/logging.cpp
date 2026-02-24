#include "logging/logging.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <mutex>
#include <string_view>
#include <system_error>
#include <vector>

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

namespace ems {
    namespace {
        // 全局 logger 指针，与 InitLogging 保持同一个实例。
        std::shared_ptr<spdlog::logger> g_logger;
        // 确保 InitLogging 只会执行一次。
        std::once_flag g_init_flag;

        std::string Trim(std::string_view text) {
            auto begin = text.begin();
            while (begin != text.end() && std::isspace(static_cast<unsigned char>(*begin))) {
                ++begin;
            }
            auto end = text.end();
            while (end != begin && std::isspace(static_cast<unsigned char>(*(end - 1)))) {
                --end;
            }
            return std::string(begin, end);
        }

        // 根据字符串返回对应的 spdlog 级别，缺省为 info。
        spdlog::level::level_enum LevelFromString(std::string value) {
            for (auto &ch: value) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            if (value == "trace") {
                return spdlog::level::trace;
            }
            if (value == "debug") {
                return spdlog::level::debug;
            }
            if (value == "info") {
                return spdlog::level::info;
            }
            if (value == "warn" || value == "warning") {
                return spdlog::level::warn;
            }
            if (value == "err" || value == "error") {
                return spdlog::level::err;
            }
            if (value == "critical") {
                return spdlog::level::critical;
            }
            if (value == "off") {
                return spdlog::level::off;
            }
            return spdlog::level::info;
        }

        // 解析配置文件，只处理 level、output 两个键，忽略注释与空行。
        LoggingConfig ParseConfigFile(const std::filesystem::path &path) {
            LoggingConfig config;
            std::ifstream stream(path);
            if (!stream.is_open()) {
                return config;
            }
            std::string line;
            while (std::getline(stream, line)) {
                auto hash_pos = line.find('#');
                if (hash_pos != std::string::npos) {
                    line = line.substr(0, hash_pos);
                }
                const auto eq_pos = line.find('=');
                if (eq_pos == std::string::npos) {
                    continue;
                }
                auto key = Trim(line.substr(0, eq_pos));
                auto value = Trim(line.substr(eq_pos + 1));
                if (!value.empty() && value.front() == '"' && value.back() == '"') {
                    value = value.substr(1, value.size() - 2);
                }
                if (key == "level") {
                    config.level = value;
                } else if (key == "output") {
                    config.output = value;
                }
            }
            return config;
        }

        // 根据配置创建 sink（优先写入文件），再统一设置模式与级别。
        void ConfigureLogger(const LoggingConfig &config) {
            auto level = LevelFromString(config.level);
            std::vector<spdlog::sink_ptr> sinks;
            if (!config.output.empty()) {
                std::filesystem::path path(config.output);
                if (!path.has_parent_path()) {
                    // 输出路径没有父目录直接写当前路径。
                } else {
                    std::error_code ec;
                    std::filesystem::create_directories(path.parent_path(), ec);
                }
                try {
                    auto file_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path.string(), true);
                    file_sink->set_level(level);
                    sinks.push_back(file_sink);
                } catch (const std::exception &ex) {
                    (void) ex;
                }
            }
            if (sinks.empty()) {
                auto console_sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
                console_sink->set_level(level);
                sinks.push_back(console_sink);
            }
            auto logger = std::make_shared<spdlog::logger>("ems", sinks.begin(), sinks.end());
            logger->set_level(level);
            logger->set_pattern("%Y-%m-%d %H:%M:%S.%e [%^%l%$] %v");
            spdlog::set_default_logger(logger);
            spdlog::flush_on(level);
            g_logger = std::move(logger);
        }

        // 通过 OnceFlag 调用，确保只执行一次的初始化逻辑。
        void Initialize(std::filesystem::path config_path) {
            const auto config = ParseConfigFile(config_path);
            ConfigureLogger(config);
        }
    } // namespace

    void InitLogging(std::filesystem::path config_path) {
        std::call_once(g_init_flag, [&] { Initialize(std::move(config_path)); });
        if (!g_logger) {
            ConfigureLogger(LoggingConfig{});
        }
    }
} // namespace ems
