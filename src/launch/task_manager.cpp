#include "launch/task_manager.h"

namespace ems::launch {
    TaskManagerRunner::TaskManagerRunner(std::shared_ptr<TaskManager> manager,
                                         std::shared_ptr<ConfigChangeChannel> channel)
        : manager_(std::move(manager)), channel_(std::move(channel)) {
    }

    void TaskManagerRunner::Run() {
        // 缺少依赖时直接返回，避免空指针访问。
        if (!manager_ || !channel_) {
            return;
        }

        // 主循环：阻塞等待配置变更并驱动 TaskManager。
        while (!stop_.load()) {
            ConfigChange changes;
            if (!channel_->Receive(&changes, std::chrono::milliseconds(200))) {
                if (channel_->closed()) {
                    break;
                }
                continue;
            }
            if (!changes.empty()) {
                manager_->ReconcileJobs(changes);
            }
        }

        // 退出时统一停止所有任务。
        manager_->ShutdownAll();
    }

    void TaskManagerRunner::Stop() {
        // 请求停止主循环。
        stop_.store(true);
    }
} // namespace ems::launch