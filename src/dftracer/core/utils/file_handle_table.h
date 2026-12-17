#ifndef DFTRACER_UTILS_FILE_HANDLE_TABLE_H
#define DFTRACER_UTILS_FILE_HANDLE_TABLE_H

#include <dftracer/core/common/constants.h>
#include <dftracer/core/common/typedef.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <new>
#include <unordered_map>

namespace dftracer {

// Lock-free FILE* -> file hash table on the common path. Fixed calloc'd slots
// use empty -> key -> tombstone states so lookups stop at the first empty slot.
// Misses when the probe window is full or calloc fails spill into a mutex-
// guarded overflow map checked only while overflow_count_ > 0.
class FileHandleTable {
 public:
  static constexpr size_t kSlotBits = 16;
  static constexpr size_t kSlots = size_t{1} << kSlotBits;
  static constexpr size_t kProbe = 16;

  explicit FileHandleTable(bool allocate_slots = true)
      : slots_(allocate_slots ? static_cast<Slot*>(calloc(kSlots, sizeof(Slot)))
                              : nullptr),
        live_(0),
        overflow_count_(0) {}
  ~FileHandleTable() { free(slots_); }
  FileHandleTable(const FileHandleTable&) = delete;
  FileHandleTable& operator=(const FileHandleTable&) = delete;

  // Inserts or updates fh. Returns false only if fh is null or overflow
  // allocation fails.
  bool insert(const void* fh, HashType hash) {
    if (fh == nullptr) return false;
    const uintptr_t key = reinterpret_cast<uintptr_t>(fh);
    if (slots_ != nullptr) {
      if (Slot* slot = find_slot(key)) {
        slot->hash.store(hash, std::memory_order_release);
        return true;
      }
      if (__builtin_expect(overflow_count_.load(std::memory_order_acquire) != 0,
                           0)) {
        std::lock_guard<std::mutex> lock(overflow_mtx_);
        auto it = overflow_.find(key);
        if (it != overflow_.end()) {
          it->second = hash;
          return true;
        }
      }
      const size_t first = home_slot(key);
      for (size_t i = 0; i < kProbe; ++i) {
        Slot& slot = slots_[(first + i) & (kSlots - 1)];
        uintptr_t current = slot.key.load(std::memory_order_relaxed);
        while (current == kEmpty || current == kTombstone) {
          if (slot.key.compare_exchange_weak(current, key,
                                             std::memory_order_acq_rel,
                                             std::memory_order_relaxed)) {
            slot.hash.store(hash, std::memory_order_release);
            live_.fetch_add(1, std::memory_order_relaxed);
            return true;
          }
        }
      }
    }
    return insert_overflow(key, hash);
  }

  HashType find(const void* fh) const {
    if (fh == nullptr) return NO_HASH_DEFAULT;
    const uintptr_t key = reinterpret_cast<uintptr_t>(fh);
    if (slots_ != nullptr) {
      Slot* slot = find_slot(key);
      if (slot != nullptr) return slot->hash.load(std::memory_order_acquire);
    }
    if (__builtin_expect(overflow_count_.load(std::memory_order_acquire) == 0,
                         1))
      return NO_HASH_DEFAULT;
    std::lock_guard<std::mutex> lock(overflow_mtx_);
    auto it = overflow_.find(key);
    return it == overflow_.end() ? NO_HASH_DEFAULT : it->second;
  }

  void erase(const void* fh) {
    if (fh == nullptr) return;
    const uintptr_t key = reinterpret_cast<uintptr_t>(fh);
    if (slots_ != nullptr) {
      if (Slot* slot = find_slot(key)) {
        slot->hash.store(NO_HASH_DEFAULT, std::memory_order_relaxed);
        slot->key.store(kTombstone, std::memory_order_release);
        live_.fetch_sub(1, std::memory_order_relaxed);
        return;
      }
    }
    if (__builtin_expect(overflow_count_.load(std::memory_order_acquire) == 0,
                         1))
      return;
    std::lock_guard<std::mutex> lock(overflow_mtx_);
    if (overflow_.erase(key) > 0) {
      overflow_count_.fetch_sub(1, std::memory_order_release);
      live_.fetch_sub(1, std::memory_order_relaxed);
    }
  }

  // Fork hooks for callers that hold a long-lived table across fork().
  void lock_for_fork() { overflow_mtx_.lock(); }
  void unlock_in_parent() { overflow_mtx_.unlock(); }
  void reset_in_child() { new (&overflow_mtx_) std::mutex(); }

  // The first slot probed for a key. malloc aligns a FILE to 16 bytes and
  // std::hash on a pointer is the pointer, so the slot comes from the top
  // bits of a multiplicative hash instead.
  static size_t home_slot(uintptr_t key) {
    return static_cast<size_t>(
        (static_cast<uint64_t>(key) * 0x9E3779B97F4A7C15ull) >>
        (64 - kSlotBits));
  }

  bool empty() const { return live_.load(std::memory_order_relaxed) == 0; }

 private:
  struct Slot {
    std::atomic<uintptr_t> key;
    std::atomic<HashType> hash;
  };
  static_assert(std::atomic<uintptr_t>::is_always_lock_free &&
                    std::atomic<HashType>::is_always_lock_free,
                "calloc'd slots need lock-free atomics");
  static constexpr uintptr_t kEmpty = 0;
  static constexpr uintptr_t kTombstone = 1;

  Slot* find_slot(uintptr_t key) const {
    const size_t first = home_slot(key);
    for (size_t i = 0; i < kProbe; ++i) {
      Slot& slot = slots_[(first + i) & (kSlots - 1)];
      uintptr_t current = slot.key.load(std::memory_order_acquire);
      if (current == key) return &slot;
      if (current == kEmpty) return nullptr;
    }
    return nullptr;
  }

  bool insert_overflow(uintptr_t key, HashType hash) noexcept {
    try {
      std::lock_guard<std::mutex> lock(overflow_mtx_);
      auto [it, inserted] = overflow_.insert_or_assign(key, hash);
      (void)it;
      if (inserted) {
        overflow_count_.fetch_add(1, std::memory_order_release);
        live_.fetch_add(1, std::memory_order_relaxed);
      }
      return true;
    } catch (...) {
      return false;
    }
  }

  Slot* slots_;
  std::atomic<long> live_;
  std::atomic<size_t> overflow_count_;
  mutable std::mutex overflow_mtx_;
  std::unordered_map<uintptr_t, HashType> overflow_;
};

}  // namespace dftracer

#endif  // DFTRACER_UTILS_FILE_HANDLE_TABLE_H
