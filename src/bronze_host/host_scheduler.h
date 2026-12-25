#pragma once

// scheduler.postTask's place in the frame (js/scheduler.js keeps the queues,
// one Scheduler per realm; this says when they run).

#include <cstdint>

namespace bro::bronze_host {

enum class TaskPriority : int { UserBlocking = 0, UserVisible = 1, Background = 2, None = 3 };

// Runs posted tasks of `lowest` priority and above, the highest first, for a
// few milliseconds: hostFrame calls it for user-blocking tasks ahead of the
// timers, for user-visible ones after them and ahead of requestAnimationFrame,
// and for background ones once the frame's own work is done. What is left
// waits for the next frame, which is then due at once.
void runScheduledTasks(TaskPriority lowest);
bool scheduledTasksPending();
// A compartment's teardown.
void dropScheduledTasks(uint64_t compartmentId);

void installSchedulerModule();

}  // namespace bro::bronze_host
