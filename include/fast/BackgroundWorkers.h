#pragma once

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace Fast {

// Threads for work that no frame should wait for. They start with the first work.
class BackgroundWorkers {
  public:
    // Every thread calls onStart first.
    explicit BackgroundWorkers(int maxThreads, std::function<void()> onStart = nullptr)
        : mMaxThreads(maxThreads), mOnStart(std::move(onStart)) {
    }

    // Drops what hasn't been started
    ~BackgroundWorkers() {
        {
            const std::lock_guard lock(mMutex);
            mStop = true;
        }
        mAdded.notify_all();
        for (std::thread& thread : mThreads) {
            thread.join();
        }
    }

    // Any thread may add work.
    void Add(std::function<void()> work, bool urgent) {
        {
            const std::lock_guard lock(mMutex);
            if (mThreads.empty()) {
                // The game, the sound and the driver need threads too.
                const int count = std::clamp((int)std::thread::hardware_concurrency() / 2 - 1, 1, mMaxThreads);
                for (int i = 0; i < count; i++) {
                    mThreads.emplace_back([this]() { Run(); });
                }
            }
            (urgent ? mUrgent : mOther).push_back(std::move(work));
        }
        mAdded.notify_one();
    }

  private:
    void Run() {
        if (mOnStart) {
            mOnStart();
        }
        std::unique_lock lock(mMutex);
        while (true) {
            mAdded.wait(lock, [this]() { return mStop || !mUrgent.empty() || !mOther.empty(); });
            if (mStop) {
                return;
            }
            auto& queue = mUrgent.empty() ? mOther : mUrgent;
            std::function<void()> work = std::move(queue.front());
            queue.pop_front();
            lock.unlock();
            work();
            work = nullptr; // frees what it holds before the lock is taken again
            lock.lock();
        }
    }

    const int mMaxThreads;
    const std::function<void()> mOnStart;
    std::vector<std::thread> mThreads;
    std::mutex mMutex;
    std::condition_variable mAdded;
    std::deque<std::function<void()>> mUrgent, mOther;
    bool mStop = false;
};

} // namespace Fast
