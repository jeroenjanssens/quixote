// SPDX-License-Identifier: MIT
// How the threads of the pool are created: several create others at the same time, any of these creations can fail, and
// several pools can start at once.
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <functional>
#include <latch>
#include <memory>
#include <mutex>
#include <set>
#include <system_error>
#include <thread>
#include <vector>

#include "check.h"
#include "executor.h"

#ifndef _WIN32
#include <dlfcn.h>
#include <pthread.h>

namespace {
std::atomic<int> fail_at{0};  // Which creation from now on fails, counted from 1. Never if 0.
std::atomic<int> live{0};     // Threads that have been created and have not ended.

struct Start {
  void* (*body)(void*);
  void* argument;
};
}  // namespace

// Takes the place of the library's function in this program.
#ifdef __GLIBC__
extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attributes, void* (*body)(void*), void* argument) noexcept {
#else
extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attributes, void* (*body)(void*), void* argument) {
#endif
  static const auto create = reinterpret_cast<decltype(&pthread_create)>(dlsym(RTLD_NEXT, "pthread_create"));
  if (fail_at.load() && fail_at.fetch_sub(1) == 1) return EAGAIN;
  live.fetch_add(1);
  const int error = create(thread, attributes, [](void* start) -> void* {
    const auto own = std::unique_ptr<Start>(static_cast<Start*>(start));
    void* result = own->body(own->argument);
    live.fetch_sub(1);
    return result;
  }, new Start{body, argument});
  if (error) live.fetch_sub(1);
  return error;
}
#endif

using quixote::detail::MakeGrowingThreadPool;
using quixote::detail::MakeThreadPool;

namespace {
// Each of the workers takes one of as many tasks, and all have to be there before one ends.
void AllWorkersWork(quixote::detail::Executor& pool) {
  const auto count = static_cast<std::ptrdiff_t>(pool.capacity());
  std::latch here(count);
  std::mutex mutex;
  std::set<std::thread::id> ids;
  for (std::ptrdiff_t i = 0; i < count; ++i)
    CHECK(pool.Submit([&] {
      here.arrive_and_wait();
      std::lock_guard lock(mutex);
      ids.insert(std::this_thread::get_id());
    }));
  pool.Drain();
  CHECK(ids.size() == pool.capacity());
}

void EveryCountOfThreadsStarts() {
  for (std::size_t count = 1; count <= 20; ++count) AllWorkersWork(*MakeThreadPool(count));
  AllWorkersWork(*MakeThreadPool(100));
  for (std::size_t count = 1; count <= 20; ++count) AllWorkersWork(*MakeGrowingThreadPool(count));
  AllWorkersWork(*MakeGrowingThreadPool(100));
}

void UnusedPoolsClose() {
  for (std::size_t count = 1; count <= 20; ++count) {
    MakeThreadPool(count);
    auto pool = MakeThreadPool(count);
    pool->Close();
    pool->Close();
    MakeGrowingThreadPool(count);
  }
}

// It closes while its threads are being created, and every task that it accepted runs. From five tasks on, the last
// threads are created by others while it closes.
void GrowingPoolsClose() {
  for (int round = 0; round < 300; ++round) {
    std::atomic<int> ran{0};
    const int tasks = round % 12;
    {
      auto pool = MakeGrowingThreadPool(16);
      for (int i = 0; i < tasks; ++i) CHECK(pool->Submit([&] { ran.fetch_add(1); }));
    }
    CHECK(ran == tasks);
  }
}

// It closes while other threads still submit, and these may be creating its threads at that moment.
void GrowingPoolsCloseWhileOthersSubmit() {
  for (int round = 0; round < 300; ++round) {
    std::atomic<int> accepted{0}, ran{0};
    auto pool = MakeGrowingThreadPool(16);
    std::latch begin(3);
    std::vector<std::thread> owners;
    for (int i = 0; i < 2; ++i)
      owners.emplace_back([&] {
        begin.arrive_and_wait();
        for (int task = 0; task < 8; ++task)
          if (pool->Submit([&] { ran.fetch_add(1); })) accepted.fetch_add(1);
      });
    begin.arrive_and_wait();
    pool->Close();
    for (auto& owner : owners) owner.join();
    CHECK(ran == accepted);
  }
}

// Several threads submit at the same time, and each task waits for as many others as the pool has threads.
void GrowingPoolsAreFilledFromSeveralThreads() {
  for (int round = 0; round < 100; ++round) {
    constexpr int kThreads = 9;
    auto pool = MakeGrowingThreadPool(kThreads);
    std::latch here(kThreads);
    std::vector<std::thread> owners;
    std::atomic<int> refused{0};
    for (int i = 0; i < 3; ++i)
      owners.emplace_back([&] {
        for (int task = 0; task < kThreads / 3; ++task)
          if (!pool->Submit([&] { here.arrive_and_wait(); })) refused.fetch_add(1);
      });
    for (auto& owner : owners) owner.join();
    CHECK(refused == 0);
    pool->Drain();
  }
}

void PoolsStartSideBySide() {
  std::vector<std::thread> owners;
  std::atomic<int> failed{0};
  for (int i = 0; i < 10; ++i)
    owners.emplace_back([&] {
      try {
        for (int round = 0; round < 5; ++round) AllWorkersWork(*MakeThreadPool(16));
      } catch (...) { failed.fetch_add(1); }
    });
  for (auto& owner : owners) owner.join();
  CHECK(failed == 0);
}

#ifndef _WIN32
// The first, a middle or the last thread cannot be created. The caller gets that error, and no thread is left.
void FailedCreationReachesTheCaller() {
  for (const int count : {1, 2, 3, 9, 40})
    for (int nth = 1; nth <= count; ++nth) {
      const int before = live.load();
      fail_at = nth;
      bool failed = false;
      try {
        MakeThreadPool(count);
      } catch (const std::system_error& error) {
        failed = error.code().value() == EAGAIN;
      }
      fail_at = 0;
      CHECK(failed);
      CHECK(live.load() == before);
    }
  AllWorkersWork(*MakeThreadPool(9));
}

// It has as many threads as tasks at the same time, up to four, and then all.
void AGrowingPoolStartsWithOneThread() {
  const int before = live.load();
  auto pool = MakeGrowingThreadPool(40);
  CHECK(live.load() == before + 1);
  for (int i = 0; i < 3; ++i) {
    CHECK(pool->Submit([] {}));
    pool->Drain();
  }
  CHECK(live.load() == before + 1);
  for (const int tasks : {2, 3, 4, 5}) {
    std::latch here(tasks);
    for (int i = 0; i < tasks; ++i) CHECK(pool->Submit([&] { here.arrive_and_wait(); }));
    pool->Drain();
    if (tasks < 5) CHECK(live.load() == before + tasks);
  }
  AllWorkersWork(*pool);
  CHECK(live.load() == before + 40);
  pool->Close();
  CHECK(live.load() == before);
}

// Without its first thread there is no pool. Without another one, it works with those it has.
void AGrowingPoolLivesWithFewerThreads() {
  for (const std::size_t count : {1, 2, 3, 9, 40})
    for (int nth = 1; nth <= static_cast<int>(count); ++nth) {
      const int before = live.load();
      fail_at = nth;
      std::atomic<int> ran{0};
      bool failed = false;
      try {
        auto pool = MakeGrowingThreadPool(count);
        for (int round = 0; round < 20; ++round) {
          for (std::size_t i = 0; i < count; ++i) CHECK(pool->Submit([&] { ran.fetch_add(1); }));
          pool->Drain();
        }
      } catch (const std::system_error& error) {
        failed = error.code().value() == EAGAIN;
      }
      fail_at = 0;
      CHECK(failed == (nth == 1));
      CHECK(ran == (failed ? 0 : static_cast<int>(20 * count)));
      CHECK(live.load() == before);
    }
}
#endif
}  // namespace

int main() {
  EveryCountOfThreadsStarts();
  UnusedPoolsClose();
  PoolsStartSideBySide();
  GrowingPoolsClose();
  GrowingPoolsCloseWhileOthersSubmit();
  GrowingPoolsAreFilledFromSeveralThreads();
#ifndef _WIN32
  FailedCreationReachesTheCaller();
  AGrowingPoolStartsWithOneThread();
  AGrowingPoolLivesWithFewerThreads();
#endif
  std::puts("thread pool: ok");
}
