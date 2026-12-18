#ifndef DFTRACER_COMMON_TRACER_SCOPE_H
#define DFTRACER_COMMON_TRACER_SCOPE_H

#include <pthread.h>
#include <signal.h>

#include <atomic>
#include <initializer_list>

namespace dftracer {

inline thread_local int tl_tracer_depth = 0;

/**
 * @brief Marks the calling thread as running dftracer's own code while it
 * lives.
 *
 * An interceptor called meanwhile does not trace its call. dftracer
 * allocates while it records an event, and an application's malloc can call
 * traced functions (MVAPICH2's calls sysconf when it makes an arena), so
 * tracing those would record another event inside this one, recursing until
 * the stack overflows or the thread waits on a lock it holds. Nests.
 */
class TracerScope {
 public:
  TracerScope() : TracerScope(tl_tracer_depth) {}
  /** With the calling thread's tl_tracer_depth, looked up once by a caller. */
  // The fences keep a lock taken inside the scope from moving outside the
  // depth change, as a signal handler sees it. They emit no instruction.
  explicit TracerScope(int& depth) : depth_(depth) {
    ++depth_;
    std::atomic_signal_fence(std::memory_order_seq_cst);
  }
  ~TracerScope() {
    std::atomic_signal_fence(std::memory_order_seq_cst);
    --depth_;
  }
  TracerScope(const TracerScope&) = delete;
  TracerScope& operator=(const TracerScope&) = delete;

 private:
  int& depth_;
};

/** True while the calling thread runs dftracer's own code (TracerScope). */
inline bool in_tracer() { return tl_tracer_depth != 0; }

/**
 * @brief Blocks the asynchronous signals on the calling thread while it lives.
 *
 * Wrap the start of a dftracer thread that stays in a TracerScope for life:
 * the thread inherits the mask, so SIGINT or SIGTERM goes to an application
 * thread, where the handler can finalize. Faults stay unblocked.
 */
class AsyncSignalsBlocked {
 public:
  AsyncSignalsBlocked() {
    sigset_t async;
    sigfillset(&async);
    for (int sig : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGTRAP, SIGSYS})
      sigdelset(&async, sig);
    pthread_sigmask(SIG_BLOCK, &async, &old_);
  }
  ~AsyncSignalsBlocked() { pthread_sigmask(SIG_SETMASK, &old_, nullptr); }
  AsyncSignalsBlocked(const AsyncSignalsBlocked&) = delete;
  AsyncSignalsBlocked& operator=(const AsyncSignalsBlocked&) = delete;

 private:
  sigset_t old_;
};

}  // namespace dftracer

#endif  // DFTRACER_COMMON_TRACER_SCOPE_H
