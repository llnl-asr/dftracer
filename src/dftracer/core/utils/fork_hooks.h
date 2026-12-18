#ifndef DFTRACER_UTILS_FORK_HOOKS_H
#define DFTRACER_UTILS_FORK_HOOKS_H

#include <pthread.h>

#include <atomic>

namespace dftracer {

/**
 * Registers pthread_atfork handlers that call lock_for_fork,
 * unlock_in_parent and reset_in_child on the object in Owner, if any.
 */
template <typename T, std::atomic<T*>& Owner>
void register_fork_hooks() {
  pthread_atfork(
      [] {
        if (T* owner = Owner.load(std::memory_order_acquire))
          owner->lock_for_fork();
      },
      [] {
        if (T* owner = Owner.load(std::memory_order_acquire))
          owner->unlock_in_parent();
      },
      [] {
        if (T* owner = Owner.load(std::memory_order_acquire))
          owner->reset_in_child();
      });
}

}  // namespace dftracer

#endif  // DFTRACER_UTILS_FORK_HOOKS_H
