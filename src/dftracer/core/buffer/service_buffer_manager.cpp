#include <dftracer/core/buffer/compact_event.h>
#include <dftracer/core/buffer/service_buffer_manager.h>
#include <dftracer/core/common/event_draft.h>
#include <dftracer/core/common/event_types.h>
#include <dftracer/core/common/logging.h>
#include <dftracer/core/common/profiler.h>
#include <dftracer/core/common/singleton.h>
#include <dftracer/core/df_logger.h>
#include <dftracer/core/utils/configuration_manager.h>
#include <dftracer/core/utils/posix_bypass.h>
#include <fcntl.h>
#include <linux/membarrier.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>

template <>
std::shared_ptr<dftracer::ServiceBufferManager>
    dftracer::Singleton<dftracer::ServiceBufferManager>::instance = nullptr;
template <>
bool dftracer::Singleton<
    dftracer::ServiceBufferManager>::stop_creating_instances = false;

namespace dftracer {

/**
 * The calling thread's slot. Its destructor runs at thread exit and publishes
 * whatever block the thread still holds, so a worker that logs and exits never
 * strands its last events.
 */
struct ServiceBufferManager::ThreadRef {
  ServiceBufferManager* owner = nullptr;
  std::shared_ptr<Slot> slot;

  ~ThreadRef() {
    tl_slot = nullptr;
    tl_exited = true;
    if (owner == nullptr || slot == nullptr) return;
    Slot* s = slot.get();
    if (!owner->enter(s)) return;  // abandoned across fork()
    if (s->producer) s->producer->flush();
    owner->publish_spills(s);
    // Without membarrier the dead mark is what leaves the slot.
    s->state.store(SHM_SLOT_DEAD, std::memory_order_release);
    if (owner->fenced_) owner->leave(s);
    std::lock_guard<std::mutex> lock(owner->slots_mtx_);
    owner->retired_pushed_.fetch_add(s->pushed.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
    owner->retired_spilled_.fetch_add(
        s->spilled.load(std::memory_order_relaxed), std::memory_order_relaxed);
    auto& slots = owner->slots_;
    slots.erase(std::remove(slots.begin(), slots.end(), slot), slots.end());
  }
};

thread_local ServiceBufferManager::ThreadRef ServiceBufferManager::tl_ref;
thread_local bool ServiceBufferManager::tl_exited = false;
thread_local ServiceBufferManager::Slot* ServiceBufferManager::tl_slot =
    nullptr;

ServiceBufferManager::ServiceBufferManager() {}

ServiceBufferManager::~ServiceBufferManager() {}

std::shared_ptr<ServiceBufferManager::Slot>
ServiceBufferManager::create_slot() {
  auto slot = std::make_shared<Slot>();
  slot->generation = generation_.load(std::memory_order_acquire);
  // Once per thread: the service keeps one aggregation lane per producer
  // thread, keyed by this id.
  slot->tid = static_cast<ThreadID>(syscall(SYS_gettid));
  slot->producer = std::make_unique<ipc::RingProducer>(
      region_->ring(), static_cast<uint32_t>(owner_pid_),
      static_cast<uint32_t>(slot->tid));
  // Encoded into as a buffer (ByteWriter::Buffer): sized once, grown only
  // for a record larger than it.
  slot->scratch.resize(4096);
  slot->encoder = std::make_unique<compact::Encoder>();
  std::lock_guard<std::mutex> lock(slots_mtx_);
  slots_.push_back(slot);
  return slot;
}

ServiceBufferManager::Slot* ServiceBufferManager::register_slot() {
  tl_ref.owner = this;
  tl_ref.slot = create_slot();
  tl_slot = tl_ref.slot.get();
  return tl_slot;
}

inline __attribute__((always_inline)) ServiceBufferManager::Slot*
ServiceBufferManager::acquire_slot() {
  Slot* fast = tl_slot;
  if (__builtin_expect(
          fast != nullptr &&
              fast->generation == generation_.load(std::memory_order_relaxed),
          1)) {
    enter(fast);
    return fast;
  }
  return acquire_slot_slow();
}

ServiceBufferManager::Slot* ServiceBufferManager::acquire_slot_slow() {
  if (tl_exited) {
    // This thread's slot is gone; tl_ref must not be touched again.
    orphan_mtx_.lock();
    if (orphan_ == nullptr ||
        orphan_->generation != generation_.load(std::memory_order_relaxed)) {
      orphan_ = create_slot();
      orphan_->orphan = true;
    }
    Slot* s = orphan_.get();
    enter(s);
    return s;
  }
  Slot* s = tl_ref.slot.get();
  if (s == nullptr ||
      s->generation != generation_.load(std::memory_order_relaxed)) {
    s = register_slot();
  }
  enter(s);
  return s;
}

inline __attribute__((always_inline)) void ServiceBufferManager::release_slot(
    Slot* slot) {
  leave(slot);
  if (slot->orphan) orphan_mtx_.unlock();
}

// Only the slot's thread enters it, once per event, and another thread claims
// it only to flush at the end. So the entering side does plain stores, and the
// claiming side makes them visible with membarrier() before it reads `busy`.
inline __attribute__((always_inline)) bool ServiceBufferManager::enter(
    Slot* s) {
  if (!fenced_) {
    uint32_t expected = SHM_SLOT_IDLE;
    while (!s->state.compare_exchange_weak(expected, SHM_SLOT_BUSY,
                                           std::memory_order_acquire,
                                           std::memory_order_relaxed)) {
      if (expected == SHM_SLOT_DEAD) return false;
      expected = SHM_SLOT_IDLE;
      ipc::cpu_relax();
    }
    return true;
  }
  if (s->state.load(std::memory_order_relaxed) == SHM_SLOT_DEAD) return false;
  for (;;) {
    s->busy.store(1, std::memory_order_relaxed);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    if (s->claim.load(std::memory_order_acquire) == 0) return true;
    s->busy.store(0, std::memory_order_release);
    while (s->claim.load(std::memory_order_acquire) != 0) ipc::cpu_relax();
  }
}

inline __attribute__((always_inline)) void ServiceBufferManager::leave(
    Slot* s) {
  if (!fenced_) {
    s->state.store(SHM_SLOT_IDLE, std::memory_order_release);
    return;
  }
  s->busy.store(0, std::memory_order_release);
}

bool ServiceBufferManager::claim(Slot* s, uint64_t deadline_ns) {
  if (fenced_) {
    s->claim.store(1, std::memory_order_relaxed);
    return await_claim(s, fence_all(), deadline_ns);
  }
  uint32_t expected = SHM_SLOT_IDLE;
  while (!s->state.compare_exchange_weak(expected, SHM_SLOT_BUSY,
                                         std::memory_order_acquire,
                                         std::memory_order_relaxed)) {
    if (expected == SHM_SLOT_DEAD || ipc::monotonic_ns() >= deadline_ns)
      return false;
    expected = SHM_SLOT_IDLE;
    ipc::cpu_relax();
  }
  return true;
}

bool ServiceBufferManager::fence_all() {
  return syscall(SYS_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0, 0) == 0;
}

// Unless every thread has passed a full barrier (`fenced`), `busy` may still
// read 0 while the slot's thread is inside: then leave the slot alone.
bool ServiceBufferManager::await_claim(Slot* s, bool fenced,
                                       uint64_t deadline_ns) {
  bool ok = fenced;
  while (ok && s->busy.load(std::memory_order_acquire) != 0) {
    if (ipc::monotonic_ns() >= deadline_ns) ok = false;
    ipc::cpu_relax();
  }
  if (ok && s->state.load(std::memory_order_acquire) != SHM_SLOT_DEAD)
    return true;
  s->claim.store(0, std::memory_order_release);
  return false;
}

void ServiceBufferManager::unclaim(Slot* s) {
  if (!fenced_) {
    s->state.store(SHM_SLOT_IDLE, std::memory_order_release);
    return;
  }
  s->claim.store(0, std::memory_order_release);
}

bool ServiceBufferManager::push(Slot* slot, ShmRecordKind kind, size_t bytes,
                                uint64_t wait_ns) {
  ipc::RingProducer& producer = *slot->producer;
  ipc::Reservation r;
  auto result = producer.try_reserve(bytes, kind, r);
  if (result == ipc::RingProducer::Result::FULL && wait_ns != 0) {
    // flush_all() may not wait as long for this slot as this for the ring.
    publish_spills(slot);
    result = producer.reserve(bytes, kind, r, wait_ns);
  }
  if (result != ipc::RingProducer::Result::OK) return false;
  std::memcpy(r.payload, slot->scratch.data(), bytes);
  producer.commit(r);
  slot->count_push();
  return true;
}

// Once a thread found the ring full it spills, in-process, without encoding
// for the ring, until it is time to try the ring again.
inline __attribute__((always_inline)) bool ServiceBufferManager::spilling(
    Slot* slot) {
  if (slot->spill_until_ns == 0) return false;
  if (ipc::monotonic_ns() < slot->spill_until_ns) return true;
  slot->spill_until_ns = 0;
  return false;
}

inline __attribute__((always_inline)) bool ServiceBufferManager::alive(
    Slot* slot, TimeResolution now) {
  if (service_gone_.load(std::memory_order_relaxed)) return false;
  if (slot->alive_skip != 0 && now - slot->alive_at < liveness_units_) {
    --slot->alive_skip;
    return true;
  }
  slot->alive_skip = DFT_SHM_LIVENESS_EVERY - 1;
  slot->alive_at = now;
  return service_alive();
}

bool ServiceBufferManager::service_alive() {
  if (service_gone_.load(std::memory_order_relaxed)) return false;
  // Asked on every event, to look every DFT_SHM_LIVENESS_CHECK_NS: the coarse
  // clock (a read of the vDSO page) is plenty for that and cheaper than
  // CLOCK_MONOTONIC.
  const uint64_t now = ipc::monotonic_coarse_ns();
  uint64_t last = liveness_checked_ns_.load(std::memory_order_relaxed);
  if (now - last < DFT_SHM_LIVENESS_CHECK_NS) return true;
  // One thread checks; the others carry on until it has.
  if (!liveness_checked_ns_.compare_exchange_strong(last, now,
                                                    std::memory_order_relaxed))
    return true;
  auto* header = region_->ring().header();
  const pid_t service = static_cast<pid_t>(header->service_pid);
  const bool accepting =
      header->state.load(std::memory_order_acquire) == SHM_SEGMENT_ACCEPTING;
  const bool running = service <= 0 || kill(service, 0) == 0 || errno == EPERM;
  if (accepting && running) return true;
  service_gone_.store(true, std::memory_order_relaxed);
  std::fprintf(stderr,
               "[DFTRACER] producer/consumer mode: pid %d: dftracer_service "
               "(pid %d) %s; events go to %s from now on\n",
               owner_pid_, static_cast<int>(service),
               running ? "is no longer accepting events" : "is gone",
               spill_file_.c_str());
  return false;
}

template <typename Encode>
bool ServiceBufferManager::emit(ShmRecordKind kind, Encode&& encode) {
  if (region_ == nullptr) return false;
  // Profiled as: store = getting the slot, reserving and publishing the
  // record; serialization = the binary encoding in between.
  DFTRACER_PROFILE_BEGIN(store_frame);
  Slot* slot = acquire_slot();
  if (!service_alive() || spilling(slot)) {
    release_slot(slot);
    return false;
  }
  bool pushed = false;
  // Straight into the ring: reserve what the block has left, encode into it,
  // and commit what the record took. A record that does not fit there ends
  // up in the scratch buffer and is pushed from it, as when the ring is full.
  ipc::Reservation r;
  size_t capacity = 0;
  if (slot->producer->try_reserve_upto(
          DFT_SHM_DIRECT_MIN_BYTES, DFT_SHM_MAX_RECORD_LENGTH, kind, r,
          capacity) == ipc::RingProducer::Result::OK) {
    // Interned against the strings already in this block. A record that does
    // not fit gives its ids back and is written again, plain, from scratch:
    // push() may put it in another block.
    slot->intern.begin(slot->producer->block_serial());
    const uint16_t mark = slot->intern.mark();
    size_t bytes = 0;
    bool moved = false;
    {
      DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(SERIALIZATION));
      ipc::ByteWriter writer(r.payload, capacity, slot->scratch, &slot->intern);
      encode(writer);
      bytes = writer.size();
      moved = writer.moved();
    }
    if (!moved) {
      slot->producer->commit(r, bytes);
      slot->pushed.store(slot->pushed.load(std::memory_order_relaxed) + 1,
                         std::memory_order_relaxed);
      pushed = true;
    } else {
      slot->producer->cancel(r);
      slot->intern.rollback(mark);
      {
        DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(SERIALIZATION));
        ipc::ByteWriter writer(slot->scratch, ipc::ByteWriter::Buffer{});
        encode(writer);
        bytes = writer.size();
      }
      pushed = push(slot, kind, bytes, full_wait_ns_);
    }
  } else {
    size_t bytes = 0;
    {
      DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(SERIALIZATION));
      ipc::ByteWriter writer(slot->scratch, ipc::ByteWriter::Buffer{});
      encode(writer);
      bytes = writer.size();
    }
    pushed = push(slot, kind, bytes, full_wait_ns_);
  }
  if (!pushed)
    slot->spill_until_ns = ipc::monotonic_ns() + DFT_SHM_SPILL_RETRY_NS;
  release_slot(slot);
  DFTRACER_PROFILE_END(store_frame, DFTRACER_PROFILE_PHASE(STORE), true);
  return pushed;
}

bool ServiceBufferManager::emit_compact(
    int index, std::string_view event_name, std::string_view category,
    TraceEventType type, TimeResolution start_time, TimeResolution duration,
    const dftracer::EventDraft* args, ProcessID process_id, ThreadID tid,
    uint8_t flags) {
  if (region_ == nullptr) return false;
  const size_t bound = compact::Encoder::bound(event_name, category, args);
  if (bound + sizeof(ipc::RecordHeader) > DFT_SHM_MAX_RECORD_LENGTH)
    return false;
  DFTRACER_PROFILE_BEGIN(store_frame);
  Slot* slot = acquire_slot();
  if (!alive(slot, start_time) || spilling(slot)) {
    release_slot(slot);
    return false;
  }
  ipc::RingProducer& producer = *slot->producer;
  ipc::Reservation r;
  size_t capacity = 0;
  bool pushed = false;
  // A block with less than `bound` left is published, so the event is
  // encoded once, into the block whose earlier records it refers to.
  if (producer.try_reserve_upto(bound, bound + DFT_SHM_RECORD_ALIGN,
                                SHM_KIND_COMPACT, r,
                                capacity) == ipc::RingProducer::Result::OK) {
    if (capacity < bound) {
      producer.cancel(r);
    } else {
      if (slot->encoder_block != producer.block_serial()) {
        slot->encoder->reset();
        slot->encoder_block = producer.block_serial();
      }
      size_t bytes;
      {
        DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(SERIALIZATION));
        bytes = slot->encoder->event(r.payload, index, event_name, category,
                                     type, start_time, duration, args,
                                     process_id, tid, flags);
      }
      producer.commit(r, bytes);
      slot->pushed.store(slot->pushed.load(std::memory_order_relaxed) + 1,
                         std::memory_order_relaxed);
      pushed = true;
    }
  }
  release_slot(slot);
  DFTRACER_PROFILE_END(store_frame, DFTRACER_PROFILE_PHASE(STORE), true);
  return pushed;
}

template <typename Encode>
void ServiceBufferManager::emit_control(ShmRecordKind kind, Encode&& encode) {
  // No service, or none left: nothing to tell it.
  if (region_ == nullptr || !service_alive()) return;
  Slot* slot = acquire_slot();
  ipc::ByteWriter writer(slot->scratch, ipc::ByteWriter::Buffer{});
  encode(writer);
  const bool pushed = push(slot, kind, writer.size(),
                           std::max(full_wait_ns_, DFT_SHM_CONTROL_WAIT_NS));
  release_slot(slot);
  if (!pushed) control_dropped_.fetch_add(1, std::memory_order_relaxed);
}

void ServiceBufferManager::count_drop() {
  retired_dropped_.fetch_add(1, std::memory_order_relaxed);
  // For the service's report: it cannot see this process's counters.
  if (region_ != nullptr)
    region_->ring().header()->dropped.fetch_add(1, std::memory_order_relaxed);
}

LocalBufferManager* ServiceBufferManager::spill_manager() {
  if (spill_ready_.load(std::memory_order_acquire)) return spill_.get();
  std::lock_guard<std::mutex> lock(spill_mtx_);
  if (spill_ready_.load(std::memory_order_relaxed)) return spill_.get();
  if (spill_failed_ || spill_file_.empty()) return nullptr;
  auto manager = std::make_unique<LocalBufferManager>();
  if (manager->initialize(spill_file_.c_str(),
                          const_cast<char*>(hostname_hash_.c_str())) != 0) {
    spill_failed_ = true;
    return nullptr;
  }
  // Held until finalize, on a descriptor of its own: the service appends a
  // spill file to the node trace only once it can take this lock, so never
  // one this process is still writing.
  auto& posix = POSIXBypass::get_instance();
  spill_lock_fd_ = posix.open(spill_file_.c_str(), O_RDONLY | O_CLOEXEC);
  if (spill_lock_fd_ >= 0) flock(spill_lock_fd_, LOCK_EX);
  if (region_ != nullptr &&
      !region_->ring().announce_spill(spill_file_.c_str(), spill_file_.size()))
    DFTRACER_LOG_ERROR(
        "producer/consumer mode: pid %d: no room to announce %s to the "
        "service; it takes the file in only if this process's HELLO reached "
        "the ring",
        owner_pid_, spill_file_.c_str());
  if (!app_name.empty()) manager->set_app_name(app_name.c_str());
  if (rank >= 0) manager->set_rank(rank);
  spill_ = std::move(manager);
  spill_ready_.store(true, std::memory_order_release);
  std::fprintf(stderr,
               "[DFTRACER] producer/consumer mode: pid %d: events that do not "
               "get into the ring go to %s\n",
               owner_pid_, spill_file_.c_str());
  return spill_.get();
}

template <typename Log>
bool ServiceBufferManager::spill(Log&& log) {
  LocalBufferManager* manager = spill_manager();
  if (manager == nullptr) {
    count_drop();
    return false;
  }
  log(*manager);
  count_spill();
  return true;
}

bool ServiceBufferManager::spill_site_event(const dftracer::SiteEvent& e) {
  if (!is_ready() || region_ == nullptr ||
      !spill_ready_.load(std::memory_order_acquire))
    return false;
  Slot* slot = acquire_slot();
  const bool full = slot->spill_until_ns != 0;
  release_slot(slot);
  if (!full && !service_gone_.load(std::memory_order_relaxed)) return false;
  if (!spill_->log_site_event(e)) return false;
  count_spill();
  return true;
}

void ServiceBufferManager::count_spill() {
  if (region_ == nullptr) {
    retired_spilled_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  Slot* slot = acquire_slot();
  const uint64_t n = slot->spilled.load(std::memory_order_relaxed) + 1;
  slot->spilled.store(n, std::memory_order_relaxed);
  if (n - slot->spills_published >= DFT_SHM_SPILL_COUNT_BATCH)
    publish_spills(slot);
  release_slot(slot);
  if (is_ready()) return;
  // finalize() clears `ready` before its flush_all(), which may have passed
  // this slot already, or given up on it while this thread was inside.
  slot = acquire_slot();
  publish_spills(slot);
  release_slot(slot);
}

void ServiceBufferManager::publish_spills(Slot* slot) {
  const uint64_t n = slot->spilled.load(std::memory_order_relaxed);
  if (n == slot->spills_published) return;
  region_->ring().header()->spilled.fetch_add(n - slot->spills_published,
                                              std::memory_order_relaxed);
  slot->spills_published = n;
}

std::string ServiceBufferManager::spill_file_for(
    const std::string& trace_file) {
  if (trace_file.empty()) return "";
  auto strip = [](std::string& name, const std::string& end) {
    if (name.size() < end.size() ||
        name.compare(name.size() - end.size(), end.size(), end) != 0)
      return false;
    name.resize(name.size() - end.size());
    return true;
  };
  std::string base = trace_file;
  strip(base, ".pfw.gz");
  for (const char* suffix : {"-preload", "-app", "-fork"})
    if (strip(base, suffix)) break;
  return base + "-spill.pfw.gz";
}

void ServiceBufferManager::abandon_slots() {
  std::lock_guard<std::mutex> lock(slots_mtx_);
  generation_.fetch_add(1, std::memory_order_acq_rel);
  for (auto& slot : slots_) {
    slot->state.store(SHM_SLOT_DEAD, std::memory_order_relaxed);
    // The block belongs to the parent; never publish it from here.
    (void)slot->producer.release();
  }
  slots_.clear();
}

int ServiceBufferManager::initialize(const char* filename,
                                     HashType hostname_hash) {
  auto config = Singleton<ConfigurationManager>::get_instance();
  const int pid = static_cast<int>(getpid());
  if (owner_pid_ != 0 && owner_pid_ != pid) {
    // A forked child re-initializing: start over with fresh slots, and leave
    // the parent's spill file (and what it still buffers) to the parent.
    abandon_slots();
    (void)spill_.release();
    // The lock is shared with the parent through this descriptor: closing it
    // here leaves the parent's lock in place but lets it go once the parent
    // closes its own.
    if (spill_lock_fd_ >= 0) POSIXBypass::get_instance().close(spill_lock_fd_);
    spill_lock_fd_ = -1;
    spill_ready_.store(false, std::memory_order_relaxed);
    spill_failed_ = false;
    retired_spilled_.store(0, std::memory_order_relaxed);
    control_dropped_.store(0, std::memory_order_relaxed);
    service_gone_.store(false, std::memory_order_relaxed);
  }
  owner_pid_ = pid;
  // Registered per process, so again in a forked child.
  fenced_ = syscall(SYS_membarrier, MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED,
                    0, 0) == 0;
  liveness_units_ = std::max<TimeResolution>(
      1, static_cast<TimeResolution>(
             time_metric_units_per_second(config->time_metric) *
             static_cast<double>(DFT_SHM_LIVENESS_CHECK_NS) / 1e9));
  log_file_ = filename == nullptr ? "" : filename;
  spill_file_ = spill_file_for(log_file_);
  hostname_hash_ = hostname_hash == nullptr ? "" : hostname_hash;
  full_wait_ns_ = config->pc_full_wait_us * 1000ULL;
  event_flags_ = config->metadata ? SHM_EVENT_INC_METADATA : 0;
  if (region_ == nullptr) {
    region_ = ipc::ShmRegion::open(config->service_shm);
    if (region_ == nullptr ||
        region_->ring().header()->state.load(std::memory_order_acquire) !=
            SHM_SEGMENT_ACCEPTING) {
      region_.reset();
      std::fprintf(stderr,
                   "[DFTRACER] producer/consumer mode: no dftracer_service is "
                   "accepting events on %s; events of pid %d go to %s. "
                   "Start dftracer_service with DFTRACER_ENABLE_PC_MODE=1 "
                   "before the application.\n",
                   config->service_shm.c_str(), pid, spill_file_.c_str());
    }
  }
  ready.store(true, std::memory_order_release);
  emit_control(SHM_KIND_HELLO, [&](ipc::ByteWriter& w) {
    ipc::encode_hello(w, pid, hostname_hash_.c_str(), log_file_.c_str());
  });
  if (!app_name.empty()) set_app_name(app_name.c_str());
  if (rank >= 0) set_rank(rank);
  return 0;
}

int ServiceBufferManager::finalize(int index, ProcessID process_id) {
  if (!is_ready()) return 0;
  emit_control(SHM_KIND_GOODBYE,
               [&](ipc::ByteWriter& w) { w.put(static_cast<int32_t>(index)); });
  ready.store(false, std::memory_order_release);
  flush_all(DFT_SHM_FINALIZE_WAIT_NS);
  if (spill_ready_.load(std::memory_order_acquire)) {
    // At least 5 so the writer keeps the file: it holds events, not just
    // the few a short process would otherwise be deleted for.
    spill_->finalize(std::max(index, 5), process_id);
    // Complete now: the service may append it to the node trace.
    if (spill_lock_fd_ >= 0) {
      flock(spill_lock_fd_, LOCK_UN);
      POSIXBypass::get_instance().close(spill_lock_fd_);
      spill_lock_fd_ = -1;
    }
  }
  const uint64_t spilled_events = spilled();
  const uint64_t lost = dropped();
  const uint64_t control = control_dropped_.load(std::memory_order_relaxed);
  if (spilled_events != 0 || lost != 0 || control != 0) {
    std::fprintf(stderr,
                 "[DFTRACER] producer/consumer mode: pid %d: %llu records in "
                 "the ring, %llu events spilled to %s, %llu events dropped, "
                 "%llu control records not delivered\n",
                 owner_pid_, static_cast<unsigned long long>(pushed()),
                 static_cast<unsigned long long>(spilled_events),
                 spill_file_.c_str(), static_cast<unsigned long long>(lost),
                 static_cast<unsigned long long>(control));
  }
  return 0;
}

void ServiceBufferManager::flush() {
  if (!is_ready()) return;
  flush_all(DFT_SHM_FINALIZE_WAIT_NS);
  if (spill_ready_.load(std::memory_order_acquire)) spill_->flush();
}

void ServiceBufferManager::flush_all(uint64_t wait_ns) {
  const uint64_t deadline = ipc::monotonic_ns() + wait_ns;
  std::lock_guard<std::mutex> lock(slots_mtx_);
  // One barrier for every slot rather than one per claim().
  bool fenced = false;
  if (fenced_) {
    for (auto& slot : slots_) slot->claim.store(1, std::memory_order_relaxed);
    fenced = fence_all();
  }
  for (auto& slot : slots_) {
    // A thread inside a log call holds its slot only briefly: wait for it
    // rather than leave its block for the service to take over.
    if (fenced_ ? !await_claim(slot.get(), fenced, deadline)
                : !claim(slot.get(), deadline))
      continue;
    if (slot->producer) slot->producer->flush();
    publish_spills(slot.get());
    unclaim(slot.get());
  }
}

uint64_t ServiceBufferManager::pushed() {
  std::lock_guard<std::mutex> lock(slots_mtx_);
  uint64_t total = retired_pushed_.load(std::memory_order_relaxed);
  for (auto& slot : slots_)
    total += slot->pushed.load(std::memory_order_relaxed);
  return total;
}

uint64_t ServiceBufferManager::spilled() {
  std::lock_guard<std::mutex> lock(slots_mtx_);
  uint64_t total = retired_spilled_.load(std::memory_order_relaxed);
  for (auto& slot : slots_)
    total += slot->spilled.load(std::memory_order_relaxed);
  return total;
}

uint64_t ServiceBufferManager::dropped() {
  return retired_dropped_.load(std::memory_order_relaxed);
}

void ServiceBufferManager::set_app_name(const char* name) {
  BufferManager::set_app_name(name);
  if (!is_ready() || name == nullptr) return;
  if (spill_ready_.load(std::memory_order_acquire)) spill_->set_app_name(name);
  emit_control(SHM_KIND_SET_APP_NAME, [&](ipc::ByteWriter& w) {
    w.put_bytes(name, std::strlen(name));
  });
}

void ServiceBufferManager::set_rank(const int& r) {
  BufferManager::set_rank(r);
  if (!is_ready()) return;
  if (spill_ready_.load(std::memory_order_acquire)) spill_->set_rank(r);
  emit_control(SHM_KIND_SET_RANK,
               [&](ipc::ByteWriter& w) { w.put(static_cast<int32_t>(r)); });
}

bool ServiceBufferManager::log_data_event(
    int index, std::string_view event_name, std::string_view category,
    TraceEventType type, TimeResolution start_time, TimeResolution duration,
    const dftracer::EventDraft* args, ProcessID process_id, ThreadID tid) {
  if (!is_ready()) return false;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  const uint8_t flags = static_cast<uint8_t>(
      event_flags_ |
      (dftracer::event_type_aggregatable(type) ? 0 : SHM_EVENT_NO_AGGREGATE) |
      (args != nullptr ? SHM_EVENT_HAS_METADATA : 0));
  // A full ring, or an event too large for the compact form, takes the
  // DATA path, which waits for room and else spills.
  if (emit_compact(index, event_name, category, type, start_time, duration,
                   args, process_id, tid, flags))
    return true;
  if (emit(SHM_KIND_DATA, [&](ipc::ByteWriter& w) {
        ipc::encode_event_entries(w, index, event_name, category, type,
                                  start_time, duration, args, process_id, tid,
                                  flags);
      }))
    return true;
  bool logged = false;
  spill([&](LocalBufferManager& m) {
    logged = m.log_data_event(index, event_name, category, type, start_time,
                              duration, args, process_id, tid);
  });
  return logged;
}

bool ServiceBufferManager::log_site_event(const dftracer::SiteEvent& e) {
  return log_site_inline(e, false);
}

inline __attribute__((always_inline)) bool
ServiceBufferManager::log_site_inline(const dftracer::SiteEvent& e,
                                      bool slot_tid) {
  if (!is_ready() || region_ == nullptr) return false;
  const dftracer::SiteInfo& info = *e.info;
  const size_t bound = info.bound;
  if (bound + sizeof(ipc::RecordHeader) > DFT_SHM_MAX_RECORD_LENGTH)
    return false;
  // Phases are counted only for an event logged here: a miss is counted by
  // the log_data_event() that follows.
  DFTRACER_PROFILE_BEGIN(buffer_frame);
  const uint8_t flags = static_cast<uint8_t>(
      event_flags_ |
      (dftracer::event_type_aggregatable(info.type) ? 0
                                                    : SHM_EVENT_NO_AGGREGATE) |
      SHM_EVENT_HAS_METADATA);
  DFTRACER_PROFILE_BEGIN(store_frame);
  Slot* slot = acquire_slot();
  if (!alive(slot, e.start_time) || spilling(slot)) {
    release_slot(slot);
    DFTRACER_PROFILE_END(store_frame, DFTRACER_PROFILE_PHASE(STORE), false);
    DFTRACER_PROFILE_END(buffer_frame, DFTRACER_PROFILE_PHASE(BUFFER), false);
    return false;
  }
  ipc::RingProducer& producer = *slot->producer;
  ipc::Reservation r;
  size_t capacity = 0;
  bool pushed = false;
  if (producer.try_reserve_upto(bound, bound + DFT_SHM_RECORD_ALIGN,
                                SHM_KIND_COMPACT, r,
                                capacity) == ipc::RingProducer::Result::OK) {
    size_t bytes = 0;
    if (capacity >= bound && slot->encoder_block == producer.block_serial()) {
      DFTRACER_PROFILE_BEGIN(encode_frame);
      dftracer::SiteEvent se = e;
      if (slot_tid) se.tid = slot->orphan ? df_gettid() : slot->tid;
      bytes = slot->encoder->site_event(r.payload, se, flags);
      if (bytes != 0) {
        DFTRACER_PROFILE_END(encode_frame,
                             DFTRACER_PROFILE_PHASE(SERIALIZATION), true);
      } else {
        DFTRACER_PROFILE_END(encode_frame,
                             DFTRACER_PROFILE_PHASE(SERIALIZATION), false);
      }
    }
    if (bytes == 0) {
      producer.cancel(r);
    } else {
      producer.commit(r, bytes);
      slot->pushed.store(slot->pushed.load(std::memory_order_relaxed) + 1,
                         std::memory_order_relaxed);
      pushed = true;
    }
  }
  release_slot(slot);
  if (pushed) {
    DFTRACER_PROFILE_END(store_frame, DFTRACER_PROFILE_PHASE(STORE), true);
    DFTRACER_PROFILE_END(buffer_frame, DFTRACER_PROFILE_PHASE(BUFFER), true);
  } else {
    DFTRACER_PROFILE_END(store_frame, DFTRACER_PROFILE_PHASE(STORE), false);
    DFTRACER_PROFILE_END(buffer_frame, DFTRACER_PROFILE_PHASE(BUFFER), false);
  }
  return pushed;
}

void ServiceBufferManager::log_counter_event(
    int index, ConstEventNameType name, ConstEventNameType category,
    TraceEventType type, TimeResolution start_time, ProcessID process_id,
    ThreadID thread_id, dftracer::Metadata* metadata) {
  if (!is_ready()) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  if (emit(SHM_KIND_COUNTER, [&](ipc::ByteWriter& w) {
        ipc::encode_event(w, index, name, category, type, start_time, 0,
                          metadata, process_id, thread_id, event_flags_);
      })) {
    Metadata::release(metadata);
    return;
  }
  if (!spill([&](LocalBufferManager& m) {
        m.log_counter_event(index, name, category, type, start_time, process_id,
                            thread_id, metadata);
      }))
    Metadata::release(metadata);
}

void ServiceBufferManager::log_record(ConstEventNameType record_name,
                                      const dftracer::Metadata* fields,
                                      TraceEventType type, ProcessID process_id,
                                      ThreadID tid) {
  if (!is_ready()) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  if (emit(SHM_KIND_RECORD, [&](ipc::ByteWriter& w) {
        ipc::encode_record(w, record_name, fields, type, process_id, tid);
      }))
    return;
  spill([&](LocalBufferManager& m) {
    m.log_record(record_name, fields, type, process_id, tid);
  });
}

void ServiceBufferManager::log_metadata_event(ConstEventNameType name,
                                              ConstEventNameType value,
                                              ConstEventNameType record_name,
                                              TraceEventType type,
                                              ProcessID process_id,
                                              ThreadID tid, bool is_string) {
  if (!is_ready()) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  if (emit(SHM_KIND_METADATA, [&](ipc::ByteWriter& w) {
        ipc::encode_metadata_event(w, name, value, record_name, type,
                                   process_id, tid, is_string);
      }))
    return;
  spill([&](LocalBufferManager& m) {
    m.log_metadata_event(name, value, record_name, type, process_id, tid,
                         is_string);
  });
}

}  // namespace dftracer

void DFTLogger::log_site_service(const dftracer::SiteInfo& info,
                                 TimeResolution start_time,
                                 TimeResolution duration,
                                 const dftracer::EventDraft::Entry* args) {
  const int index = increment_index();
  if (__builtin_expect(!mpi_event.load(std::memory_order_relaxed), 0) &&
      dftracer_module_mpi_rank != nullptr)
    handle_mpi(dftracer_tid ? df_gettid() : 0);
  if (this->buffer_manager == nullptr) return;
  // The thread id comes from the thread's ring slot, which keeps it.
  dftracer::SiteEvent e{
      &info, index, start_time, duration, args, this->process_id, 0};
  if (!site_sink_->log_site_inline(e, dftracer_tid)) {
    e.tid = dftracer_tid ? df_gettid() : 0;
    if (!site_sink_->spill_site_event(e)) log_site_draft(e);
  }
  note_logged(info.type);
}
