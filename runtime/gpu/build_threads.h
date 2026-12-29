#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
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
    static_assert(!requires(T t) { t->GetBufferPointer(); },
                  "threads share the result, and a D3D blob counts its references without a lock: keep the bytes");

public:
    explicit Build(std::function<T()> make) : make_(std::move(make)) {}

    void Start() {
        if (begun_.exchange(true)) return;
        result_ = make_();
        make_ = nullptr;
        {
            std::lock_guard lock(m_);
            ready_.store(true, std::memory_order_release);
        }
        cv_.notify_all();
    }
    void Wait() const {
        std::unique_lock lock(m_);
        cv_.wait(lock, [this] { return Ready(); });
    }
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
    mutable std::mutex m_;
    mutable std::condition_variable cv_;
    T result_{};
};

// the threads a renderer builds its shaders and pipelines on
inline unsigned BuildThreadCount() { return std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u); }

// A renderer writes its pipelines to disk once it needed no new one for this long, so that a scene that needs many at
// once is written once, after it loaded.
constexpr auto kPipelineQuiet = std::chrono::seconds(2);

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
