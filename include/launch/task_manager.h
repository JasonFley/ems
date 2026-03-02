#pragma once

#include <atomic>
#include <memory>

#include "launch/config_watcher.h"
#include "task/modbus.h"

namespace ems::launch {
    // TaskManager 运行器：消费配置变更通道，驱动任务增删改
    class TaskManagerRunner {
    public:
        // 传入 TaskManager 与配置变更通道。
        TaskManagerRunner(std::shared_ptr<TaskManager> manager,
                          std::shared_ptr<ConfigChangeChannel> channel);

        void Run();

        // 阻塞运行，直到 Stop 或通道关闭。
        void Run() const;

        // 请求停止运行循环。
        void Stop();

    private:
        std::shared_ptr<TaskManager> manager_;
        std::shared_ptr<ConfigChangeChannel> channel_;
        std::atomic<bool> stop_{false};
    };
} // namespace ems::launch