// dftracer's own threads (event loop, PAPI sampler, buffer writer) stay in a
// TracerScope for life, so a signal handler there skips finalize. They must
// block SIGTERM and SIGINT and keep faults open.
#include <dftracer/core/common/event_loop.h>
#include <dftracer/core/common/tracer_scope.h>
#include <pthread.h>
#include <signal.h>

#include <thread>

#include "check.h"

namespace {

struct Mask {
  int term = -1, intr = -1, segv = -1;
  void read() {
    sigset_t mask;
    pthread_sigmask(SIG_SETMASK, nullptr, &mask);
    term = sigismember(&mask, SIGTERM);
    intr = sigismember(&mask, SIGINT);
    segv = sigismember(&mask, SIGSEGV);
  }
  void check() const {
    DFT_CHECK(term == 1);
    DFT_CHECK(intr == 1);
    DFT_CHECK(segv == 0);
  }
};

void check_caller_unblocked() {
  sigset_t mask;
  DFT_CHECK(pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0);
  DFT_CHECK(!sigismember(&mask, SIGTERM));
}

}  // namespace

int main() {
  check_caller_unblocked();

  Mask loop_mask;
  dftracer::EventLoop loop;
  loop.add_thread_hooks([&] { loop_mask.read(); }, nullptr);
  DFT_CHECK(loop.start_thread());
  loop.stop();
  loop.join();
  loop_mask.check();
  check_caller_unblocked();

  // The way counters.cpp starts the PAPI sampler thread.
  Mask thread_mask;
  std::thread sampler;
  {
    dftracer::AsyncSignalsBlocked blocked;
    sampler = std::thread([&] { thread_mask.read(); });
  }
  sampler.join();
  thread_mask.check();
  check_caller_unblocked();
  return 0;
}
