#ifndef DFTRACER_SERVICE_PIPELINE_NODE_TRACE_FILE_H
#define DFTRACER_SERVICE_PIPELINE_NODE_TRACE_FILE_H

#include <dftracer/core/buffer/chunk_sink.h>
#include <dftracer/core/common/logging.h>
#include <dftracer/core/compression/gzip_compression.h>
#include <fcntl.h>
#include <isa-l/igzip_lib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace dftracer {

/**
 * The node's trace, written by every drain thread at once. Each write reserves
 * its range under a short lock (every write is a whole chunk) and then
 * pwrite()s into it without one, so writers never wait on each other's I/O.
 * Every chunk is a complete gzip member, and members concatenated in any order
 * are a valid .pfw.gz.
 *
 * Once a file holds `rollover_bytes` the next write opens the next file,
 * <base>-1.pfw.gz, -2, ... next to the first (<base>.pfw.gz), so no member
 * ever spans two files and a reader on a parallel filesystem can split a
 * node's trace across files.
 */
class NodeTraceFile {
 public:
  ~NodeTraceFile() { close(); }

  bool open(const std::string& path, uint64_t rollover_bytes = 0) {
    rollover_ = rollover_bytes;
    base_ = path;
    const std::string ext = ".pfw.gz";
    if (base_.size() > ext.size() &&
        base_.compare(base_.size() - ext.size(), ext.size(), ext) == 0)
      base_.resize(base_.size() - ext.size());
    std::lock_guard<std::mutex> lock(mtx_);
    return open_file(path);
  }

  bool is_open() const { return fd_ >= 0; }
  /** The first file; paths() lists every file written. */
  const std::string& path() const { return path_; }
  const std::vector<std::string>& paths() const { return paths_; }

  /** Write `len` bytes as one unit. Thread-safe. */
  bool write(const char* data, size_t len) {
    if (len == 0) return fd_ >= 0;
    int fd;
    off_t offset;
    if (!reserve(len, fd, offset)) return false;
    return write_at(fd, data, len, offset);
  }

  /** Copy complete members from a locked spill. Keep partial files for
   * recovery. */
  bool append_members(int in, uint64_t& copied) {
    struct stat st;
    if (::fstat(in, &st) != 0 || st.st_size <= 0 || !S_ISREG(st.st_mode))
      return false;
    const size_t size = static_cast<size_t>(st.st_size);
    std::vector<char> buf(std::min<size_t>(size, 4u << 20));
    auto read_at = [&](size_t pos, size_t limit) {
      ssize_t n;
      do {
        n = ::pread(in, buf.data(), std::min(buf.size(), limit - pos), pos);
      } while (n < 0 && errno == EINTR);
      return n > 0 ? static_cast<size_t>(n) : 0;
    };
    const size_t complete =
        scan_members(size, [&](size_t pos, const char*& data) {
          data = buf.data();
          return read_at(pos, size);
        });
    int fd;
    off_t offset;
    if (!complete || !reserve(complete, fd, offset)) return false;
    for (size_t pos = 0; pos < complete;) {
      size_t n = read_at(pos, complete);
      if (!n || !write_at(fd, buf.data(), n, offset + pos)) {
        // Spill replay runs alone at stop. Leave no partial member ahead
        // of the next spill, even if this read or write failed mid-copy.
        if (::ftruncate(fd, offset) != 0) {
          DFTRACER_LOG_LOSS("cannot remove partial spill from %s",
                            path_.c_str());
        }
        size_ -= complete;
        total_.fetch_sub(complete, std::memory_order_relaxed);
        return false;
      }
      pos += n;
    }
    if (!sync_file(fd)) return false;
    copied += complete;
    return complete == size;
  }

  /** After the last write: make it durable and close. */
  void close() {
    std::lock_guard<std::mutex> lock(mtx_);
    for (int fd : fds_) {
      sync_file(fd);
      if (::close(fd) != 0) {
        std::fprintf(stderr, "[DFTRACER] close %s failed: %s\n", path_.c_str(),
                     std::strerror(errno));
      }
    }
    fds_.clear();
    fd_ = -1;
  }

  uint64_t bytes() const { return total_.load(std::memory_order_relaxed); }

  /** Length of the leading run of complete, valid gzip members in data. */
  static size_t complete_members(const char* data, size_t len) {
    return scan_members(len, [&](size_t pos, const char*& next) {
      next = data + pos;
      return std::min<size_t>(len - pos, UINT32_MAX);
    });
  }

 private:
  bool sync_file(int fd) {
    while (::fsync(fd) != 0) {
      if (errno == EINTR) continue;
      std::fprintf(stderr, "[DFTRACER] sync %s failed: %s\n", path_.c_str(),
                   std::strerror(errno));
      return false;
    }
    return true;
  }

  template <class Read>
  static size_t scan_members(size_t len, Read read) {
    auto state = std::make_unique<inflate_state>();
    std::vector<uint8_t> out(1u << 20);
    size_t done = 0, pos = 0;
    uint8_t* next = nullptr;
    uint32_t left = 0;
    while (done < len) {
      isal_inflate_init(state.get());
      state->crc_flag = ISAL_GZIP;
      state->next_in = next;
      state->avail_in = left;
      while (state->block_state != ISAL_BLOCK_FINISH) {
        if (state->avail_in == 0 && pos < len) {
          const char* data;
          size_t n = read(pos, data);
          if (!n) return done;
          state->next_in = reinterpret_cast<uint8_t*>(const_cast<char*>(data));
          state->avail_in = static_cast<uint32_t>(n);
          pos += n;
        }
        state->next_out = out.data();
        state->avail_out = static_cast<uint32_t>(out.size());
        const uint32_t before = state->avail_in;
        if (isal_inflate(state.get()) != ISAL_DECOMP_OK ||
            (before == state->avail_in && state->avail_out == out.size() &&
             state->block_state != ISAL_BLOCK_FINISH))
          return done;
      }
      next = state->next_in;
      left = state->avail_in;
      if (pos - left <= done) break;
      done = pos - left;
    }
    return done;
  }

  bool open_file(const std::string& path) {
    const int fd =
        ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
      std::fprintf(stderr, "[DFTRACER] cannot create node trace %s: %s\n",
                   path.c_str(), std::strerror(errno));
      return false;
    }
    // Earlier files stay open: a write reserved in one may still be running.
    fds_.push_back(fd);
    fd_ = fd;
    size_ = 0;
    if (paths_.empty()) path_ = path;
    paths_.push_back(path);
    return true;
  }

  bool reserve(size_t len, int& fd, off_t& offset) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (fd_ < 0) {
      DFTRACER_LOG_LOSS("closed node trace: cannot write %zu bytes", len);
      return false;
    }
    if (rollover_ != 0 && size_ != 0 && size_ + len > rollover_ &&
        !open_file(base_ + "-" + std::to_string(paths_.size()) + ".pfw.gz")) {
      DFTRACER_LOG_WARN("rollover failed, keeping %zu bytes in current trace",
                        len);
    }
    fd = fd_;
    offset = static_cast<off_t>(size_);
    size_ += len;
    total_.fetch_add(len, std::memory_order_relaxed);
    return true;
  }

  bool write_at(int fd, const char* data, size_t len, off_t offset) {
    while (len > 0) {
      const ssize_t n = ::pwrite(fd, data, len, offset);
      if (n <= 0) {
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) errno = EIO;
        std::fprintf(
            stderr,
            "[DFTRACER] write to node trace %s failed (%zu bytes left): %s\n",
            path_.c_str(), len, std::strerror(errno));
        return false;
      }
      data += n;
      len -= static_cast<size_t>(n);
      offset += n;
    }
    return true;
  }

  std::mutex mtx_;  // guards the fields below but total_
  int fd_ = -1;
  std::vector<int> fds_;
  std::string base_;
  std::string path_;
  std::vector<std::string> paths_;
  uint64_t rollover_ = 0;
  uint64_t size_ = 0;  // of the current file
  std::atomic<uint64_t> total_{0};
};

/**
 * A drain thread's output chunk: the JSON lines of whatever producers it
 * replays, compressed into one gzip member and written to the node file when
 * it reaches `capacity`, gets old, or the thread goes idle. It is the
 * ChunkSink of the LaneBuffer attached to it.
 */
class ChunkWriter : public ChunkSink {
 public:
  ChunkWriter(NodeTraceFile& file, size_t capacity, int level)
      : file_(file),
        capacity_(capacity),
        // Slack for the record, or the aggregates, that cross `capacity`.
        alloc_(capacity + (capacity < (1u << 20) ? (1u << 20) : capacity)),
        data_(new char[alloc_]) {
    gzip_.initialize(alloc_, level);
  }
  ~ChunkWriter() override { gzip_.finalize(); }

  char* data() { return data_.get(); }
  size_t used() const { return used_; }
  size_t capacity() const { return capacity_; }

  /** Record how much of the chunk is filled after a replay. */
  void set_used(size_t used, uint64_t now_ns) {
    if (used_ == 0 && used != 0) first_ns_ = now_ns;
    used_ = used;
  }

  /** Compress and write the first `len` bytes of `chunk` (== data()). */
  void flush(char* chunk, size_t len) override {
    json_bytes_ += len;
    const std::string_view member = gzip_.compress(chunk, len);
    if (!member.empty() && file_.write(member.data(), member.size())) {
      file_bytes_ += member.size();
      ++chunks_;
    } else {
      const char* operation = member.empty() ? "compression" : "write";
      std::fprintf(stderr,
                   "[DFTRACER] node trace %s failed, lost %zu JSON bytes\n",
                   operation, len);
    }
    used_ = 0;
    first_ns_ = 0;
  }

  void flush() {
    if (used_ != 0) flush(data(), used_);
  }

  /** Flush if the oldest line in the chunk is at least `age_ns` old. */
  void flush_if_older(uint64_t now_ns, uint64_t age_ns) {
    if (used_ != 0 && now_ns - first_ns_ >= age_ns) flush();
  }

  uint64_t chunks() const { return chunks_; }
  uint64_t json_bytes() const { return json_bytes_; }
  uint64_t file_bytes() const { return file_bytes_; }

 private:
  NodeTraceFile& file_;
  size_t capacity_;
  size_t alloc_;
  std::unique_ptr<char[]> data_;
  GzipCompression gzip_;
  size_t used_ = 0;
  uint64_t first_ns_ = 0;
  uint64_t chunks_ = 0;
  uint64_t json_bytes_ = 0;
  uint64_t file_bytes_ = 0;
};

}  // namespace dftracer

#endif  // DFTRACER_SERVICE_PIPELINE_NODE_TRACE_FILE_H
