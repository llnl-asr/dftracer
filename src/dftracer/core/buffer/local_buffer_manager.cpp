#include <dftracer/core/buffer/local_buffer_manager.h>
#include <dftracer/core/common/event_draft.h>
#include <dftracer/core/common/event_types.h>
#include <dftracer/core/common/profiler.h>
#include <dftracer/core/common/tracer_scope.h>
#include <dftracer/core/ipc/event_codec.h>
#include <dftracer/core/utils/fork_hooks.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <type_traits>
#include <vector>
template <>
std::shared_ptr<dftracer::LocalBufferManager>
    dftracer::Singleton<dftracer::LocalBufferManager>::instance = nullptr;
template <>
bool
    dftracer::Singleton<dftracer::LocalBufferManager>::stop_creating_instances =
        false;

#ifdef DFTRACER_DEBUG
// Test seam of the debug libraries: each append calls it with the thread's
// buffer lock held, so test_signal_teardown can land SIGTERM inside the lock.
extern "C" {
void (*dftracer_test_append_hook)(void) = nullptr;
}
#endif

namespace dftracer {

namespace {

std::atomic<LocalBufferManager*> fork_owner{nullptr};

constexpr size_t kMaxThreadChunk = 1024 * 1024;
// Blocks waiting for the writer before a full thread compresses its own.
constexpr size_t kMaxQueued = 2;
constexpr size_t kMaxFreeBlocks = 8;
// A record's size and kind, ahead of its payload.
constexpr size_t kRecordHead = sizeof(uint16_t) + sizeof(uint8_t);
static_assert(compact::Decoder::kNoShape == ShapeLines::kNoShape,
              "a decoder's no-shape is the renderer's");
static_assert(DFTRACER_SERIALIZATION_EVENT_MAX <= 0xffff,
              "a record's size is a u16");
// Room past a block's chunk_size for the record that crosses it.
constexpr size_t kBlockSlack = DFTRACER_SERIALIZATION_EVENT_MAX + kRecordHead;
// The calling thread's buffer, and the epoch it was handed out in. Trivially
// destructible, so a lookup is one TLS read with no init guard;
// SlotReaper releases the buffer at thread exit.
struct ThreadSlot {
  LocalBufferManager* owner;
  uint64_t epoch;
  LocalBufferManager::ThreadBuffer* tb;
};
thread_local ThreadSlot thread_slot{};

struct SlotReaper {
  ~SlotReaper() {
    TracerScope scope;  // Takes buffer locks: no finalize from a handler.
    ThreadSlot& slot = thread_slot;
    if (slot.owner != nullptr && slot.tb != nullptr &&
        fork_owner.load(std::memory_order_acquire) == slot.owner)
      slot.owner->release_thread_buffer(slot.tb, slot.epoch);
    slot = ThreadSlot{};
  }
};
void arm_slot_reaper() {
  thread_local SlotReaper reaper;
  (void)reaper;
}

// Registered at load so the child handler releases the locks before
// DFTracerCore's child handler logs again.
__attribute__((constructor)) void register_fork_handlers() {
  register_fork_hooks<LocalBufferManager, fork_owner>();
}

}  // namespace

LocalBufferManager::~LocalBufferManager() {
  // No new event, so no submit() starts after drain_writer waits for busy.
  ready.store(false, std::memory_order_release);
  LocalBufferManager* self = this;
  fork_owner.compare_exchange_strong(self, nullptr);
  drain_writer(true);
  // Without finalize() blocks and their long lines are still held.
  const Discarded lost = discard_thread_buffers();
  if (lost.bytes != 0 || lost.aggregated != 0) {
    DFTRACER_LOG_LOSS(
        "BufferManager: destroyed without finalize: %zu bytes of events and "
        "%llu aggregated events lost",
        lost.bytes, static_cast<unsigned long long>(lost.aggregated));
  }
  for (char* block : free_blocks) free(block);
  free(buffer);
}

// Rendering holds a thread's render_mtx while it takes write_mtx and
// free_mtx, and appending holds its mtx while it takes queue_mtx and free_mtx.
void LocalBufferManager::lock_for_fork() {
  mtx.lock();
  registry_mtx.lock();
  for (auto& tb : thread_buffers) tb->render_mtx.lock();
  write_mtx.lock();
  for (auto& tb : thread_buffers) tb->mtx.lock();
  queue_mtx.lock();
  free_mtx.lock();
  pool_mtx.lock();
}

void LocalBufferManager::unlock_in_parent() {
  pool_mtx.unlock();
  free_mtx.unlock();
  queue_mtx.unlock();
  for (auto& tb : thread_buffers) tb->mtx.unlock();
  write_mtx.unlock();
  for (auto& tb : thread_buffers) tb->render_mtx.unlock();
  registry_mtx.unlock();
  mtx.unlock();
}

// pthread_rwlock_unlock matches the writer by tid, which is new in the child.
// The writer thread is not in the child, and what the parent had not written
// yet is the parent's.
void LocalBufferManager::reset_in_child() {
  new (&mtx) std::shared_mutex();
  new (&write_mtx) std::mutex();
  new (&registry_mtx) std::mutex();
  new (&queue_mtx) std::mutex();
  new (&free_mtx) std::mutex();
  new (&pool_mtx) std::mutex();
  new (&queue_cv) std::condition_variable();
  new (&idle_cv) std::condition_variable();
  for (auto& tb : thread_buffers) {
    tb->mtx.reset();
    new (&tb->render_mtx) std::mutex();
  }
  writer_started = false;
  writer_stop = false;
  busy = 0;
  writer_compressor.reset();
  discard_thread_buffers();
}

// One complete gzip member per block, so blocks of different threads may
// reach the file in any order.
void LocalBufferManager::compress_and_store(GzipCompression& compressor,
                                            const char* block, size_t size) {
  std::string_view member;
  {
    DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(COMPRESSION));
    member = compressor.compress(block, size);
  }
  if (member.empty()) {
    DFTRACER_LOG_LOSS("cannot compress %zu bytes of events, lost", size);
    return;
  }
  store_member(member.data(), member.size());
}

void LocalBufferManager::store_member(const char* member, size_t size) {
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(STORE));
  std::lock_guard<std::mutex> write_lock(write_mtx);
  this->writer->write(member, size, true);
}

LocalBufferManager::ThreadBuffer* LocalBufferManager::thread_buffer() {
  ThreadSlot& slot = thread_slot;
  const uint64_t current = epoch.load(std::memory_order_acquire);
  if (slot.owner == this && slot.epoch == current) return slot.tb;
  std::lock_guard<std::mutex> lock(registry_mtx);
  ThreadBuffer* tb = nullptr;
  for (auto& candidate : thread_buffers) {
    if (!candidate->in_use) {
      tb = candidate.get();
      break;
    }
  }
  if (tb == nullptr) {
    thread_buffers.push_back(std::make_unique<ThreadBuffer>());
    tb = thread_buffers.back().get();
  }
  tb->in_use = true;
  arm_slot_reaper();
  slot.owner = this;
  slot.epoch = current;
  slot.tb = tb;
  return tb;
}

void LocalBufferManager::release_thread_buffer(ThreadBuffer* tb,
                                               uint64_t tb_epoch) {
  if (tb_epoch != epoch.load(std::memory_order_acquire)) return;
  char* empty;
  bool queued;
  {
    std::lock_guard<SpinMutex> lock(tb->mtx);
    queued = close_block_locked(tb, &empty);
  }
  if (queued) submit(tb);
  if (empty != nullptr) give_block(empty);
  std::lock_guard<std::mutex> lock(registry_mtx);
  tb->in_use = false;
}

void LocalBufferManager::detach_locked(ThreadBuffer* tb) {
  tb->pending.push_back({tb->data, tb->pos});
  tb->data = nullptr;
  tb->pos = 0;
  reserve_block();
}

bool LocalBufferManager::close_block_locked(ThreadBuffer* tb, char** empty) {
  *empty = nullptr;
  if (tb->data != nullptr && tb->pos > 0) {
    detach_locked(tb);
    return true;
  }
  *empty = tb->data;
  tb->data = nullptr;
  tb->pos = 0;
  return false;
}

void LocalBufferManager::collect_thread_buffers() {
  std::vector<ThreadBuffer*> queued;
  std::vector<char*> empty;
  {
    std::lock_guard<std::mutex> lock(registry_mtx);
    for (auto& tb : thread_buffers) {
      std::lock_guard<SpinMutex> tb_lock(tb->mtx);
      char* block;
      if (close_block_locked(tb.get(), &block))
        queued.push_back(tb.get());
      else if (block != nullptr)
        empty.push_back(block);
    }
  }
  for (ThreadBuffer* tb : queued) submit(tb);
  for (char* block : empty) give_block(block);
}

LocalBufferManager::Discarded LocalBufferManager::discard_thread_buffers() {
  Discarded lost;
  std::vector<Block> blocks;
  {
    std::lock_guard<std::mutex> lock(registry_mtx);
    epoch.fetch_add(1, std::memory_order_acq_rel);
    for (auto& tb : thread_buffers) {
      std::lock_guard<SpinMutex> tb_lock(tb->mtx);
      if (tb->data != nullptr) blocks.push_back({tb->data, tb->pos});
      for (const Block& block : tb->pending) blocks.push_back(block);
      tb->pending.clear();
      tb->data = nullptr;
      tb->pos = 0;
      tb->in_use = false;
      if (tb->aggregator) lost.aggregated += tb->aggregator->pending();
      tb->aggregator.reset();
    }
  }
  {
    std::lock_guard<std::mutex> lock(queue_mtx);
    queue.clear();
  }
  for (const Block& block : blocks) {
    lost.bytes += block.size;
    free_long_lines(block.data, block.size);
    give_block(block.data);
  }
  return lost;
}

char* LocalBufferManager::take_block() {
  {
    std::lock_guard<std::mutex> lock(free_mtx);
    if (!free_blocks.empty()) {
      char* block = free_blocks.back();
      free_blocks.pop_back();
      return block;
    }
  }
  return static_cast<char*>(malloc(chunk_size + kBlockSlack));
}

void LocalBufferManager::give_block(char* block) {
  {
    std::lock_guard<std::mutex> lock(free_mtx);
    if (free_blocks.size() < kMaxFreeBlocks) {
      free_blocks.push_back(block);
      return;
    }
  }
  free(block);
}

void LocalBufferManager::reserve_block() {
  std::lock_guard<std::mutex> lock(queue_mtx);
  ++busy;
}

void LocalBufferManager::submit(ThreadBuffer* tb) {
  bool stopped = false;
  {
    std::lock_guard<std::mutex> lock(queue_mtx);
    if (writer_stop) {
      stopped = true;
    } else if (queue.size() < kMaxQueued && getpid() == writer_pid) {
      if (!writer_started && is_ready()) start_writer_locked();
      if (writer_started) {
        queue.push_back(tb);
        --busy;
        queue_cv.notify_one();
        return;
      }
    }
  }
  if (stopped) {
    // Outside queue_mtx: tb->mtx is always taken first.
    Block block{};
    {
      std::lock_guard<SpinMutex> tb_lock(tb->mtx);
      if (!tb->pending.empty()) {
        block = tb->pending.front();
        tb->pending.pop_front();
      }
    }
    if (block.data != nullptr) {
      // finalize() collects every block before it stops the writer, so
      // only a manager torn down without finalize() gets here.
      DFTRACER_LOG_LOSS(
          "BufferManager: %zu bytes of events after the writer stopped, lost",
          block.size);
      free_long_lines(block.data, block.size);
      give_block(block.data);
    }
    // Last: drain_writer() waits for busy == 0 before the blocks are freed.
    std::lock_guard<std::mutex> lock(queue_mtx);
    if (--busy == 0 && queue.empty()) idle_cv.notify_all();
    return;
  }
  write_inline(tb);
  std::lock_guard<std::mutex> lock(queue_mtx);
  if (--busy == 0 && queue.empty()) idle_cv.notify_all();
}

void LocalBufferManager::render_and_store(GzipCompression& compressor,
                                          ThreadBuffer& tb) {
  std::lock_guard<std::mutex> render(tb.render_mtx);
  Block in;
  {
    std::lock_guard<SpinMutex> lock(tb.mtx);
    if (tb.pending.empty()) return;
    in = tb.pending.front();
    tb.pending.pop_front();
  }
  auto flush = [this, &compressor](char*& data, size_t size) {
    compress_and_store(compressor, data, size);
  };
  render_block(tb, tb.decoder, in, flush);
}

template <class Flush>
void LocalBufferManager::render_block(ThreadBuffer& tb,
                                      compact::Decoder& decoder, Block in,
                                      Flush& flush) {
  // JSON lines into a block of their own, flushed each time it fills.
  struct Lines : Aggregator::RowSink {
    Lines(LocalBufferManager& m, Flush& f)
        : self(m), flush_block(f), data(m.take_block()) {}
    char* row() override { return data + pos; }
    std::string* overflow() override { return &long_line; }
    void wrote(size_t size) override {
      if (!long_line.empty()) {
        write_long(long_line);
        long_line.clear();
        return;
      }
      pos += size;
      if (pos > self.chunk_size) flush();
    }
    void flush() {
      if (pos > 0) flush_block(data, pos);
      pos = 0;
    }
    // The lines so far, then `line` as a member of its own, so the thread's
    // lines stay in order.
    void write_long(const std::string& line) {
      flush();
      char* at = const_cast<char*>(line.data());
      flush_block(at, line.size());
    }
    LocalBufferManager& self;
    Flush& flush_block;
    char* data;
    size_t pos = 0;
    std::string long_line;
  } out(*this, flush);
  if (out.data == nullptr) {
    DFTRACER_LOG_LOSS("BufferManager: no memory to render %zu bytes, lost",
                      in.size);
    free_long_lines(in.data, in.size);
    give_block(in.data);
    return;
  }
  const HashType hostname_hash = this->serializer->hostname();
  const bool aggregate = this->config->aggregation_enable;
  ipc::DecodedEvent event;
  decoder.reset();
  tb.lines.reset();
  for (size_t at = 0; at + kRecordHead <= in.size;) {
    uint16_t size;
    std::memcpy(&size, in.data + at, sizeof(size));
    const auto kind = static_cast<RecordKind>(in.data[at + sizeof(size)]);
    const char* payload = in.data + at + kRecordHead;
    at += kRecordHead + size;
    if (kind == RecordKind::LONG_LINE) {
      std::string* line;
      std::memcpy(&line, payload, sizeof(line));
      out.write_long(*line);
      delete line;
      continue;
    }
    if (kind == RecordKind::LINE) {
      std::memcpy(out.row(), payload, size);
      out.wrote(size);
      continue;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(payload);
    if (kind == RecordKind::COMPACT ? !decoder.event(bytes, size, event)
                                    : !ipc::decode_event(bytes, size, event)) {
      DFTRACER_LOG_LOSS("BufferManager: a %u byte record does not decode",
                        static_cast<unsigned>(size));
      continue;
    }
    if (aggregate) {
      if (tb.aggregator == nullptr)
        tb.aggregator = std::make_unique<Aggregator>(this->config);
      if (tb.aggregator->wants(event, get_app_name(), &rank)) {
        if (tb.aggregator->aggregate(event))
          tb.aggregator->drain(false, event.head.process_id, hostname_hash,
                               out);
        continue;
      }
    }
    const size_t shape =
        kind == RecordKind::COMPACT ? decoder.shape() : ShapeLines::kNoShape;
    out.wrote(this->serializer->data(out.row(), event, tb.lines, shape,
                                     out.overflow()));
  }
  out.flush();
  give_block(out.data);
  give_block(in.data);
}

void LocalBufferManager::drain_thread_aggregators(bool all,
                                                  ProcessID process_id) {
  std::vector<ThreadBuffer*> tbs;
  {
    std::lock_guard<std::mutex> lock(registry_mtx);
    for (auto& tb : thread_buffers) tbs.push_back(tb.get());
  }
  for (ThreadBuffer* tb : tbs) {
    std::lock_guard<std::mutex> render(tb->render_mtx);
    if (tb->aggregator != nullptr)
      drain_events(*tb->aggregator, all, process_id);
  }
}

void LocalBufferManager::write_inline(ThreadBuffer* tb) {
  std::unique_ptr<GzipCompression> compressor_;
  {
    std::lock_guard<std::mutex> lock(pool_mtx);
    if (!compressor_pool.empty()) {
      compressor_ = std::move(compressor_pool.back());
      compressor_pool.pop_back();
    }
  }
  if (compressor_ == nullptr) {
    compressor_ = std::make_unique<GzipCompression>();
    compressor_->initialize(chunk_size + kBlockSlack);
  }
  render_and_store(*compressor_, *tb);
  std::lock_guard<std::mutex> lock(pool_mtx);
  compressor_pool.push_back(std::move(compressor_));
}

void LocalBufferManager::start_writer_locked() {
  // The writer takes no async signals: they stay with the application's
  // threads.
  if (writer_compressor == nullptr) {
    writer_compressor = std::make_unique<GzipCompression>();
    writer_compressor->initialize(chunk_size + kBlockSlack);
  }
  AsyncSignalsBlocked blocked;
  writer_started =
      pthread_create(&writer_tid, nullptr, &writer_main, this) == 0;
}

void* LocalBufferManager::writer_main(void* self) {
  dftracer::TracerScope scope;
  static_cast<LocalBufferManager*>(self)->run_writer();
  return nullptr;
}

void LocalBufferManager::run_writer() {
  std::unique_lock<std::mutex> lock(queue_mtx);
  GzipCompression& own = *writer_compressor;
  for (;;) {
    queue_cv.wait(lock, [this] { return writer_stop || !queue.empty(); });
    if (queue.empty()) return;
    ThreadBuffer* tb = queue.front();
    queue.pop_front();
    ++busy;
    lock.unlock();
    render_and_store(own, *tb);
    lock.lock();
    if (--busy == 0 && queue.empty()) idle_cv.notify_all();
  }
}

void LocalBufferManager::drain_writer(bool stop) {
  std::unique_lock<std::mutex> lock(queue_mtx);
  idle_cv.wait(lock, [this] { return queue.empty() && busy == 0; });
  if (!stop) return;
  writer_stop = true;
  if (!writer_started) return;
  writer_started = false;
  const pthread_t tid = writer_tid;
  queue_cv.notify_all();
  lock.unlock();
  pthread_join(tid, nullptr);
  writer_compressor.reset();
}

template <class Fill>
bool LocalBufferManager::append(RecordKind kind, Fill fill) {
  ThreadBuffer* tb = thread_buffer();
  {
    std::lock_guard<SpinMutex> lock(tb->mtx);
    if (tb->data == nullptr) {
      if (!is_ready()) return false;
      tb->data = take_block();
      if (tb->data == nullptr) {
        DFTRACER_LOG_LOSS("BufferManager: no memory for a block, event lost");
        return false;
      }
      tb->encoder.reset();
    }
#ifdef DFTRACER_DEBUG
    if (dftracer_test_append_hook != nullptr) dftracer_test_append_hook();
#endif
    char* at = tb->data + tb->pos;
    size_t size;
    if constexpr (std::is_invocable_v<Fill, char*, ThreadBuffer&, RecordKind&>)
      size = fill(at + kRecordHead, *tb, kind);
    else
      size = fill(at + kRecordHead, *tb);
    if (size == 0) return false;
    const uint16_t n = static_cast<uint16_t>(size);
    std::memcpy(at, &n, sizeof(n));
    at[sizeof(n)] = static_cast<char>(kind);
    tb->pos += kRecordHead + size;
    // A long line's bytes are not in pos, so its block goes out at once.
    if (tb->pos <= chunk_size && kind != RecordKind::LONG_LINE) return true;
    detach_locked(tb);
  }
  submit(tb);
  return true;
}

template <class Serialize>
bool LocalBufferManager::log_line(Serialize serialize) {
  // A line past the record moves into `overflow`; the record then holds a
  // pointer to it, in the same lock hold, so it keeps its place.
  std::string overflow;
  return append(RecordKind::LINE,
                [&](char* out, ThreadBuffer&, RecordKind& kind) -> size_t {
                  const size_t n = serialize(out, &overflow);
                  if (overflow.empty()) return n;
                  auto* line =
                      new (std::nothrow) std::string(std::move(overflow));
                  if (line == nullptr) {
                    DFTRACER_LOG_LOSS(
                        "BufferManager: no memory for a long line, line lost");
                    return 0;
                  }
                  std::memcpy(out, &line, sizeof(line));
                  kind = RecordKind::LONG_LINE;
                  return sizeof(line);
                });
}

void LocalBufferManager::free_long_lines(const char* data, size_t size) {
  for (size_t at = 0; at + kRecordHead <= size;) {
    uint16_t n;
    std::memcpy(&n, data + at, sizeof(n));
    if (static_cast<RecordKind>(data[at + sizeof(n)]) ==
        RecordKind::LONG_LINE) {
      std::string* line;
      std::memcpy(&line, data + at + kRecordHead, sizeof(line));
      delete line;
    }
    at += kRecordHead + n;
  }
}

void LocalBufferManager::compress_and_write_if_needed(size_t size, bool force) {
  if (force || buffer_pos + size > this->config->write_buffer_size) {
    // No empty member: a trace with no events stays 0 bytes and is deleted.
    if (buffer_pos + size != 0)
      compress_and_store(*this->compressor, buffer, buffer_pos + size);
    buffer_pos = 0;
  } else {
    buffer_pos += size;
    DFTRACER_LOG_DEBUG(
        "BufferManager.compress_and_write_if_needed buffer_pos %zu not writing",
        buffer_pos);
  }
}
int LocalBufferManager::initialize(const char* filename,
                                   HashType hostname_hash) {
  DFTRACER_LOG_DEBUG("BufferManager.initialize %s %s", filename, hostname_hash);
  this->config =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  include_metadata_flag = this->config->metadata ? SHM_EVENT_INC_METADATA : 0;
  const size_t buffer_bytes =
      this->config->write_buffer_size + DFTRACER_SERIALIZATION_EVENT_MAX;
  if (buffer == nullptr) buffer = (char*)malloc(buffer_bytes);
  buffer_pos = 0;
  if (buffer == nullptr) {
    DFTRACER_LOG_LOSS("BufferManager: no memory for a %zu byte buffer",
                      buffer_bytes);
    return -1;
  }
  discard_thread_buffers();
  chunk_size = std::min(this->config->write_buffer_size, kMaxThreadChunk);
  {
    std::lock_guard<std::mutex> lock(queue_mtx);
    writer_stop = false;
    writer_pid = getpid();
  }
  this->writer = dftracer::Singleton<dftracer::STDIOWriter>::get_instance();
  // The writer logs why it could not open the trace.
  if (!this->writer->initialize(filename)) return -1;
  this->serializer = dftracer::Singleton<dftracer::JsonLines>::get_instance();
  this->compressor =
      dftracer::Singleton<dftracer::GzipCompression>::get_instance();
  if (this->compressor->initialize(this->config->write_buffer_size) != 0)
    return -1;
  this->serializer->initialize(buffer, hostname_hash);
  fork_owner.store(this, std::memory_order_release);
  // Everything this object needs (config, buffer, compressor, serializer) is
  // now wired. Only from here is it safe for an asynchronous producer to log.
  ready.store(true, std::memory_order_release);
  return 0;
}

int LocalBufferManager::finalize(int index, ProcessID process_id) {
  // Stop accepting events BEFORE tearing anything down, so a producer thread
  // dftracer does not own (rocprofiler's flush pool, the PAPI sampler) cannot
  // enter a half-dismantled manager.
  ready.store(false, std::memory_order_release);
  std::unique_lock<std::shared_mutex> lock(mtx);
  if (buffer) {
    size_t size = 0;
    collect_thread_buffers();
    drain_writer(false);
    if (this->config->aggregation_enable) {
      DFTRACER_PROFILE_SCOPE_UNCOUNTED(DFTRACER_PROFILE_PHASE(AGGREGATION));
      drain_thread_aggregators(true, process_id);
    }
    compress_and_write_if_needed(size, true);
    drain_writer(true);
    discard_thread_buffers();

    this->compressor->finalize();
    {
      DFTRACER_PROFILE_SCOPE_UNCOUNTED(DFTRACER_PROFILE_PHASE(STORE));
      this->writer->finalize(index);
    }
    free(buffer);
    buffer = nullptr;
    buffer_pos = 0;
    {
      std::lock_guard<std::mutex> lock(free_mtx);
      for (char* block : free_blocks) free(block);
      free_blocks.clear();
    }
    std::lock_guard<std::mutex> lock(pool_mtx);
    compressor_pool.clear();
  }
  return 0;
}

void LocalBufferManager::flush() {
  if (!is_ready()) return;
  collect_thread_buffers();
  std::unique_lock<std::shared_mutex> lock(mtx);
  if (buffer == nullptr) return;
  size_t size = 0;
  drain_writer(false);
  if (this->config->aggregation_enable) {
    // All intervals, the current one too: after a successful exec nothing
    // would write them. If exec fails, later events open fresh buckets.
    DFTRACER_PROFILE_SCOPE_UNCOUNTED(DFTRACER_PROFILE_PHASE(AGGREGATION));
    drain_thread_aggregators(true, static_cast<ProcessID>(getpid()));
  }
  compress_and_write_if_needed(size, true);
  drain_writer(false);
  DFTRACER_PROFILE_SCOPE_UNCOUNTED(DFTRACER_PROFILE_PHASE(STORE));
  this->writer->flush();
}

bool LocalBufferManager::log_data_event(
    int index, std::string_view event_name, std::string_view category,
    TraceEventType type, TimeResolution start_time, TimeResolution duration,
    const dftracer::EventDraft* args, ProcessID process_id, ThreadID tid) {
  if (!is_ready()) return false;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  const uint8_t flags = static_cast<uint8_t>(
      event_flags(type) | (args != nullptr ? SHM_EVENT_HAS_METADATA : 0));
  if (compact::Encoder::bound(event_name, category, args) >
      DFTRACER_SERIALIZATION_EVENT_MAX) {
    // The event as one record when it fits after all (its ring form holds at
    // least these bytes); else its line straight from the draft, kept whole
    // by log_line.
    bool fits = event_name.size() + category.size() +
                    (args != nullptr ? args->size() : 0) <=
                DFTRACER_SERIALIZATION_EVENT_MAX;
    if (fits) {
      std::vector<uint8_t> moved;
      const bool logged =
          append(RecordKind::EVENT, [&](char* out, ThreadBuffer&) -> size_t {
            ipc::ByteWriter w(reinterpret_cast<uint8_t*>(out),
                              DFTRACER_SERIALIZATION_EVENT_MAX, moved);
            ipc::encode_event_entries(w, index, event_name, category, type,
                                      start_time, duration, args, process_id,
                                      tid, flags);
            fits = !w.moved();
            return fits ? w.size() : 0;
          });
      if (fits) return logged;
    }
    return log_line([&](char* out, std::string* overflow) {
      return this->serializer->data(out, index, event_name, category, type,
                                    start_time, duration, args, process_id, tid,
                                    flags, overflow);
    });
  }
  return append(
      RecordKind::COMPACT, [&](char* out, ThreadBuffer& tb) -> size_t {
        return tb.encoder.event(reinterpret_cast<uint8_t*>(out), index,
                                event_name, category, type, start_time,
                                duration, args, process_id, tid, flags);
      });
}

bool LocalBufferManager::log_site_event(const dftracer::SiteEvent& e) {
  const dftracer::SiteInfo& info = *e.info;
  if (!is_ready() || info.bound > DFTRACER_SERIALIZATION_EVENT_MAX)
    return false;
  // Counted only for an event logged here: a miss is counted by the
  // log_data_event() that follows.
  DFTRACER_PROFILE_BEGIN(buffer_frame);
  const uint8_t flags =
      static_cast<uint8_t>(event_flags(info.type) | SHM_EVENT_HAS_METADATA);
  bool logged = false;
  append(RecordKind::COMPACT, [&](char* out, ThreadBuffer& tb) -> size_t {
    const size_t n =
        tb.encoder.site_event(reinterpret_cast<uint8_t*>(out), e, flags);
    logged = n != 0;
    return n;
  });
  if (logged) {
    DFTRACER_PROFILE_END(buffer_frame, DFTRACER_PROFILE_PHASE(BUFFER), true);
  } else {
    DFTRACER_PROFILE_END(buffer_frame, DFTRACER_PROFILE_PHASE(BUFFER), false);
  }
  return logged;
}

void LocalBufferManager::log_counter_event(
    int index, ConstEventNameType name, ConstEventNameType category,
    TraceEventType type, TimeResolution start_time, ProcessID process_id,
    ThreadID thread_id, dftracer::Metadata* metadata) {
  if (!is_ready()) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  DFTRACER_LOG_DEBUG("BufferManager.log_counter_event %d", index);
  log_line([&](char* out, std::string* overflow) {
    return this->serializer->counter(out, index, name, category, type,
                                     start_time, process_id, thread_id,
                                     metadata, overflow);
  });
}

void LocalBufferManager::log_record(ConstEventNameType record_name,
                                    const dftracer::Metadata* fields,
                                    TraceEventType type, ProcessID process_id,
                                    ThreadID tid) {
  if (!is_ready()) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  log_line([&](char* out, std::string* overflow) {
    return this->serializer->record(out, record_name, fields, type, process_id,
                                    tid, overflow);
  });
}

void LocalBufferManager::log_record(ConstEventNameType record_name,
                                    const char* fields, TraceEventType type,
                                    ProcessID process_id, ThreadID tid) {
  if (!is_ready()) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  log_line([&](char* out, std::string* overflow) {
    return this->serializer->record(out, record_name, fields, type, process_id,
                                    tid, overflow);
  });
}

void LocalBufferManager::log_metadata_event(ConstEventNameType name,
                                            ConstEventNameType value,
                                            ConstEventNameType record_name,
                                            TraceEventType type,
                                            ProcessID process_id, ThreadID tid,
                                            bool is_string) {
  if (!is_ready()) return;
  DFTRACER_PROFILE_SCOPE(DFTRACER_PROFILE_PHASE(BUFFER));
  DFTRACER_LOG_DEBUG("BufferManager.log_metadata_event %s", value);
  log_line([&](char* out, std::string* overflow) {
    return this->serializer->metadata(out, name, value, record_name, type,
                                      process_id, tid, is_string, overflow);
  });
}

void LocalBufferManager::drain_events(Aggregator& aggregator, bool all,
                                      ProcessID process_id) {
  // One row at a time, so a long drain writes the buffer out instead of
  // running past its slack.
  struct ChunkRows : Aggregator::RowSink {
    explicit ChunkRows(LocalBufferManager& m) : self(m) {}
    char* row() override { return self.buffer + self.buffer_pos; }
    std::string* overflow() override { return &long_line; }
    void wrote(size_t size) override {
      if (long_line.empty()) return self.compress_and_write_if_needed(size);
      // The rows so far, then the long row as a member of its own.
      if (self.buffer_pos > 0) self.compress_and_write_if_needed(0, true);
      self.compress_and_store(*self.compressor, long_line.data(),
                              long_line.size());
      long_line = std::string();
    }
    LocalBufferManager& self;
    std::string long_line;
  } rows(*this);
  aggregator.drain(all, process_id, this->serializer->hostname(), rows);
}
}  // namespace dftracer
