// SPDX-License-Identifier: MIT
#include "stack_guard.h"

#include <vector>

#include "quixote/error.h"

#ifdef _WIN32
#include "win32.h"
#else
#include <pthread.h>
#ifdef __linux__
#include <cstring>
#include <sys/auxv.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#endif

namespace quixote::detail {
namespace {
struct Stack {
  uintptr_t low = 0, high = 0;  // Both zero when the system does not say.
};

#if defined(__linux__) && defined(__GLIBC__)
// The stack of the main thread, or zeros if this is another thread or it is not certain. For the main thread glibc reads
// /proc/self/maps, which takes 0.15 ms: much for a program that runs one small query.
Stack MainStack() noexcept {
  if (::getpid() != ::syscall(SYS_gettid)) return {};
  // The kernel puts the name of the program at the very top of the stack.
  const auto name = ::getauxval(AT_EXECFN);
  rlimit limit{};
  if (!name || ::getrlimit(RLIMIT_STACK, &limit) != 0) return {};
  // The kernel keeps at least 128 MiB free of other mappings below the top. A larger stack can end earlier.
  if (limit.rlim_cur > (rlim_t{64} << 20)) return {};
  constexpr uintptr_t kPage = 4096;  // Of larger pages, this leaves out a part of the last one.
  const auto high = (name + std::strlen(reinterpret_cast<const char*>(name)) + 1 + kPage - 1) & ~(kPage - 1);
  // A main thread can also run on another stack, such as that of a fiber.
  const auto here = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
  if (here >= high || high - here >= limit.rlim_cur) return {};
  return {high - limit.rlim_cur, high};
}
#endif

Stack ThisStack() noexcept {
#if defined(_WIN32)
  ULONG_PTR low = 0, high = 0;
  GetCurrentThreadStackLimits(&low, &high);
  return {low, high};
#elif defined(__APPLE__)
  const auto high = reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(pthread_self()));
  return {high - pthread_get_stacksize_np(pthread_self()), high};
#elif defined(__GLIBC__)
#ifdef __linux__
  if (const auto main = MainStack(); main.high) return main;
#endif
  // For the main thread this is the size the stack may grow to, not what is mapped now.
  // Other C libraries report the latter.
  pthread_attr_t attributes;
  if (pthread_getattr_np(pthread_self(), &attributes) != 0) return {};
  void* address = nullptr;
  size_t size = 0;
  const bool known = pthread_attr_getstack(&attributes, &address, &size) == 0;
  pthread_attr_destroy(&attributes);
  if (!known) return {};
  const auto low = reinterpret_cast<uintptr_t>(address);
  return {low, low + size};
#else
  return {};
#endif
}
}  // namespace

constinit thread_local uintptr_t stack_reserve_end = UINTPTR_MAX;

size_t StackLeft() noexcept {
  thread_local const Stack stack = ThisStack();
  stack_reserve_end = stack.high ? stack.low + kStackReserve : 0;
  const auto here = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
  return here >= stack.low && here < stack.high ? here - stack.low : SIZE_MAX;
}

void ReleaseTree(std::shared_ptr<const void> node) noexcept {
  using Pending = std::vector<std::shared_ptr<const void>>;
  constinit static thread_local Pending* outer = nullptr;
  if (outer) {
    try {
      outer->push_back(std::move(node));
    } catch (...) {
      // Without memory for the list, the node is destroyed on return, and its children one call
      // deeper each. Where the stack ends, the rest of the tree leaks.
      if (StackLeft() < kStackReserve) Abandon(std::move(node));
    }
    return;
  }
  Pending pending;
  outer = &pending;
  node.reset();
  while (!pending.empty()) {
    node = std::move(pending.back());
    pending.pop_back();
    node.reset();
  }
  outer = nullptr;
}

void ThrowStackDepth() {
  throw EngineError(ErrorCode::Invalid, "the query is nested too deeply for the stack of this thread");
}
}  // namespace quixote::detail
