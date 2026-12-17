#pragma once
#include <dftracer/core/common/logging.h>
#include <dftracer/core/common/singleton.h>
#include <dftracer/core/utils/configuration_manager.h>
#include <dftracer/core/utils/posix_bypass.h>
#include <dftracer/core/utils/stdio_bypass.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace dftracer {
class STDIOWriter {
 public:
  STDIOWriter()
      : max_size_(0),
        fh_(nullptr),
        fd_(-1),
        open_failed_(false),
        write_failed_(false) {}

  bool initialize(const char* filename) {
    auto& posix_bypass = POSIXBypass::get_instance();
    posix_bypass.initialize();
    auto& stdio_bypass = STDIOBypass::get_instance();
    stdio_bypass.initialize();

    if (fh_ != nullptr) {
      // Re-invoked after fork: close the inherited fd via POSIXBypass to avoid
      // fflush/flockfile on a FILE* whose internal lock state came from parent.
      int fd = fd_ >= 0 ? fd_ : stdio_bypass.fileno(fh_);
      fh_ = nullptr;
      fd_ = -1;
      if (fd >= 0) posix_bypass.close(fd);
    }
    filename_ = (filename != nullptr) ? filename : "";
    auto conf =
        dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
    max_size_ = conf->write_buffer_size;
    fh_ = stdio_bypass.fopen(filename_.c_str(), "ab+");
    if (fh_ == nullptr) {
      open_failed_ = true;
      write_failed_ = false;
      DFTRACER_LOG_LOSS("unable to create log file %s: errno=%d (%s)",
                        filename_.c_str(), errno,
                        strerror(errno));  // GCOVR_EXCL_LINE
      return false;
    }
    fd_ = stdio_bypass.fileno(fh_);
    open_failed_ = false;
    write_failed_ = false;
    // Unbuffered so POSIX write(2) retries short writes and EINTR without
    // losing buffered bytes inside glibc stdio on EINTR.
    stdio_bypass.setvbuf(fh_, NULL, _IONBF, 0);
    DFTRACER_LOG_INFO("created log file %s", filename_.c_str());
    return true;
  }

  void initialize() {}

  ~STDIOWriter() {}

  bool flush() {
    if (fh_ == nullptr) {
      DFTRACER_LOG_LOSS("unable to flush log file %s: file not open",
                        filename_.c_str());  // GCOVR_EXCL_LINE
      return false;
    }
    auto& stdio_bypass = STDIOBypass::get_instance();
    stdio_bypass.flockfile(fh_);
    const int err = flush_file();
    stdio_bypass.funlockfile(fh_);
    return flushed(err);
  }

  bool finalize(uint64_t /*index*/ = 0) {
    if (fh_ == nullptr) {
      if (open_failed_) {
        open_failed_ = false;
        return false;
      }
      return true;
    }
    DFTRACER_LOG_INFO("Finalizing STDIOWriter");
    auto& stdio_bypass = STDIOBypass::get_instance();
    bool ok = !write_failed_;
    if (!flushed(flush_file())) ok = false;
    long file_size = -1;
    if (stdio_bypass.fseek(fh_, 0, SEEK_END) == 0) {
      file_size = stdio_bypass.ftell(fh_);
    }
    errno = 0;
    int status = stdio_bypass.fclose(fh_);
    const int close_err = errno;
    fh_ = nullptr;
    fd_ = -1;
    write_failed_ = false;
    if (status != 0) {
      DFTRACER_LOG_LOSS("unable to close log file %s: errno=%d (%s)",
                        filename_.c_str(), close_err,
                        strerror(close_err));  // GCOVR_EXCL_LINE
      ok = false;
    }
    if (ok && file_size == 0 && !filename_.empty()) {
      auto& posix_bypass = POSIXBypass::get_instance();
      posix_bypass.initialize();
      posix_bypass.unlink(filename_.c_str());
    }
    return ok;
  }

  size_t write(const char* data, size_t len, bool force = false) {
    if (len == 0) return 0;
    if (fh_ == nullptr || fd_ < 0 || data == nullptr) {
      DFTRACER_LOG_LOSS(
          "unable to write %zu bytes to log file %s: file not open", len,
          filename_.c_str());  // GCOVR_EXCL_LINE
      write_failed_ = true;
      return 0;
    }
    if (!force && len < max_size_) return 0;
    auto& stdio_bypass = STDIOBypass::get_instance();
    auto& posix_bypass = POSIXBypass::get_instance();
    stdio_bypass.flockfile(fh_);
    size_t total = posix_bypass.write_all(fd_, data, len);
    const int err = total < len ? errno : 0;
    if (total < len && total > 0) {
      // Cut the partial member off, so the members after it stay readable.
      const off_t end = posix_bypass.lseek(fd_, 0, SEEK_CUR);
      int cut = -1;
      if (end >= static_cast<off_t>(total)) {
        do {
          cut = posix_bypass.ftruncate(fd_, end - total);
        } while (cut != 0 && errno == EINTR);
      }
      if (cut == 0 && posix_bypass.lseek(fd_, end - total, SEEK_SET) >= 0)
        total = 0;
    }
    stdio_bypass.funlockfile(fh_);
    if (total < len) {
      write_failed_ = true;
      DFTRACER_LOG_LOSS(
          "unable to write log file %s: lost %zu bytes, %zu of them left "
          "as a partial member (errno=%d: %s)",
          filename_.c_str(), len, total, err,
          strerror(err));  // GCOVR_EXCL_LINE
    }
    return total;
  }

 private:
  // fflush, retried on EINTR: 0, or the errno of the failure. The caller
  // holds the file lock or owns fh_.
  int flush_file() {
    auto& stdio_bypass = STDIOBypass::get_instance();
    int rc = 0;
    int err = 0;
    do {
      errno = 0;
      rc = stdio_bypass.fflush(fh_);
      err = errno;
    } while (rc != 0 && err == EINTR);
    return rc == 0 ? 0 : (err != 0 ? err : EIO);
  }

  // Reports a flush_file error; call it with no file lock held.
  bool flushed(int err) {
    if (err == 0) return true;
    DFTRACER_LOG_LOSS("unable to flush log file %s: errno=%d (%s)",
                      filename_.c_str(), err,
                      strerror(err));  // GCOVR_EXCL_LINE
    return false;
  }

  std::string filename_;
  size_t max_size_;
  FILE* fh_;
  int fd_;
  bool open_failed_;
  bool write_failed_;
};
}  // namespace dftracer
