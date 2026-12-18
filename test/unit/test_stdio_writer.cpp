#include <dftracer/core/buffer/local_buffer_manager.h>
#include <dftracer/core/utils/configuration_manager.h>
#include <dftracer/core/writer/stdio_writer.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "test_files.h"

using dftracer::STDIOWriter;

namespace {

std::atomic<int> g_sigusr2_count{0};

void sigusr2_handler(int) {
  g_sigusr2_count.fetch_add(1, std::memory_order_relaxed);
}

void test_initialize_failure(const std::string& dir) {
  const std::string bad_path = dir + "/no_such_subdir/trace.pfw";
  STDIOWriter writer;
  DFT_CHECK(!writer.initialize(bad_path.c_str()));
  DFT_CHECK(writer.write("abc", 3, true) == 0);
  DFT_CHECK(!writer.flush());
  DFT_CHECK(!writer.finalize(1));
  DFT_CHECK(writer.finalize(1));
}

void test_keep_small_trace(const std::string& dir) {
  const std::string path = dir + "/small.pfw";
  STDIOWriter writer;
  DFT_CHECK(writer.initialize(path.c_str()));
  const std::string payload = "event1\n";
  DFT_CHECK(writer.write(payload.data(), payload.size(), true) ==
            payload.size());
  DFT_CHECK(writer.flush());
  DFT_CHECK(writer.finalize(1));

  struct stat st;
  DFT_CHECK(stat(path.c_str(), &st) == 0);
  DFT_CHECK(static_cast<size_t>(st.st_size) == payload.size());
  std::ifstream in(path, std::ios::binary);
  std::string got((std::istreambuf_iterator<char>(in)),
                  std::istreambuf_iterator<char>());
  DFT_CHECK(got == payload);
  unlink(path.c_str());
}

void test_delete_empty_file(const std::string& dir) {
  const std::string path = dir + "/empty.pfw";
  STDIOWriter writer;
  DFT_CHECK(writer.initialize(path.c_str()));
  DFT_CHECK(writer.finalize(10));

  struct stat st;
  DFT_CHECK(stat(path.c_str(), &st) != 0);
}

void test_write_eintr_retry(const std::string& dir) {
  const std::string fifo = dir + "/eintr.fifo";
  DFT_CHECK(mkfifo(fifo.c_str(), 0600) == 0);

  auto conf =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  conf->write_buffer_size = 4096;

  constexpr size_t kTotal = 256 * 1024;
  std::string expected(kTotal, '\0');
  for (size_t i = 0; i < kTotal; ++i)
    expected[i] = static_cast<char>('a' + (i % 26));

  int read_fd = open(fifo.c_str(), O_RDONLY | O_NONBLOCK);
  DFT_CHECK(read_fd >= 0);
  int flags = fcntl(read_fd, F_GETFL, 0);
  DFT_CHECK(fcntl(read_fd, F_SETFL, flags & ~O_NONBLOCK) == 0);

  STDIOWriter writer;
  DFT_CHECK(writer.initialize(fifo.c_str()));

  struct sigaction sa{};
  sa.sa_handler = sigusr2_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;  // Do not restart syscalls so write(2) returns EINTR.
  struct sigaction old_sa{};
  DFT_CHECK(sigaction(SIGUSR2, &sa, &old_sa) == 0);
  g_sigusr2_count.store(0, std::memory_order_relaxed);

  std::string received;
  received.reserve(kTotal);
  std::atomic<bool> writing{true};
  pthread_t writer_tid = pthread_self();

  std::thread reader([&] {
    char buf[512];
    while (received.size() < kTotal) {
      ssize_t n = read(read_fd, buf, sizeof(buf));
      if (n > 0) {
        received.append(buf, static_cast<size_t>(n));
        usleep(50);
      } else if (n == 0) {
        break;
      } else if (errno != EINTR) {
        break;
      }
    }
  });

  std::thread signaler([&] {
    while (writing.load(std::memory_order_relaxed)) {
      pthread_kill(writer_tid, SIGUSR2);
      usleep(200);
    }
  });

  const size_t written = writer.write(expected.data(), expected.size(), true);
  const bool flushed = writer.flush();
  writing.store(false, std::memory_order_relaxed);

  signaler.join();
  reader.join();
  close(read_fd);
  DFT_CHECK(writer.finalize(1));
  sigaction(SIGUSR2, &old_sa, nullptr);
  unlink(fifo.c_str());

  DFT_CHECK(g_sigusr2_count.load(std::memory_order_relaxed) > 0);
  DFT_CHECK(written == kTotal);
  DFT_CHECK(flushed);
  DFT_CHECK(received == expected);
}

void test_write_error_dev_full() {
  if (access("/dev/full", W_OK) != 0) return;
  auto conf =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  conf->write_buffer_size = 4096;

  STDIOWriter writer;
  DFT_CHECK(writer.initialize("/dev/full"));
  std::string payload(128 * 1024, 'x');
  const size_t written = writer.write(payload.data(), payload.size(), true);
  DFT_CHECK(written < payload.size());
  DFT_CHECK(!writer.finalize(1));
}

// A manager that logged nothing writes no empty gzip member, so its trace
// stays 0 bytes and finalize deletes it.
void test_manager_without_events(const std::string& dir) {
  const std::string path = dir + "/no_events.pfw.gz";
  char host[] = "host";
  dftracer::LocalBufferManager manager;
  DFT_CHECK(manager.initialize(path.c_str(), host) == 0);
  manager.flush();
  DFT_CHECK(manager.finalize(1, static_cast<ProcessID>(getpid())) == 0);

  struct stat st;
  DFT_CHECK(stat(path.c_str(), &st) != 0);
}

// A write cut short by the file size limit is cut off the file, so the
// next member starts right after the last whole one.
void test_partial_write_rolled_back(const std::string& dir) {
  const std::string path = dir + "/partial.pfw";
  struct rlimit old_limit;
  DFT_CHECK(getrlimit(RLIMIT_FSIZE, &old_limit) == 0);
  signal(SIGXFSZ, SIG_IGN);
  STDIOWriter writer;
  DFT_CHECK(writer.initialize(path.c_str()));
  const std::string first(64, 'a');
  DFT_CHECK(writer.write(first.data(), first.size(), true) == first.size());

  // Kept to one write: the limit also cuts valgrind's own log file.
  struct rlimit limit = old_limit;
  limit.rlim_cur = 100;
  DFT_CHECK(setrlimit(RLIMIT_FSIZE, &limit) == 0);
  const std::string cut(64, 'b');
  DFT_CHECK(writer.write(cut.data(), cut.size(), true) == 0);
  DFT_CHECK(setrlimit(RLIMIT_FSIZE, &old_limit) == 0);
  signal(SIGXFSZ, SIG_DFL);

  const std::string last(16, 'c');
  DFT_CHECK(writer.write(last.data(), last.size(), true) == last.size());
  writer.finalize(1);
  std::ifstream in(path, std::ios::binary);
  std::string got((std::istreambuf_iterator<char>(in)),
                  std::istreambuf_iterator<char>());
  DFT_CHECK(got == first + last);
  unlink(path.c_str());
}

// Valgrind reports the buffers if the destructor leaves them.
void test_manager_destroyed_without_finalize(const std::string& dir) {
  const std::string path = dir + "/no_finalize.pfw.gz";
  char host[] = "host";
  {
    dftracer::LocalBufferManager manager;
    DFT_CHECK(manager.initialize(path.c_str(), host) == 0);
    DFT_CHECK(manager.log_data_event(1, "lost", "cat", TRACE_TYPE_C_APP, 10, 1,
                                     nullptr, getpid(), 1));
  }
  dftracer::Singleton<dftracer::STDIOWriter>::get_instance()->finalize(1);
  unlink(path.c_str());
}

}  // namespace

int main() {
  const std::string dir = make_temp_dir("dftracer_stdio_writer_");
  test_initialize_failure(dir);
  test_keep_small_trace(dir);
  test_delete_empty_file(dir);
  test_write_eintr_retry(dir);
  test_write_error_dev_full();
  test_partial_write_rolled_back(dir);
  test_manager_without_events(dir);
  test_manager_destroyed_without_finalize(dir);
  rmdir(dir.c_str());
  std::printf("test_stdio_writer passed\n");
  return 0;
}
