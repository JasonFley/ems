#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <spdlog/spdlog.h>

namespace ems {
struct LoggingConfig {
  std::string level = "info";
  std::string output;
};

void InitLogging(std::filesystem::path config_path = "config/logging.toml");

inline std::shared_ptr<spdlog::logger> Logger() {
  InitLogging();
  return spdlog::default_logger();
}
}  // namespace ems
