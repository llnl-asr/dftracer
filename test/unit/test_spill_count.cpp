// The count of spilled events in the segment: right to within a batch while
// threads spill, exact after a flush, a thread exit and finalize().

#include <dftracer/core/buffer/service_buffer_manager.h>
#include <dftracer/core/common/singleton.h>
#include <dftracer/service/pipeline/block_tracker.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "check.h"

using namespace dftracer;

namespace {
constexpr uint64_t kBatch = DFT_SHM_SPILL_COUNT_BATCH;

std::string segment_name() {
  return "/dftracer-test-spill-" + std::to_string(getpid());
}

std::string trace_name() { return "/tmp" + segment_name() + "-app.pfw.gz"; }

// At exit, because DFT_CHECK exits without running destructors.
void clean_up() {
  boost::interprocess::shared_memory_object::remove(segment_name().c_str());
  unlink(ServiceBufferManager::spill_file_for(trace_name()).c_str());
}

void log_events(ServiceBufferManager& buffer, uint64_t count) {
  for (uint64_t i = 0; i < count; ++i)
    buffer.log_data_event(static_cast<int>(i), "read", "POSIX",
                          TraceEventType::TRACE_TYPE_LIBC_IO, 1000 + i, 1,
                          nullptr, getpid(), 0);
}

// Logs as DFTLogger::log_site_service() does once the ring refused the event.
// Returns how many went straight to the spill file.
uint64_t log_site_events(ServiceBufferManager& buffer, uint64_t count) {
  static constexpr char kSize[] = "size";
  static const char site = 0;
  uint64_t direct = 0;
  for (uint64_t i = 0; i < count; ++i) {
    const EventDraft::Entry args[] = {
        EventDraft::entry(StaticKey{kSize}, i, MetadataType::MT_VALUE)};
    static const SiteInfo info = SiteInfo::of(
        &site, "site_read", "POSIX", TraceEventType::TRACE_TYPE_LIBC_IO, args);
    const SiteEvent e{&info, static_cast<int>(i), 1000 + i, 1, args, getpid(),
                      0};
    if (buffer.spill_site_event(e)) {
      ++direct;
      continue;
    }
    EventDraft draft;
    draft.set_site(&site);
    draft.append(args[0]);
    buffer.log_data_event(e.index, info.event_name, info.category, info.type,
                          e.start_time, e.duration, &draft, e.process_id, 0);
  }
  return direct;
}

// Valgrind runs one thread at a time, and one that never sleeps can keep the
// others from running.
void nap() { std::this_thread::sleep_for(std::chrono::microseconds(50)); }

uint64_t site_events_in_spill_file() {
  const std::string cmd =
      "gzip -dc " + ServiceBufferManager::spill_file_for(trace_name());
  FILE* in = popen(cmd.c_str(), "r");
  DFT_CHECK(in != nullptr);
  char line[4096];
  uint64_t found = 0;
  std::set<std::string> sizes;
  while (std::fgets(line, sizeof(line), in) != nullptr) {
    const char* size = std::strstr(line, "\"size\":");
    if (size == nullptr || !std::strstr(line, "\"site_read\"")) continue;
    ++found;
    sizes.emplace(size, std::strcspn(size, ",}"));
  }
  DFT_CHECK(pclose(in) == 0);
  DFT_CHECK(sizes.size() == found);
  return found;
}
}  // namespace

int main() {
  // A stuck wait ends the test, not the CI job. It takes seconds, also under
  // Valgrind.
  alarm(300);
  setenv("DFTRACER_ENABLE", "1", 1);
  setenv("DFTRACER_ENABLE_PC_MODE", "1", 1);
  setenv("DFTRACER_ENABLE_AGGREGATION", "0", 1);
  setenv("DFTRACER_SERVICE_SHM", segment_name().c_str(), 1);
  std::atexit(clean_up);

  // Nobody drains this ring, so once it is full every event spills.
  auto region = ipc::ShmRegion::create(segment_name(), 2, 4096);
  auto* header = region->ring().header();
  header->service_pid = getpid();
  header->state.store(SHM_SEGMENT_ACCEPTING, std::memory_order_release);
  std::string host = "host";
  auto buffer = Singleton<ServiceBufferManager>::get_instance();
  DFT_CHECK(buffer->initialize(trace_name().c_str(), host.data()) == 0);
  auto shared = [&] { return header->spilled.load(); };

  log_events(*buffer, 20 * kBatch);
  DFT_CHECK(buffer->spilled() > 2 * kBatch);
  DFT_CHECK(shared() <= buffer->spilled());
  DFT_CHECK(buffer->spilled() - shared() < kBatch);
  buffer->flush();
  DFT_CHECK(shared() == buffer->spilled());

  constexpr uint64_t kSiteEvents = 1000;
  uint64_t before = buffer->spilled();
  DFT_CHECK(log_site_events(*buffer, kSiteEvents) > kSiteEvents / 2);
  DFT_CHECK(buffer->spilled() == before + kSiteEvents);
  buffer->flush();
  DFT_CHECK(shared() == buffer->spilled());

  before = buffer->spilled();
  std::thread([&] { log_events(*buffer, kBatch / 2); }).join();
  DFT_CHECK(buffer->spilled() == before + kBatch / 2);
  DFT_CHECK(shared() == buffer->spilled());

  // A thread adds what it counted before it waits for room in the ring.
  before = shared();
  std::atomic<bool> sent{false};
  std::thread waiter([&] {
    log_events(*buffer, kBatch / 2);
    buffer->set_rank(1);
    sent = true;
  });
  while (shared() != before + kBatch / 2 && !sent) nap();
  const bool added_first = !sent;
  ipc::BlockTracker tracker(region->ring(), /*verify=*/true);
  uint64_t seq = 0;
  DFT_CHECK(tracker.poll(seq));
  tracker.release(seq);
  waiter.join();
  DFT_CHECK(added_first);

  // Threads that log across finalize() and are still alive after it.
  std::atomic<uint64_t> logging{0};
  std::atomic<uint64_t> stopped{0};
  std::atomic<bool> stop{false};
  std::atomic<bool> leave{false};
  std::vector<std::thread> threads;
  constexpr uint64_t kThreads = 4;
  for (uint64_t t = 0; t < kThreads; ++t)
    threads.emplace_back([&] {
      log_events(*buffer, kBatch + 1);
      ++logging;
      while (!stop) {
        for (int i = 0; i < 1000 && !stop; ++i) log_events(*buffer, 1);
        nap();
      }
      ++stopped;
      while (!leave) nap();
    });
  while (logging != kThreads) nap();
  // Once the threads have seen this, finalize() does not wait for room in the
  // ring for its GOODBYE.
  header->state.store(SHM_SEGMENT_DRAINING, std::memory_order_release);
  std::this_thread::sleep_for(
      std::chrono::nanoseconds(2 * DFT_SHM_LIVENESS_CHECK_NS));
  const int finalized = buffer->finalize(1, getpid());
  stop = true;
  while (stopped != kThreads) nap();
  const uint64_t alive_shared = shared();
  const uint64_t alive_spilled = buffer->spilled();
  leave = true;
  for (auto& t : threads) t.join();
  DFT_CHECK(finalized == 0);
  DFT_CHECK(alive_shared == alive_spilled);
  DFT_CHECK(shared() == buffer->spilled());
  DFT_CHECK(site_events_in_spill_file() == kSiteEvents);
  return 0;
}
