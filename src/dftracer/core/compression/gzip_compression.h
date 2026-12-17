#ifndef DFTRACER_COMPRESSION_GZIP_COMPRESSION_H
#define DFTRACER_COMPRESSION_GZIP_COMPRESSION_H

#include <dftracer/core/common/logging.h>
#include <isa-l/igzip_lib.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>

namespace dftracer {
/**
 * Compresses a buffer into one gzip member with ISA-L (igzip). Every call
 * produces one complete member, so members can be concatenated in any order
 * and decompressed independently.
 */
class GzipCompression {
 public:
  /**
   * A member ends a deflate block every this many input bytes, so a reader's
   * index (bit offset and window at a block end) can start inside a member:
   * a whole member in one block would make it decode up to 4 MiB per seek.
   */
  static constexpr size_t kBlockBytes = 256u << 10;

  GzipCompression() = default;
  GzipCompression(const GzipCompression&) = delete;
  GzipCompression& operator=(const GzipCompression&) = delete;
  ~GzipCompression() { finalize(); }

  // chunk_size: the largest input compress() is usually given. level: as zlib
  // counts it (0-9); ISA-L's level 0 for 0 and its level 1 for every other,
  // since its higher levels are much slower for little gain on trace text.
  int initialize(size_t chunk_size, int level = 1) {
    finalize();
    level_ = level <= 0 ? 0 : 1;
    level_buf_size_ =
        level_ == 0 ? ISAL_DEF_LVL0_DEFAULT : ISAL_DEF_LVL1_DEFAULT;
    level_buf_.reset(new (std::nothrow) uint8_t[level_buf_size_]);
    stream_.reset(new (std::nothrow) isal_zstream);
    if (level_buf_ == nullptr || stream_ == nullptr) {
      DFTRACER_LOG_LOSS("Failed to initialize ISA-L (level %d)", level);
      finalize();
      return -1;
    }
    base_size_ = bound(chunk_size);
    if (!reserve(base_size_)) {
      DFTRACER_LOG_LOSS("no memory for a %zu byte gzip output buffer",
                        base_size_);
      finalize();
      return -1;
    }
    return 0;
  }

  /**
   * Compresses `size` bytes at `data` into one member and returns it, or an
   * empty view on failure. The view points into this object and holds until
   * the next call. Any size works: the output grows until the member fits.
   */
  std::string_view compress(const char* data, size_t size) {
    if (stream_ == nullptr) return {};
    // A huge member grew the output; a normal one gives that memory back.
    const size_t need = bound(size);
    if (out_size_ > base_size_ && need <= base_size_) reserve(base_size_);
    if (need > out_size_ && !reserve(need)) return {};
    for (;;) {
      bool full = false;
      const size_t n = deflate(data, size, &full);
      if (n > 0)
        return std::string_view(reinterpret_cast<const char*>(out_.get()), n);
      if (!full || !reserve(out_size_ * 2)) break;
    }
    return {};  // The caller logs the loss.
  }

  int finalize() {
    stream_.reset();
    level_buf_.reset();
    return 0;
  }

  // Room for a member of data that does not compress: deflate's stored
  // blocks add 5 bytes per 64 KiB, each SYNC_FLUSH at most 5 more, and the
  // gzip header and trailer 18. Only a first guess: compress() grows past it.
  static size_t bound(size_t n) {
    return n + (n / 65535 + n / kBlockBytes + 2) * 5 + 18 + 1024;
  }

 private:
  // One member into out_; 0 on failure, with `full` set when out_ ran out.
  // avail_in and avail_out are u32, so both are fed in pieces.
  size_t deflate(const char* data, size_t size, bool* full) {
    isal_zstream& s = *stream_;
    isal_deflate_init(&s);
    s.gzip_flag = IGZIP_GZIP;
    s.level = level_;
    s.level_buf = level_buf_.get();
    s.level_buf_size = level_buf_size_;
    s.next_out = out_.get();
    s.avail_out = 0;
    size_t at = 0;
    do {
      const size_t n = std::min(kBlockBytes, size - at);
      s.next_in = reinterpret_cast<uint8_t*>(const_cast<char*>(data + at));
      s.avail_in = static_cast<uint32_t>(n);
      at += n;
      s.end_of_stream = at == size;
      s.flush = s.end_of_stream ? NO_FLUSH : SYNC_FLUSH;
      for (;;) {
        if (s.avail_out == 0) {
          const size_t used = static_cast<size_t>(s.next_out - out_.get());
          if (used == out_size_) {
            *full = true;
            return 0;
          }
          s.avail_out = static_cast<uint32_t>(
              std::min<size_t>(out_size_ - used, UINT32_MAX));
        }
        const uint8_t* before = s.next_out;
        if (isal_deflate(&s) != COMP_OK) return 0;
        if (s.avail_in != 0) continue;
        if (!s.end_of_stream || s.internal_state.state == ZSTATE_END) break;
        // Not done with room left and nothing written: it will not finish.
        if (s.avail_out != 0 && s.next_out == before) return 0;
      }
    } while (at < size);
    return static_cast<size_t>(s.next_out - out_.get());
  }

  // Not zero-filled, so a page costs memory only once a member reaches it.
  bool reserve(size_t size) {
    out_.reset();  // Free first, so a grow or shrink never holds both.
    out_.reset(new (std::nothrow) uint8_t[size]);
    out_size_ = out_ != nullptr ? size : 0;
    return out_ != nullptr;
  }

  std::unique_ptr<isal_zstream> stream_;
  std::unique_ptr<uint8_t[]> level_buf_;
  uint32_t level_buf_size_ = 0;
  uint32_t level_ = 1;
  std::unique_ptr<uint8_t[]> out_;
  size_t out_size_ = 0;
  size_t base_size_ = 0;
};
}  // namespace dftracer

#endif  // DFTRACER_COMPRESSION_GZIP_COMPRESSION_H
