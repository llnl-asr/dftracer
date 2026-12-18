#include <dftracer/core/buffer/compact_event.h>
#include <dftracer/core/buffer/service_buffer_manager.h>
#include <dftracer/core/common/event_draft.h>
#include <dftracer/core/common/event_types.h>
#include <dftracer/core/common/logging.h>
#include <dftracer/core/common/profiler.h>
#include <dftracer/core/common/singleton.h>
#include <dftracer/core/common/tracer_scope.h>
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
#include <chrono>
#include <climits>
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
    TracerScope scope;  // Enters the slot: no finalize from a handler.
    tl_slot = nullptr;
    tl_exited = true;
    if (owner == nullptr || slot == nullptr) return;
    Slot* s = slot.get();
    if (!owner->enter(s)) return;  // abandoned across fork()
    if (s->producer) s->producer->flush();
    owner->retired_pushed_.fetch_add(s->pushed.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
    // Without membarrier the dead mark is what leaves the slot.
    s->state.store(SHM_SLOT_DEAD, std::memory_order_release);
    if (owner->fenced_) owner->leave(s);
    std::lock_guard<std::mutex> lock(owner->slots_mtx_);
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
  if (region_)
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
  } else {
    if (!is_ready()) return nullptr;
    fast = acquire_slot_slow();
  }
  // Check after entering so finalize sees every accepted event as busy.
  if (is_ready()) return fast;
  release_slot(fast);
  return nullptr;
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

bool ServiceBufferManager::inside(Slot* s) const {
  return fenced_ ? s->busy.load(std::memory_order_acquire) != 0
                 : s->state.load(std::memory_order_acquire) == SHM_SLOT_BUSY;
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

ipc::RingProducer::Result ServiceBufferManager::push(Slot* slot,
                                                     ShmRecordKind kind,
                                                     size_t bytes,
                                                     uint64_t wait_ns) {
  ipc::RingProducer& producer = *slot->producer;
  ipc::Reservation r;
  auto result = producer.try_reserve(bytes, kind, r);
  if (result == ipc::RingProducer::Result::FULL && wait_ns != 0) {
    result = producer.reserve(bytes, kind, r, wait_ns);
  }
  if (result != ipc::RingProducer::Result::OK) return result;
  std::memcpy(r.payload, slot->scratch.data(), bytes);
  producer.commit(r);
  slot->count_push();
  return result;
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
bool ServiceBufferManager::emit(Slot* slot, ShmRecordKind kind,
                                Encode&& encode) {
  if (region_ == nullptr) return false;
  DFTRACER_PROFILE_BEGIN(store_frame);
  if (!service_alive() || spilling(slot)) {
    return false;
  }
  // A clipped u16 length, interned field or entry count already exceeds
  // the lane limit. Never commit such a definition to the block dictionary.
  static_assert(DFTRACER_SERIALIZATION_EVENT_MAX < DFT_SHM_INTERN_MAX);
  bool pushed = false;
  size_t bytes = 0;
  // Straight into the ring: reserve what the block has left, encode into it,
  // and commit what the record took. A record that does not fit there ends
  // up in the scratch buffer and is pushed from it, as when the ring is full.
  ipc::Reservation r;
  size_t capacity = 0;
  if (slot->producer->try_reserve_upto(
          DFT_SHM_DIRECT_MIN_BYTES, DFTRACER_SERIALIZATION_EVENT_MAX, kind, r,
          capacity) == ipc::RingProducer::Result::OK) {
    // Interned against the strings already in this block. A record that does
    // not fit gives its ids back and is written again, plain, from scratch:
    // push() may put it in another block.
    slot->intern.begin(slot->producer->block_serial());
    const uint16_t mark = slot->intern.mark();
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
    }
  }
  if (!pushed) {
    if (bytes <= DFTRACER_SERIALIZATION_EVENT_MAX) {
      {
        DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(SERIALIZATION));
        ipc::ByteWriter writer(slot->scratch, ipc::ByteWriter::Buffer{});
        encode(writer);
        bytes = writer.size();
      }
      if (bytes <= DFTRACER_SERIALIZATION_EVENT_MAX) {
        const auto result = push(slot, kind, bytes, full_wait_ns_);
        if (result == ipc::RingProducer::Result::FULL)
          slot->spill_until_ns = ipc::monotonic_ns() + DFT_SHM_SPILL_RETRY_NS;
        pushed = result == ipc::RingProducer::Result::OK;
      }
    }
    if (slot->scratch.size() > DFTRACER_SERIALIZATION_EVENT_MAX)
      std::vector<uint8_t>(4096).swap(slot->scratch);
  }
  DFTRACER_PROFILE_END(store_frame, DFTRACER_PROFILE_PHASE(STORE), true);
  return pushed;
}

bool ServiceBufferManager::emit_compact(
    Slot* slot, size_t bound, int index, std::string_view event_name,
    std::string_view category, TraceEventType type, TimeResolution start_time,
    TimeResolution duration, const dftracer::EventDraft* args,
    ProcessID process_id, ThreadID tid, uint8_t flags) {
  if (region_ == nullptr) return false;
  DFTRACER_PROFILE_BEGIN(store_frame);
  if (!alive(slot, start_time) || spilling(slot)) {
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
  DFTRACER_PROFILE_END(store_frame, DFTRACER_PROFILE_PHASE(STORE), true);
  return pushed;
}

template <typename Encode>
void ServiceBufferManager::emit_control(ShmRecordKind kind, Encode&& encode) {
  // No service, or none left: nothing to tell it.
  if (region_ == nullptr || !service_alive()) return;
  // A signal handler finalizing inside a log call: this thread's slot stays
  // busy, so no GOODBYE; the service ends the process when its pid exits.
  if (kind == SHM_KIND_GOODBYE && tl_slot != nullptr && inside(tl_slot)) {
    control_dropped_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  Slot* slot = kind == SHM_KIND_GOODBYE ? acquire_slot_slow() : acquire_slot();
  if (!slot) return;
  ipc::ByteWriter writer(slot->scratch, ipc::ByteWriter::Buffer{});
  encode(writer);
  const bool pushed = push(slot, kind, writer.size(),
                           std::max(full_wait_ns_, DFT_SHM_CONTROL_WAIT_NS)) ==
                      ipc::RingProducer::Result::OK;
  if (kind == SHM_KIND_GOODBYE) slot->producer->flush();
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
  std::unique_lock<std::shared_timed_mutex> lock(spill_mtx_);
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
  if (region_ != nullptr && !region_->ring().announce_spill(
                                spill_file_.c_str(), spill_file_.size())) {
    auto& ring = region_->ring();
    auto entry = ring.spill_entry(
        ring.header()->announced.fetch_add(1, std::memory_order_relaxed));
    // Written under another name, then renamed: the service never reads half
    // an entry.
    const std::string part = entry + ".part";
    int fd =
        posix.open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    const size_t len = spill_file_.size() + 1;
    size_t done = 0;
    if (fd >= 0) {
      done = posix.write_all(fd, spill_file_.c_str(), len);
      posix.close(fd);
    }
    if (done == len && posix.rename(part.c_str(), entry.c_str()) != 0) done = 0;
    if (done < len) {
      if (fd >= 0) posix.unlink(part.c_str());
      DFTRACER_LOG_LOSS("cannot announce spill %s", spill_file_.c_str());
    }
  }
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

void ServiceBufferManager::close_spill_locked(int index, ProcessID process_id) {
  // A thread past the final wait must not reopen the spill the service may
  // already have taken in.
  spill_failed_ = true;
  if (!spill_ready_.exchange(false, std::memory_order_acq_rel)) return;
  spill_->finalize(index, process_id);
  if (spill_lock_fd_ >= 0) {
    flock(spill_lock_fd_, LOCK_UN);
    POSIXBypass::get_instance().close(spill_lock_fd_);
    spill_lock_fd_ = -1;
  }
}

template <typename Log>
bool ServiceBufferManager::spill(Log&& log) {
  // Writes share spill_mtx_ and a close takes it alone, so the spill stays
  // open while an event goes in.
  bool written = false;
  if (spill_manager() != nullptr) {
    std::shared_lock<std::shared_timed_mutex> lock(spill_mtx_);
    if (spill_ready_.load(std::memory_order_acquire)) {
      log(*spill_);
      written = true;
    }
  }
  if (!written) {
    count_drop();
    return false;
  }
  spilled_.fetch_add(1, std::memory_order_relaxed);
  if (region_ != nullptr)
    region_->ring().header()->spilled.fetch_add(1, std::memory_order_relaxed);
  // Finalize may have given up waiting for spill_mtx_ while this thread made
  // the spill: then nobody else closes it. spill_ready_ picks one closer.
  if (spill_closing_.load(std::memory_order_seq_cst)) {
    std::lock_guard<std::shared_timed_mutex> lock(spill_mtx_);
    close_spill_locked(0, owner_pid_);
  }
  return true;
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
    spill_closing_.store(false, std::memory_order_relaxed);
    spilled_.store(0, std::memory_order_relaxed);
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
  // Absolute, since HELLO and the spill registry hand it to the service,
  // whose working directory may differ.
  if (!log_file_.empty() && log_file_[0] != '/') {
    char cwd[PATH_MAX];
    POSIXBypass::get_instance().initialize();
    if (POSIXBypass::get_instance().getcwd(cwd, sizeof(cwd)) != nullptr)
      log_file_ = std::string(cwd) + "/" + log_file_;
    else
      DFTRACER_LOG_LOSS("cannot resolve %s; the service may miss its spill",
                        log_file_.c_str());
  }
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
  if (!ready.exchange(false, std::memory_order_acq_rel)) return 0;
  flush_all(DFT_SHM_FINAL_WAIT_NS, true);
  spill_closing_.store(true, std::memory_order_seq_cst);
  {
    // Timed: a signal handler may finalize while this thread makes the spill.
    std::unique_lock<std::shared_timed_mutex> lock(
        spill_mtx_, std::chrono::nanoseconds(DFT_SHM_FINAL_WAIT_NS));
    if (!lock.owns_lock()) {
      DFTRACER_LOG_LOSS("finalize: spill file busy, its events may be lost");
    } else {
      close_spill_locked(index, process_id);
    }
  }
  emit_control(SHM_KIND_GOODBYE,
               [&](ipc::ByteWriter& w) { w.put(static_cast<int32_t>(index)); });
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
  std::lock_guard<std::shared_timed_mutex> lock(spill_mtx_);
  if (spill_ready_.load(std::memory_order_acquire)) spill_->flush();
}

void ServiceBufferManager::flush_all(uint64_t wait_ns, bool final) {
  const uint64_t deadline = ipc::monotonic_ns() + wait_ns;
  std::lock_guard<std::mutex> lock(slots_mtx_);
  // One barrier for every slot rather than one per claim().
  bool fenced = false;
  if (fenced_) {
    for (auto& slot : slots_) slot->claim.store(1, std::memory_order_relaxed);
    do {
      fenced = fence_all();
    } while (!fenced && errno == EINTR);
    if (!fenced) {
      // Unfenced, busy may read stale: leave every block to the service.
      const int err = errno;
      for (auto& slot : slots_) slot->claim.store(0, std::memory_order_release);
      if (final) {
        DFTRACER_LOG_LOSS(
            "finalize: slot fence failed (%s); the service takes over the "
            "open blocks of %zu threads, events in a log call may be lost",
            std::strerror(err), slots_.size());
      }
      return;
    }
  }
  for (auto& slot : slots_) {
    if (slot.get() == tl_slot && inside(slot.get())) {
      // This thread is inside a log call (a signal handler finalizes): it
      // cannot leave it while we wait. The service takes over its block.
      if (fenced_) slot->claim.store(0, std::memory_order_release);
      DFTRACER_LOG_WARN("finalize inside a log call on thread %d",
                        static_cast<int>(slot->tid));
      continue;
    }
    // A thread inside a log call holds its slot only briefly: wait for it
    // rather than leave its block for the service to take over.
    if (fenced_ ? !await_claim(slot.get(), fenced, deadline)
                : !claim(slot.get(), deadline)) {
      if (final) {
        DFTRACER_LOG_LOSS(
            "finalize: thread %d stayed in a log call for %llu ms; its event "
            "may be lost",
            static_cast<int>(slot->tid),
            static_cast<unsigned long long>(wait_ns / 1000000));
      }
      continue;
    }
    if (slot->producer) slot->producer->flush();
    unclaim(slot.get());
  }
}

uint64_t ServiceBufferManager::pushed() {
  uint64_t total = retired_pushed_.load(std::memory_order_relaxed);
  std::lock_guard<std::mutex> lock(slots_mtx_);
  for (auto& slot : slots_)
    total += slot->pushed.load(std::memory_order_relaxed);
  return total;
}

uint64_t ServiceBufferManager::dropped() {
  return retired_dropped_.load(std::memory_order_relaxed);
}

void ServiceBufferManager::set_app_name(const char* name) {
  BufferManager::set_app_name(name);
  if (!is_ready() || name == nullptr) return;
  {
    std::lock_guard<std::shared_timed_mutex> lock(spill_mtx_);
    if (spill_ready_.load(std::memory_order_acquire))
      spill_->set_app_name(name);
  }
  emit_control(SHM_KIND_SET_APP_NAME, [&](ipc::ByteWriter& w) {
    w.put_bytes(name, std::strlen(name));
  });
}

void ServiceBufferManager::set_rank(const int& r) {
  BufferManager::set_rank(r);
  if (!is_ready()) return;
  {
    std::lock_guard<std::shared_timed_mutex> lock(spill_mtx_);
    if (spill_ready_.load(std::memory_order_acquire)) spill_->set_rank(r);
  }
  emit_control(SHM_KIND_SET_RANK,
               [&](ipc::ByteWriter& w) { w.put(static_cast<int32_t>(r)); });
}

bool ServiceBufferManager::log_data_event(
    int index, std::string_view event_name, std::string_view category,
    TraceEventType type, TimeResolution start_time, TimeResolution duration,
    const dftracer::EventDraft* args, ProcessID process_id, ThreadID tid) {
  EventSlot event(*this);
  if (!event.slot) return false;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  const uint8_t flags = static_cast<uint8_t>(
      event_flags_ |
      (dftracer::event_type_aggregatable(type) ? 0 : SHM_EVENT_NO_AGGREGATE) |
      (args != nullptr ? SHM_EVENT_HAS_METADATA : 0));
  const size_t bound = compact::Encoder::bound(event_name, category, args);
  if (bound <= DFTRACER_SERIALIZATION_EVENT_MAX) {
    if (emit_compact(event.slot, bound, index, event_name, category, type,
                     start_time, duration, args, process_id, tid, flags))
      return true;
    if (emit(event.slot, SHM_KIND_DATA, [&](ipc::ByteWriter& w) {
          ipc::encode_event_entries(w, index, event_name, category, type,
                                    start_time, duration, args, process_id, tid,
                                    flags);
        }))
      return true;
  }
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
  const dftracer::SiteInfo& info = *e.info;
  const size_t bound = info.bound;
  if (bound > DFTRACER_SERIALIZATION_EVENT_MAX) return false;
  // Phases are counted only for an event logged here: a miss is counted by
  // the log_data_event() that follows.
  DFTRACER_PROFILE_BEGIN(buffer_frame);
  DFTRACER_PROFILE_BEGIN(store_frame);
  Slot* slot = acquire_slot();
  if (!slot || region_ == nullptr || !alive(slot, e.start_time) ||
      spilling(slot)) {
    if (slot) release_slot(slot);
    DFTRACER_PROFILE_END(store_frame, DFTRACER_PROFILE_PHASE(STORE), false);
    DFTRACER_PROFILE_END(buffer_frame, DFTRACER_PROFILE_PHASE(BUFFER), false);
    return false;
  }
  const uint8_t flags = static_cast<uint8_t>(
      event_flags_ |
      (dftracer::event_type_aggregatable(info.type) ? 0
                                                    : SHM_EVENT_NO_AGGREGATE) |
      SHM_EVENT_HAS_METADATA);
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
  EventSlot event(*this);
  if (!event.slot) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  if (emit(event.slot, SHM_KIND_COUNTER, [&](ipc::ByteWriter& w) {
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
  EventSlot event(*this);
  if (!event.slot) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  if (emit(event.slot, SHM_KIND_RECORD, [&](ipc::ByteWriter& w) {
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
  EventSlot event(*this);
  if (!event.slot) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  if (emit(event.slot, SHM_KIND_METADATA, [&](ipc::ByteWriter& w) {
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
    log_site_draft(e);
  }
  note_logged(info.type);
}
