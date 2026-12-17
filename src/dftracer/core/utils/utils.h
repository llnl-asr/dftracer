//
// Created by haridev on 8/23/23.
//

#ifndef DFTRACER_UTILS_H
#define DFTRACER_UTILS_H

#include <dftracer/core/common/logging.h>
#include <dftracer/core/common/singleton.h>
#include <dftracer/core/common/tracer_scope.h>
#include <dftracer/core/utils/posix_bypass.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iostream>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// Waits a short time if another thread runs the last finalize, so it can
// write the trace.
void dft_finalize(bool force = false);
// Write out everything buffered so far, without stopping tracing.
void dft_flush();

// warn_unused_result is not silenced by a (void) cast; assigning the result
// is. These are crash-handler writes with nothing useful to do on failure.
#define DFTRACER_IGNORE_RESULT(expr) \
  do {                               \
    auto _dft_ignored = (expr);      \
    (void)_dft_ignored;              \
  } while (0)

// Finalize from a signal or terminate handler on the thread that got it. If
// that thread was inside dftracer (TracerScope), it may hold a buffer lock
// that finalize needs, so the trace is left unfinished instead of hanging.
// sig, when not 0, is logged before finalize.
inline void dftracer_finalize_in_handler(int sig = 0) {
  if (dftracer::in_tracer()) {
    // write(2), not stdio: the interrupted call may hold the stderr lock.
    const char msg[] =
        "[DFTRACER] signal inside a dftracer call: trace not finalized\n";
    DFTRACER_IGNORE_RESULT(dftracer::POSIXBypass::get_instance().write(
        STDERR_FILENO, msg, sizeof(msg) - 1));
    return;
  }
  if (sig != 0) DFTRACER_LOG_ERROR("signal caught %d", sig);
  dft_finalize(true);
}

// Shared helper: dump backtrace to stderr and flush.  Safe to call from
// both signal handlers (uses async-signal-safe backtrace_symbols_fd) and
// from C++ terminate handlers.
inline void dftracer_dump_stack() {  // GCOVR_EXCL_START
  const int STACK_SIZE = 40;
  void* buffer[STACK_SIZE];
  int nptrs = backtrace(buffer, STACK_SIZE);
  // Through the bypass: the traced write and fsync log and may allocate.
  auto& posix = dftracer::POSIXBypass::get_instance();
  const char hdr[] = "=== DFTRACER STACK TRACE ===\n";
  DFTRACER_IGNORE_RESULT(posix.write(STDERR_FILENO, hdr, sizeof(hdr) - 1));
  backtrace_symbols_fd(buffer, nptrs, STDERR_FILENO);
  const char ftr[] = "=== END STACK TRACE ===\n";
  DFTRACER_IGNORE_RESULT(posix.write(STDERR_FILENO, ftr, sizeof(ftr) - 1));
  // fsync so the FD buffer is flushed to the OS before we die
  DFTRACER_IGNORE_RESULT(posix.fsync(STDERR_FILENO));
}  // GCOVR_EXCL_STOP

// C++ terminate handler: catches any unhandled exception, prints its
// message (if available) and a stack trace, then exits.
inline void dftracer_terminate_handler() {  // GCOVR_EXCL_START
  const char msg[] = "[DFTRACER] unhandled exception — dumping stack trace\n";
  DFTRACER_IGNORE_RESULT(write(STDERR_FILENO, msg, sizeof(msg) - 1));
  // Try to extract the exception message
  try {
    auto eptr = std::current_exception();
    if (eptr) std::rethrow_exception(eptr);
  } catch (const std::exception& e) {
    const char* what = e.what();
    const char pfx[] = "[DFTRACER] exception: ";
    DFTRACER_IGNORE_RESULT(write(STDERR_FILENO, pfx, sizeof(pfx) - 1));
    DFTRACER_IGNORE_RESULT(write(STDERR_FILENO, what, strlen(what)));
    DFTRACER_IGNORE_RESULT(write(STDERR_FILENO, "\n", 1));
  } catch (...) {
    const char unk[] = "[DFTRACER] exception: (unknown type)\n";
    DFTRACER_IGNORE_RESULT(write(STDERR_FILENO, unk, sizeof(unk) - 1));
  }
  dftracer_dump_stack();
  dftracer_finalize_in_handler();
  fflush(stderr);
  _Exit(1);
}  // GCOVR_EXCL_STOP

inline void set_terminate_handler() {  // GCOVR_EXCL_START
  std::set_terminate(dftracer_terminate_handler);
}  // GCOVR_EXCL_STOP

// Re-raise sig with default disposition so the process exits with the
// correct signal status (visible to waitpid/shell $?).
inline void dftracer_reraise(int sig) {  // GCOVR_EXCL_START
  struct sigaction sa_dfl;
  sa_dfl.sa_handler = SIG_DFL;
  sigemptyset(&sa_dfl.sa_mask);
  sa_dfl.sa_flags = 0;
  sigaction(sig, &sa_dfl, nullptr);
  // No fflush(stderr): the interrupted call may hold its lock.
  // A handler runs with its own signal blocked, so raise() alone would wait.
  sigset_t one;
  sigemptyset(&one);
  sigaddset(&one, sig);
  pthread_sigmask(SIG_UNBLOCK, &one, nullptr);
  raise(sig);
  // If raise somehow returns, fall back to _Exit so we always die.
  _Exit(128 + sig);
}  // GCOVR_EXCL_STOP

// A signal that ends the run (SIGINT, SIGTERM, SIGHUP, SIGUSR1) is finalized
// on a thread of its own, not in the handler: the handler can interrupt a
// thread that holds a tracer lock which finalize then waits for forever.
// The handler only writes the signal to a pipe and returns.
inline int dftracer_teardown_pipe[2] = {-1, -1};
// The process the teardown thread runs in. A fork child has no such thread
// until set_signal() runs in it, so it finalizes in the handler.
inline std::atomic<pid_t> dftracer_teardown_pid{0};
inline std::atomic<bool> dftracer_teardown_requested{false};

inline bool dftracer_is_teardown_signal(int sig) {
  return sig == SIGINT || sig == SIGTERM || sig == SIGHUP || sig == SIGUSR1;
}

inline void* dftracer_teardown_main(void*) {  // GCOVR_EXCL_START
  dftracer::TracerScope scope;
  int sig = 0;
  ssize_t n;
  do {
    n = dftracer::POSIXBypass::get_instance().read(dftracer_teardown_pipe[0],
                                                   &sig, sizeof(sig));
  } while (n < 0 && errno == EINTR);
  if (n != static_cast<ssize_t>(sizeof(sig))) return nullptr;
  DFTRACER_LOG_ERROR("signal caught %d", sig);
  dft_finalize(true);
  dftracer_reraise(sig);
  return nullptr;
}  // GCOVR_EXCL_STOP

inline void dftracer_close_teardown_pipe() {
  for (int& fd : dftracer_teardown_pipe) {
    if (fd >= 0) dftracer::POSIXBypass::get_instance().close(fd);
    fd = -1;
  }
}

inline void dftracer_start_teardown_thread() {
  dftracer::TracerScope scope;
  const pid_t pid = getpid();
  if (dftracer_teardown_pid.load() == pid) return;
  // A fork child's inherited pipe still wakes the parent's thread.
  dftracer_close_teardown_pipe();
  if (pipe(dftracer_teardown_pipe) != 0) {
    dftracer_teardown_pipe[0] = dftracer_teardown_pipe[1] = -1;
    return;
  }
  for (int fd : dftracer_teardown_pipe) fcntl(fd, F_SETFD, FD_CLOEXEC);
  dftracer_teardown_requested.store(false);
  pthread_t tid;
  bool started;
  {
    dftracer::AsyncSignalsBlocked blocked;
    started =
        pthread_create(&tid, nullptr, &dftracer_teardown_main, nullptr) == 0;
  }
  if (!started) {
    dftracer_close_teardown_pipe();
    return;
  }
  pthread_detach(tid);
  dftracer_teardown_pid.store(pid);
}

// True when the teardown thread takes sig. A repeat of the signal while it
// runs is dropped, so a second SIGTERM does not cut the trace short.
inline bool dftracer_hand_off_signal(int sig) {  // GCOVR_EXCL_START
  if (!dftracer_is_teardown_signal(sig) ||
      dftracer_teardown_pid.load() != getpid())
    return false;
  if (dftracer_teardown_requested.exchange(true)) return true;
  const int saved_errno = errno;
  ssize_t n;
  do {
    n = dftracer::POSIXBypass::get_instance().write(dftracer_teardown_pipe[1],
                                                    &sig, sizeof(sig));
  } while (n < 0 && errno == EINTR);
  errno = saved_errno;
  return n == static_cast<ssize_t>(sizeof(sig));
}  // GCOVR_EXCL_STOP

// The hand-off comes first, and no logging before the in-dftracer check in
// dftracer_finalize_in_handler: logging takes locks.
inline void signal_handler(int sig) {  // GCOVR_EXCL_START
  if (dftracer_hand_off_signal(sig)) return;
  // A fault's stack comes BEFORE finalize: if the heap is corrupted (e.g.
  // SIGABRT from free/malloc), dft_finalize() may re-abort. backtrace() is
  // warmed up in set_signal(), so it takes no loader lock here.
  if (!dftracer_is_teardown_signal(sig)) dftracer_dump_stack();
  dftracer_finalize_in_handler(sig);
  dftracer_reraise(sig);
}  // GCOVR_EXCL_STOP

inline void signal_handler_simple(int sig) {  // GCOVR_EXCL_START
  if (dftracer_hand_off_signal(sig)) return;
  dftracer_finalize_in_handler(sig);
  dftracer_reraise(sig);
}

inline void set_signal(bool debug_symbols = true) {
  DFTRACER_LOG_DEBUG("set_signal");
  // Resolved now: a handler's first loss log or backtrace() must not load
  // anything.
  (void)dftracer_logging_real_fprintf();
  (void)dftracer_logging_real_vsnprintf();
  dftracer::POSIXBypass::get_instance().initialize();
  {
    void* frame[1];
    (void)backtrace(frame, 1);
  }
  set_terminate_handler();
  dftracer_start_teardown_thread();
  struct sigaction sa;
  if (debug_symbols)
    sa.sa_handler = signal_handler;
  else
    sa.sa_handler = signal_handler_simple;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGUSR1, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
  sigaction(SIGHUP, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
}  // GCOVR_EXCL_STOP

class Trie {
 private:
  // create structure of TrieNode
  static const int MAX_INDEX = 256;
  struct TrieNode {
    bool end;
    TrieNode* child[MAX_INDEX];
    TrieNode() {
      DFTRACER_LOG_DEBUG("TrieNode.TrieNode");
      end = false;
      for (int i = 0; i < MAX_INDEX; i++) {
        child[i] = nullptr;
      }
    }
  };
  TrieNode* inclusion_prefix;
  TrieNode* exclusion_prefix;

  void insert(TrieNode* root, const char* word, unsigned long n,
              bool reverse = false) {
    DFTRACER_LOG_DEBUG("Trie.insert inserting string %s with size %d", word, n);
    TrieNode* curr = root;
    unsigned long start = 0, end = n, inc = 1;
    if (reverse) start = n - 1, end = -1, inc = -1;
    for (unsigned long i = start; i != end; i += inc) {
      int idx = get_id(word[i]);
      if (curr->child[idx] == nullptr) {
        curr->child[idx] = new TrieNode();
      }
      curr = curr->child[idx];
    }
    curr->end = true;
  }
  bool startsWith(TrieNode* root, const char* prefix, unsigned long n,
                  bool reverse = false) {
    DFTRACER_LOG_DEBUG("Trie.startsWith");
    TrieNode* curr = root;
    if (curr == nullptr || curr->end) return false;
    unsigned long start = 0, end = n, inc = 1;
    if (reverse) start = n - 1, end = -1, inc = -1;
    for (unsigned long i = start; i != end; i += inc) {
      int idx = get_id(prefix[i]);
      if (curr->child[idx] == nullptr) return curr->end;
      curr = curr->child[idx];
    }
    return curr->end;
  }

 public:
  Trie() {
    DFTRACER_LOG_DEBUG("Trie.Trie We have %d child in prefix tree", MAX_INDEX);
    inclusion_prefix = new TrieNode();
    exclusion_prefix = new TrieNode();
  }

  inline int get_id(char c) {
    const auto uc = static_cast<unsigned char>(c);
    DFTRACER_LOG_DEBUG("Trie.get_id for %u", static_cast<unsigned int>(uc));
    return static_cast<int>(uc);
  }

  void include(const char* word, unsigned long n) {
    DFTRACER_LOG_DEBUG("Trie.include");
    if (inclusion_prefix == nullptr) return;
    insert(inclusion_prefix, word, n, false);
  }
  void exclude(const char* word, unsigned long n) {
    DFTRACER_LOG_DEBUG("Trie.exclude");
    if (exclusion_prefix == nullptr) return;
    insert(exclusion_prefix, word, n, false);
  }
  void include_reverse(const char* word, unsigned long n) {
    DFTRACER_LOG_DEBUG("Trie.include_reverse");
    if (inclusion_prefix == nullptr) return;
    insert(inclusion_prefix, word, n, true);
  }
  void exclude_reverse(const char* word, unsigned long n) {
    DFTRACER_LOG_DEBUG("Trie.exclude_reverse");
    if (exclusion_prefix == nullptr) return;
    insert(exclusion_prefix, word, n, true);
  }
  bool is_included(const char* word, unsigned long n, bool reverse = false) {
    DFTRACER_LOG_DEBUG("Trie.is_included");
    if (inclusion_prefix == nullptr) return false;
    return startsWith(inclusion_prefix, word, n, reverse);
  }
  bool is_excluded(const char* word, unsigned long n, bool reverse = false) {
    DFTRACER_LOG_DEBUG("Trie.is_excluded");
    if (exclusion_prefix == nullptr) return false;
    return startsWith(exclusion_prefix, word, n, reverse);
  }
  void finalize_root(TrieNode* node) {
    DFTRACER_LOG_DEBUG("Trie.finalize_root");
    if (node != nullptr) {
      for (unsigned long i = 0; i < MAX_INDEX; i++) {
        if (node->child[i] != nullptr) {
          finalize_root(node->child[i]);
          node->child[i] = nullptr;
        }
      }
      delete (node);
    }
  }

  void finalize() {
    DFTRACER_LOG_DEBUG("Finalizing Trie");
    if (inclusion_prefix != nullptr) {
      finalize_root(inclusion_prefix);
      inclusion_prefix = nullptr;
    }
    if (exclusion_prefix != nullptr) {
      finalize_root(exclusion_prefix);
      exclusion_prefix = nullptr;
    }
  }
};

const int MAX_PREFIX = 128;
const int MAX_EXT = 4;

inline std::vector<std::string> split(std::string str, char delimiter) {
  DFTRACER_LOG_DEBUG("split");
  std::vector<std::string> res;
  if (str.find(delimiter) == std::string::npos) {
    res.push_back(str);
  } else {
    size_t first;
    size_t last = 0;
    while ((first = str.find_first_not_of(delimiter, last)) !=
           std::string::npos) {
      last = str.find(delimiter, first);
      res.push_back(str.substr(first, last - first));
    }
  }
  return res;
}

inline std::string get_filename(int fd) {
  DFTRACER_LOG_DEBUG("get_filename");
  char proclnk[PATH_MAX];
  char filename[PATH_MAX];
  dftracer_logging_real_snprintf()(proclnk, PATH_MAX, "/proc/self/fd/%d", fd);
  size_t r = dftracer::POSIXBypass::get_instance().readlink(proclnk, filename,
                                                            PATH_MAX);
  filename[r] = '\0';
  return filename;
}

// Joins a relative path to the cwd and drops "." and ".." by text, so it
// matches the data dir prefixes. realpath would fail for a file that
// open(O_CREAT) has not made yet. The cwd is read each time because libc can
// chdir without a wrapper (nftw with FTW_CHDIR). Valid until the next call.
inline const char* absolute_path(const char* filename) {
  if (filename == nullptr || filename[0] == '/' || filename[0] == '\0')
    return filename;
  static thread_local char buf[PATH_MAX];
  if (dftracer::POSIXBypass::get_instance().getcwd(buf, PATH_MAX) == nullptr)
    return filename;
  size_t len = strlen(buf);
  if (len == 1) len = 0;  // "/" is the root; every part adds its own '/'.
  const char* p = filename;
  while (*p != '\0') {
    const char* end = strchr(p, '/');
    size_t n = end == nullptr ? strlen(p) : static_cast<size_t>(end - p);
    if (n == 2 && p[0] == '.' && p[1] == '.') {
      while (len > 0 && buf[len - 1] != '/') --len;
      if (len > 0) --len;
    } else if (n > 0 && !(n == 1 && p[0] == '.')) {
      if (len + 1 + n >= PATH_MAX) return filename;
      buf[len++] = '/';
      memcpy(buf + len, p, n);
      len += n;
    }
    p += n;
    if (*p == '/') ++p;
  }
  if (len == 0) buf[len++] = '/';
  buf[len] = '\0';
  return buf;
}

inline const char* is_traced_common(const char* filename, const char* func) {
  DFTRACER_LOG_DEBUG("is_traced_common");
  auto tri_ptr = dftracer::Singleton<Trie>::get_instance();
  if (tri_ptr == nullptr) return nullptr;
  auto file_len = strlen(filename);
  if (file_len == 0) return nullptr;
  if (tri_ptr->is_excluded(filename, file_len, true)) return nullptr;
  bool is_traced = tri_ptr->is_included(filename, file_len);
  if (!is_traced) {
    DFTRACER_LOG_DEBUG(
        "Profiler Intercepted POSIX not tracing file %s for func %s", filename,
        func);
    return nullptr;
  }
  DFTRACER_LOG_INFO("Profiler Intercepted POSIX tracing file %s for func %s",
                    filename, func);
  return filename;
}

#endif  // DFTRACER_UTILS_H
