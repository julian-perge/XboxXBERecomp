#include "gpu/build_threads.h"

#if !defined(_WIN32)
#include "core/host.h"
#endif

namespace gpu {

BuildThreads::BuildThreads(unsigned count) {
    for (unsigned i = 0; i < count; i++) threads_.emplace_back([this] { Run(); });
}

BuildThreads::~BuildThreads() {
    {
        std::lock_guard lock(m_);
        stop_ = true;
        jobs_.clear();
    }
    cv_.notify_all();
    for (std::thread& t : threads_) t.join();
}

void BuildThreads::Add(std::function<void()> job) {
    {
        std::lock_guard lock(m_);
        jobs_.push_back(std::move(job));
    }
    cv_.notify_one();
}

void BuildThreads::AddFirst(std::function<void()> job) {
    {
        std::lock_guard lock(m_);
        jobs_.push_front(std::move(job));
    }
    cv_.notify_one();
}

bool BuildThreads::Idle() {
    std::lock_guard lock(m_);
    return jobs_.empty() && !running_;
}

void BuildThreads::Run() {
#if !defined(_WIN32)
    host::NameThread("build");
#endif
    std::unique_lock lock(m_);
    for (;;) {
        cv_.wait(lock, [&] { return stop_ || !jobs_.empty(); });
        if (stop_) return;
        std::function<void()> job = std::move(jobs_.front());
        jobs_.pop_front();
        running_++;
        lock.unlock();
        job();
        job = nullptr;
        lock.lock();
        running_--;
    }
}

}  // namespace gpu
