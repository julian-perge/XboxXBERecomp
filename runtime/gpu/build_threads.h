#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace gpu {

template <typename T>
class Build {
public:
    explicit Build(std::function<T()> make) : make_(std::move(make)) {}

    void Start() {
        if (begun_.exchange(true)) return;
        result_ = make_();
        make_ = nullptr;
        ready_.store(true, std::memory_order_release);
        ready_.notify_all();
    }
    void Wait() const { ready_.wait(false, std::memory_order_acquire); }
    bool Ready() const { return ready_.load(std::memory_order_acquire); }
    T Get() {
        if (!Ready()) {
            Start();
            Wait();
        }
        return result_;
    }
    T ResultOrNull() const { return Ready() ? result_ : T{}; }

private:
    std::function<T()> make_;
    std::atomic<bool> begun_{false};
    std::atomic<bool> ready_{false};
    T result_{};
};

class BuildThreads {
public:
    explicit BuildThreads(unsigned count);
    ~BuildThreads();

    void Add(std::function<void()> job);
    void AddFirst(std::function<void()> job);
    template <typename T>
    void Add(const std::shared_ptr<Build<T>>& build) {
        Add([build] { build->Start(); });
    }
    template <typename T>
    void AddFirst(const std::shared_ptr<Build<T>>& build) {
        AddFirst([build] { build->Start(); });
    }
    bool Idle();

private:
    void Run();

    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    unsigned running_ = 0;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

}  // namespace gpu
