//
// Created by hariharan on 8/8/22.
//

#ifndef DFTRACER_POSIX_H
#define DFTRACER_POSIX_H

#include <aio.h>
#include <brahma/brahma.h>
#include <dftracer/core/common/constants.h>
#include <dftracer/core/common/logging.h>
#include <dftracer/core/common/typedef.h>
#include <dftracer/core/df_logger.h>
#include <dftracer/core/utils/md5.h>
#include <dftracer/core/utils/posix_bypass.h>
#include <dftracer/core/utils/utils.h>
#include <dirent.h>
#include <fcntl.h>
#include <features.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <sys/sendfile.h>
#include <sys/statvfs.h>
#include <sys/uio.h>
#include <sys/wait.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace brahma {
class POSIXDFTracer : public POSIX {
 private:
  static bool stop_trace;
  static std::shared_ptr<POSIXDFTracer> instance;
  static std::shared_ptr<POSIXDFTracer>& instance_ref() {
    static auto* leaked_instance = new std::shared_ptr<POSIXDFTracer>();
    return *leaked_instance;
  }
  // One slot per descriptor number, allocated once at startup. Slots are
  // zero when the descriptor is not traced, and calloc leaves pages that are
  // never touched unused, so a large table costs address space only. Each
  // slot is atomic because threads open and close descriptors at once.
  size_t max_fd;
  std::atomic<HashType>* tracked_fd;
  static_assert(std::atomic<HashType>::is_always_lock_free,
                "calloc'd slots must be plain pointers");

  std::shared_ptr<DFTLogger> logger;
  bool trace_all_files;

  inline HashType is_traced(int fd, const char* func) {
    if (stop_trace) return NO_HASH_DEFAULT;
    if (fd < 0 || static_cast<size_t>(fd) >= max_fd) return NO_HASH_DEFAULT;
    HashType trace = tracked_fd[fd].load(std::memory_order_acquire);
    if (trace == NO_HASH_DEFAULT) {
      DFTRACER_LOG_DEBUG(
          "Calling POSIXDFTracer.is_traced for %s and"
          " fd %d trace %d",
          func, fd, trace != NO_HASH_DEFAULT);
    }
    return trace;
  }

  inline HashType is_traced(const char* filename, const char* func) {
    if (stop_trace) return NO_HASH_DEFAULT;
    filename = absolute_path(filename);
    if (trace_all_files) {
      return logger->hash_and_store(filename, METADATA_NAME_FILE_HASH);
    } else {
      const char* tracefile = is_traced_common(filename, func);
      if (tracefile != nullptr) {
        DFTRACER_LOG_DEBUG(
            "Calling POSIXDFTracer.is_traced with "
            "filename %s for %s trace %d",
            filename, func, tracefile != nullptr);
      }
      return logger->hash_and_store(tracefile, METADATA_NAME_FILE_HASH);
    }
  }

  struct AtRef {
    int dirfd;
    const char* path;
    AtRef(int d, const char* p) : dirfd(d), path(p) {}
  };

  // An AT_FDCWD or absolute path has no directory fd to look up, so those
  // are matched by path like the non-at variants.
  inline HashType is_traced(const AtRef& ref, const char* func) {
    if (ref.path != nullptr && (ref.dirfd == AT_FDCWD || ref.path[0] == '/'))
      return is_traced(ref.path, func);
    return is_traced(ref.dirfd, func);
  }

  inline int dir_fd(DIR* dir) {
    return dir == nullptr ? -1
                          : dftracer::POSIXBypass::get_instance().dirfd(dir);
  }

  inline void trace(int fd, HashType hash) {
    DFTRACER_LOG_DEBUG("Calling POSIXDFTracer.trace for %d and %s", fd, hash);
    if (fd < 0 || static_cast<size_t>(fd) >= max_fd) return;
    tracked_fd[fd].store(hash, std::memory_order_release);
  }

  inline void remove_trace(int fd) {
    DFTRACER_LOG_DEBUG("Calling POSIXDFTracer.remove_trace for %d", fd);
    // A vfork child's close loop (CPython subprocess on glibc < 2.34) must not
    // untrack the parent's open fds. Only close pays for the getpid syscall.
    if (fd < 0 || static_cast<size_t>(fd) >= max_fd || in_vfork_child()) return;
    tracked_fd[fd].store(NO_HASH_DEFAULT, std::memory_order_release);
  }

  // Writes only traced slots, so a wide range does not fault in the
  // untouched pages of the table.
  inline bool remove_trace_range(size_t first, size_t last) {
    if (stop_trace || max_fd == 0) return false;
    bool removed = false;
    for (size_t fd = first; fd <= last && fd < max_fd; ++fd) {
      if (tracked_fd[fd].load(std::memory_order_relaxed) != NO_HASH_DEFAULT) {
        tracked_fd[fd].store(NO_HASH_DEFAULT, std::memory_order_release);
        removed = true;
      }
    }
    return removed;
  }

  // A vfork child shares this process's memory and has not run the atfork
  // reinit, so it must neither log nor change the table.
  inline bool in_vfork_child() {
    if (logger == nullptr || !logger->is_active()) return false;
    ProcessID owner = logger->get_process_id();
    return owner > 0 && df_getpid() != owner;
  }

  // The first list entry whose fd is traced, or -1.
  template <typename T>
  inline int traced_aio_fd(T* const list[], int nent, const char* func) {
    for (int i = 0; i < nent; ++i) {
      if (list[i] != nullptr && is_traced(static_cast<int>(list[i]->aio_fildes),
                                          func) != NO_HASH_DEFAULT)
        return list[i]->aio_fildes;
    }
    return -1;
  }

  inline void record_exec_argv(bool trace, dftracer::EventDraft* metadata,
                               char* const argv[]) {
    if (!trace || !this->logger->include_metadata || metadata == nullptr ||
        argv == nullptr)
      return;
    dftracer::TracerScope dft_hash_scope;
    char key[32];
    for (size_t i = 0; argv[i] != nullptr; ++i) {
      HashType h =
          this->logger->hash_and_store(argv[i], METADATA_NAME_FILE_HASH);
      if (h == NO_HASH_DEFAULT) continue;
      int n =
          dftracer_logging_real_snprintf()(key, sizeof(key), "arg%zu_hash", i);
      if (n > 0 && static_cast<size_t>(n) < sizeof(key)) {
        metadata->set(std::string_view(key, static_cast<size_t>(n)), h);
      }
    }
  }

 public:
  POSIXDFTracer(bool trace_all, size_t table_size)
      : POSIX(),
        max_fd(table_size),
        tracked_fd(static_cast<std::atomic<HashType>*>(
            calloc(max_fd, sizeof(std::atomic<HashType>)))),
        trace_all_files(trace_all) {
    DFTRACER_LOG_DEBUG("POSIX class intercepted");
    if (tracked_fd == nullptr) {
      DFTRACER_LOG_ERROR("unable to allocate the descriptor table of %zu",
                         max_fd);
      max_fd = 0;
    }
    logger = DFT_LOGGER_INIT();
  }
  // File hash of a traced fd, or NO_HASH_DEFAULT; lets STDIO follow fdopen().
  HashType fd_hash(int fd) { return is_traced(fd, __FUNCTION__); }
  // Lets STDIO register the fd behind a FILE*, whose open and close happen
  // inside libc where no POSIX wrapper sees them. NO_HASH_DEFAULT untracks.
  void set_fd_hash(int fd, HashType hash) { trace(fd, hash); }

  void finalize() {
    if (stop_trace) return;
    DFTRACER_LOG_DEBUG("Finalizing POSIXDFTracer");
    stop_trace = true;
  }
  POSIXDFTracer(const POSIXDFTracer&) = delete;
  POSIXDFTracer& operator=(const POSIXDFTracer&) = delete;
  ~POSIXDFTracer() { free(tracked_fd); }
  static std::shared_ptr<POSIXDFTracer> get_instance(
      bool trace_all = false, size_t max_fd = DFT_DEFAULT_MAX_FD) {
    DFTRACER_LOG_DEBUG("POSIX class get_instance");
    auto& instance = instance_ref();
    if (!stop_trace && instance == nullptr) {
      instance = std::make_shared<POSIXDFTracer>(trace_all, max_fd);
      POSIX::set_instance(instance);
    }
    return instance;
  }

  int open(const char* pathname, int flags, ...) override;

  int creat(const char* path, mode_t mode) override;

  int creat64(const char* path, mode_t mode) override;

  int open64(const char* path, int flags, ...) override;

  int close(int fd) override;

  ssize_t write(int fd, const void* buf, size_t count) override;

  ssize_t read(int fd, void* buf, size_t count) override;

  off_t lseek(int fd, off_t offset, int whence) override;

  off64_t lseek64(int fd, off64_t offset, int whence) override;

  ssize_t pread(int fd, void* buf, size_t count, off_t offset) override;

  ssize_t pread64(int fd, void* buf, size_t count, off64_t offset) override;

  ssize_t pwrite(int fd, const void* buf, size_t count,
                 off64_t offset) override;

  ssize_t pwrite64(int fd, const void* buf, size_t count,
                   off64_t offset) override;

  int fsync(int fd) override;

  int fdatasync(int fd) override;

  int openat(int dirfd, const char* pathname, int flags, ...) override;

  void* mmap(void* addr, size_t length, int prot, int flags, int fd,
             off_t offset) override;

  void* mmap64(void* addr, size_t length, int prot, int flags, int fd,
               off64_t offset) override;

  int __xstat(int vers, const char* path, struct stat* buf) override;

  int __xstat64(int vers, const char* path, struct stat64* buf) override;

  int __lxstat(int vers, const char* path, struct stat* buf) override;

  int __lxstat64(int vers, const char* path, struct stat64* buf) override;

  int __fxstat(int vers, int fd, struct stat* buf) override;

  int __fxstat64(int vers, int fd, struct stat64* buf) override;

  int __fxstatat(int vers, int dirfd, const char* path, struct stat* buf,
                 int flags) override;

  int __fxstatat64(int vers, int dirfd, const char* path, struct stat64* buf,
                   int flags) override;

  int __xmknod(int vers, const char* path, mode_t mode, dev_t* dev) override;

  // _FORTIFY_SOURCE entry points: distro builds call these instead of
  // open/read/pread/readlink/getcwd/realpath.
  int __open_2(const char* path, int flags) override;

  int __open64_2(const char* path, int flags) override;

  int __openat_2(int dirfd, const char* path, int flags) override;

  int __openat64_2(int dirfd, const char* path, int flags) override;

  ssize_t __read_chk(int fd, void* buf, size_t count, size_t buflen) override;

  ssize_t __pread_chk(int fd, void* buf, size_t count, off_t offset,
                      size_t buflen) override;

  ssize_t __pread64_chk(int fd, void* buf, size_t count, off64_t offset,
                        size_t buflen) override;

  ssize_t __readlink_chk(const char* path, char* buf, size_t bufsize,
                         size_t buflen) override;

  ssize_t __readlinkat_chk(int dirfd, const char* path, char* buf,
                           size_t bufsize, size_t buflen) override;

  char* __getcwd_chk(char* buf, size_t size, size_t buflen) override;

  char* __realpath_chk(const char* path, char* resolved,
                       size_t resolvedlen) override;

  int mkdir(const char* pathname, mode_t mode) override;

  int rmdir(const char* pathname) override;

  int chdir(const char* path) override;

  int link(const char* oldpath, const char* newpath) override;

  int linkat(int fd1, const char* path1, int fd2, const char* path2,
             int flag) override;

  int unlink(const char* pathname) override;

  int symlink(const char* path1, const char* path2) override;

  int symlinkat(const char* path1, int fd, const char* path2) override;

  ssize_t readlink(const char* path, char* buf, size_t bufsize) override;

  ssize_t readlinkat(int fd, const char* path, char* buf,
                     size_t bufsize) override;

  int rename(const char* oldpath, const char* newpath) override;

  int chmod(const char* path, mode_t mode) override;

  int chown(const char* path, uid_t owner, gid_t group) override;

  int lchown(const char* path, uid_t owner, gid_t group) override;

  int utime(const char* filename, const utimbuf* buf) override;

  DIR* opendir(const char* name) override;

  int fcntl(int fd, int cmd, ...) override;

  int dup(int oldfd) override;

  int dup2(int oldfd, int newfd) override;

  int dup3(int oldfd, int newfd, int flags) override;

  int close_range(unsigned int first, unsigned int last, int flags) override;

  void closefrom(int lowfd) override;

  int mkfifo(const char* pathname, mode_t mode) override;

  mode_t umask(mode_t mask) override;

  int access(const char* path, int amode) override;

  int faccessat(int fd, const char* path, int amode, int flag) override;

  int remove(const char* pathname) override;

  int truncate(const char* pathname, off_t length) override;

  int ftruncate(int fd, off_t length) override;

  int execl(const char* pathname, const char* arg, ...) override;

  int execlp(const char* file, const char* arg, ...) override;

  int execv(const char* pathname, char* const argv[]) override;

  int execvp(const char* file, char* const argv[]) override;

  int execvpe(const char* file, char* const argv[],
              char* const envp[]) override;

  int fork() override;

  void exit(int status) override;

  void _exit(int status) override;

  // --- New overrides mirroring brahma's expanded POSIX interception surface
  // ---

  ssize_t readv(int fd, const struct iovec* iov, int iovcnt) override;

  ssize_t writev(int fd, const struct iovec* iov, int iovcnt) override;

  ssize_t preadv(int fd, const struct iovec* iov, int iovcnt,
                 off_t offset) override;

  ssize_t preadv64(int fd, const struct iovec* iov, int iovcnt,
                   off64_t offset) override;

  ssize_t pwritev(int fd, const struct iovec* iov, int iovcnt,
                  off_t offset) override;

  ssize_t pwritev64(int fd, const struct iovec* iov, int iovcnt,
                    off64_t offset) override;

  int statvfs(const char* path, struct statvfs* buf) override;

  int statvfs64(const char* path, struct statvfs64* buf) override;

  int fstatvfs(int fd, struct statvfs* buf) override;

  int fstatvfs64(int fd, struct statvfs64* buf) override;

  int flock(int fd, int operation) override;

  int execve(const char* pathname, char* const argv[],
             char* const envp[]) override;

  pid_t wait(int* wstatus) override;

  pid_t waitpid(pid_t pid, int* wstatus, int options) override;

  char* realpath(const char* path, char* resolved_path) override;

  int dirfd(DIR* dir) override;

  ssize_t sendfile(int out_fd, int in_fd, off_t* offset, size_t count) override;

  ssize_t sendfile64(int out_fd, int in_fd, off64_t* offset,
                     size_t count) override;

  ssize_t copy_file_range(int fd_in, off64_t* off_in, int fd_out,
                          off64_t* off_out, size_t len,
                          unsigned int flags) override;

  int closedir(DIR* dir) override;

  dirent* readdir(DIR* dir) override;

  dirent64* readdir64(DIR* dir) override;

  void rewinddir(DIR* dir) override;

  int mkdirat(int dirfd, const char* pathname, mode_t mode) override;

  int unlinkat(int dirfd, const char* pathname, int flags) override;

  int renameat(int olddirfd, const char* oldpath, int newdirfd,
               const char* newpath) override;

  int fchmod(int fd, mode_t mode) override;

  int fchmodat(int dirfd, const char* pathname, mode_t mode,
               int flags) override;

  int fchown(int fd, uid_t owner, gid_t group) override;

  int fchownat(int dirfd, const char* pathname, uid_t owner, gid_t group,
               int flags) override;

  int openat64(int dirfd, const char* pathname, int flags, ...) override;

  int fcntl64(int fd, int cmd, ...) override;

  int ftruncate64(int fd, off64_t length) override;

  int truncate64(const char* pathname, off64_t length) override;

  char* getcwd(char* buf, size_t size) override;

  int pipe(int pipefd[2]) override;

  long sysconf(int name) override;

  int munmap(void* addr, size_t len) override;

  int msync(void* addr, size_t len, int flags) override;

  int madvise(void* addr, size_t length, int advice) override;

  int mprotect(void* addr, size_t length, int prot) override;

  int mlock(const void* addr, size_t len) override;

  int munlock(const void* addr, size_t len) override;

  int mlockall(int flags) override;

  int munlockall(void) override;

  int mknod(const char* pathname, mode_t mode, dev_t dev) override;

  int stat(const char* path, struct stat* buf) override;

  int stat64(const char* path, struct stat64* buf) override;

  int lstat(const char* path, struct stat* buf) override;

  int lstat64(const char* path, struct stat64* buf) override;

  int fstat(int fd, struct stat* buf) override;

  int fstat64(int fd, struct stat64* buf) override;

  int fstatat(int dirfd, const char* path, struct stat* buf,
              int flags) override;

  int fstatat64(int dirfd, const char* path, struct stat64* buf,
                int flags) override;

  int posix_fadvise(int fd, off_t offset, off_t len, int advice) override;

  int posix_fadvise64(int fd, off64_t offset, off64_t len, int advice) override;

  int posix_fallocate(int fd, off_t offset, off_t len) override;

  int posix_fallocate64(int fd, off64_t offset, off64_t len) override;
  ssize_t preadv2(int fd, const struct iovec* iov, int iovcnt, off_t offset,
                  int flags) override;

  ssize_t pwritev2(int fd, const struct iovec* iov, int iovcnt, off_t offset,
                   int flags) override;

  ssize_t preadv64v2(int fd, const struct iovec* iov, int iovcnt,
                     off64_t offset, int flags) override;

  ssize_t pwritev64v2(int fd, const struct iovec* iov, int iovcnt,
                      off64_t offset, int flags) override;

  ssize_t splice(int fd_in, off64_t* off_in, int fd_out, off64_t* off_out,
                 size_t len, unsigned int flags) override;

  ssize_t tee(int fd_in, int fd_out, size_t len, unsigned int flags) override;

  ssize_t vmsplice(int fd, const struct iovec* iov, size_t nr_segs,
                   unsigned int flags) override;

  int fallocate(int fd, int mode, off_t offset, off_t len) override;

  int fallocate64(int fd, int mode, off64_t offset, off64_t len) override;

  ssize_t readahead(int fd, off64_t offset, size_t count) override;

  void sync(void) override;

  int syncfs(int fd) override;

  int sync_file_range(int fd, off64_t offset, off64_t nbytes,
                      unsigned int flags) override;

  int statx(int dirfd, const char* path, int flags, unsigned int mask,
            struct statx* buf) override;

  int statfs(const char* path, struct statfs* buf) override;

  int fstatfs(int fd, struct statfs* buf) override;

  int statfs64(const char* path, struct statfs64* buf) override;

  int fstatfs64(int fd, struct statfs64* buf) override;

  int mknodat(int dirfd, const char* path, mode_t mode, dev_t dev) override;

  int __xmknodat(int ver, int dirfd, const char* path, mode_t mode,
                 dev_t* dev) override;

  int euidaccess(const char* path, int mode) override;

  int eaccess(const char* path, int mode) override;

  int renameat2(int olddirfd, const char* oldpath, int newdirfd,
                const char* newpath, unsigned int flags) override;

  int mkfifoat(int dirfd, const char* path, mode_t mode) override;

  int lchmod(const char* path, mode_t mode) override;

  int utimes(const char* path, const struct timeval times[2]) override;

  int futimes(int fd, const struct timeval tv[2]) override;

  int lutimes(const char* path, const struct timeval tv[2]) override;

  int futimesat(int dirfd, const char* path,
                const struct timeval times[2]) override;

  int utimensat(int dirfd, const char* path, const struct timespec times[2],
                int flags) override;

  int futimens(int fd, const struct timespec times[2]) override;

  int fchdir(int fd) override;

  DIR* fdopendir(int fd) override;

  int readdir_r(DIR* dir, struct dirent* entry, struct dirent** res) override;

  int readdir64_r(DIR* dir, struct dirent64* entry,
                  struct dirent64** res) override;

  void seekdir(DIR* dir, long loc) override;

  long telldir(DIR* dir) override;

  int scandir(const char* dir, struct dirent*** namelist,
              int (*filter)(const struct dirent*),
              int (*compar)(const struct dirent**,
                            const struct dirent**)) override;

  int scandir64(const char* dir, struct dirent64*** namelist,
                int (*filter)(const struct dirent64*),
                int (*compar)(const struct dirent64**,
                              const struct dirent64**)) override;

  int scandirat(int dirfd, const char* dir, struct dirent*** namelist,
                int (*filter)(const struct dirent*),
                int (*compar)(const struct dirent**,
                              const struct dirent**)) override;

  int scandirat64(int dirfd, const char* dir, struct dirent64*** namelist,
                  int (*filter)(const struct dirent64*),
                  int (*compar)(const struct dirent64**,
                                const struct dirent64**)) override;

  int nftw(const char* path,
           int (*func)(const char*, const struct stat*, int, struct FTW*),
           int nopenfd, int flags) override;

  int nftw64(const char* path,
             int (*func)(const char*, const struct stat64*, int, struct FTW*),
             int nopenfd, int flags) override;

  ssize_t getdents64(int fd, void* buf, size_t count) override;

  void* mremap(void* old_addr, size_t old_size, size_t new_size, int flags,
               void* new_addr) override;

  int ioctl(int fd, unsigned long request, void* arg) override;

  int lockf(int fd, int cmd, off_t len) override;

  int lockf64(int fd, int cmd, off64_t len) override;

  int pipe2(int pipefd[2], int flags) override;

  int memfd_create(const char* name, unsigned int flags) override;

  int mkstemp(char* tmpl) override;

  int mkstemp64(char* tmpl) override;

  int mkostemp(char* tmpl, int flags) override;

  int mkostemp64(char* tmpl, int flags) override;

  int mkstemps(char* tmpl, int suffixlen) override;

  int mkstemps64(char* tmpl, int suffixlen) override;

  int mkostemps(char* tmpl, int suffixlen, int flags) override;

  int mkostemps64(char* tmpl, int suffixlen, int flags) override;

  char* mkdtemp(char* tmpl) override;

  ssize_t getxattr(const char* path, const char* name, void* value,
                   size_t size) override;

  ssize_t lgetxattr(const char* path, const char* name, void* value,
                    size_t size) override;

  ssize_t fgetxattr(int fd, const char* name, void* value,
                    size_t size) override;

  int setxattr(const char* path, const char* name, const void* value,
               size_t size, int flags) override;

  int lsetxattr(const char* path, const char* name, const void* value,
                size_t size, int flags) override;

  int fsetxattr(int fd, const char* name, const void* value, size_t size,
                int flags) override;

  ssize_t listxattr(const char* path, char* list, size_t size) override;

  ssize_t llistxattr(const char* path, char* list, size_t size) override;

  ssize_t flistxattr(int fd, char* list, size_t size) override;

  int removexattr(const char* path, const char* name) override;

  int lremovexattr(const char* path, const char* name) override;

  int fremovexattr(int fd, const char* name) override;

  int aio_read(struct aiocb* cb) override;

  int aio_write(struct aiocb* cb) override;

  int aio_error(const struct aiocb* cb) override;

  ssize_t aio_return(struct aiocb* cb) override;

  int aio_fsync(int op, struct aiocb* cb) override;

  int aio_cancel(int fd, struct aiocb* cb) override;

  int aio_suspend(const struct aiocb* const list[], int nent,
                  const struct timespec* timeout) override;

  int lio_listio(int mode, struct aiocb* const list[], int nent,
                 struct sigevent* sig) override;

  int aio_read64(struct aiocb64* cb) override;

  int aio_write64(struct aiocb64* cb) override;

  int aio_error64(const struct aiocb64* cb) override;

  ssize_t aio_return64(struct aiocb64* cb) override;

  int aio_fsync64(int op, struct aiocb64* cb) override;

  int aio_cancel64(int fd, struct aiocb64* cb) override;

  int aio_suspend64(const struct aiocb64* const list[], int nent,
                    const struct timespec* timeout) override;

  int lio_listio64(int mode, struct aiocb64* const list[], int nent,
                   struct sigevent* sig) override;
};

}  // namespace brahma
#endif  // DFTRACER_POSIX_H
