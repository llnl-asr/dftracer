#include <dftracer/core/df_logger.h>
#include <dftracer/core/utils/configuration_manager.h>
#include <limits.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "check.h"
#include "test_files.h"

namespace {

void test_long_hash_and_store(const std::string& dir) {
  const std::string trace_path = dir + "/long_hash.pfw.gz";
  auto conf =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  conf->enable = true;
  conf->metadata = true;

  DFTLogger logger;
  logger.update_log_file(trace_path, "test_logger_hash", "cmd");

  DFT_CHECK(logger.hash_and_store(static_cast<const char*>(nullptr),
                                  METADATA_NAME_FILE_HASH) == NO_HASH_DEFAULT);

  // Common short path uses stack buffer.
  const std::string short_path = "/tmp/short_path_entry";
  HashType h_short =
      logger.hash_and_store(short_path.c_str(), METADATA_NAME_FILE_HASH);
  DFT_CHECK(h_short != NO_HASH_DEFAULT);
  DFT_CHECK(logger.has_hash(short_path) == h_short);
  DFT_CHECK(logger.hash_and_store(short_path.c_str(),
                                  METADATA_NAME_FILE_HASH) == h_short);

  // Two paths sharing PATH_MAX bytes and differing only past PATH_MAX must get
  // distinct hashes and keep their full text in the cache and trace.
  const std::string prefix = "/" + std::string(PATH_MAX + 64, 'a') + "/";
  const std::string long_a = prefix + "tail_alpha_unique";
  const std::string long_b = prefix + "tail_beta_unique";
  DFT_CHECK(long_a.size() > PATH_MAX);
  DFT_CHECK(long_b.size() > PATH_MAX);

  HashType h_a = logger.hash_and_store(long_a.c_str(), METADATA_NAME_FILE_HASH);
  HashType h_b = logger.hash_and_store(long_b.c_str(), METADATA_NAME_FILE_HASH);
  DFT_CHECK(h_a != NO_HASH_DEFAULT);
  DFT_CHECK(h_b != NO_HASH_DEFAULT);
  DFT_CHECK(std::strcmp(h_a, h_b) != 0);
  DFT_CHECK(logger.has_hash(long_a) == h_a);
  DFT_CHECK(logger.has_hash(long_b) == h_b);
  DFT_CHECK(logger.hash_and_store(long_a.c_str(), METADATA_NAME_FILE_HASH) ==
            h_a);

  // Long command string past PATH_MAX via METADATA_NAME_STRING_HASH.
  const std::string long_cmd = std::string(PATH_MAX + 128, 'c') + " --end-flag";
  HashType h_cmd =
      logger.hash_and_store(long_cmd.c_str(), METADATA_NAME_STRING_HASH);
  DFT_CHECK(h_cmd != NO_HASH_DEFAULT);
  DFT_CHECK(logger.has_hash(long_cmd) == h_cmd);

  logger.finalize();

  const std::string trace = read_gzip_file(trace_path);
  DFT_CHECK(trace.find(long_a) != std::string::npos);
  DFT_CHECK(trace.find(long_b) != std::string::npos);
  DFT_CHECK(trace.find(long_cmd) != std::string::npos);
  unlink(trace_path.c_str());
}

std::string trace_line(const std::string& trace, const std::string& name) {
  const size_t at = trace.find("\"name\":\"" + name + "\"");
  if (at == std::string::npos) return {};
  const size_t begin = trace.rfind('\n', at) + 1;
  return trace.substr(begin, trace.find('\n', at) - begin);
}

// A GPU_COUNTER event goes on its launching thread with log_draft_on: with
// thread ids off the thread is in args.tid, and DFTRACER_MIN_DURATION_NS does
// not drop it, while log_on still does.
void test_log_draft_on(const std::string& dir) {
  const std::string trace_path = dir + "/log_draft_on.pfw.gz";
  auto conf =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  conf->enable = true;
  conf->metadata = true;
  conf->tids = false;
  conf->min_duration_ns = 1000000;

  DFTLogger logger;
  logger.update_log_file(trace_path, "test_logger_hash", "cmd");
  dftracer::EventDraft kept;
  DFT_CHECK(logger.log_draft_on(4242, "launch", "GPU_COUNTER",
                                TraceEventType::TRACE_TYPE_HIP, 10, 1, &kept));
  dftracer::EventDraft dropped;
  logger.log_on(4242, "short_call", "HIP_RUNTIME_API",
                TraceEventType::TRACE_TYPE_HIP, 20, 1, &dropped);
  logger.finalize();
  conf->tids = true;
  conf->min_duration_ns = 0;

  const std::string trace = read_gzip_file(trace_path);
  const std::string line = trace_line(trace, "launch");
  DFT_CHECK(!line.empty());
  DFT_CHECK(line.find("\"tid\":0,") != std::string::npos);
  DFT_CHECK(line.find("\"tid\":4242") != std::string::npos);
  DFT_CHECK(trace_line(trace, "short_call").empty());
  unlink(trace_path.c_str());
}

void test_event_count_clamp() {
  DFT_CHECK(DFTLogger::clamp_event_count(0) == 0);
  DFT_CHECK(DFTLogger::clamp_event_count(42) == 42);
  DFT_CHECK(DFTLogger::clamp_event_count(static_cast<uint64_t>(INT_MAX)) ==
            INT_MAX);
  DFT_CHECK(DFTLogger::clamp_event_count(static_cast<uint64_t>(INT_MAX) + 1) ==
            INT_MAX);
  DFT_CHECK(DFTLogger::clamp_event_count(uint64_t{1} << 32) == INT_MAX);
  DFT_CHECK(DFTLogger::clamp_event_count(UINT64_MAX) == INT_MAX);
}

}  // namespace

int main() {
  const std::string dir = make_temp_dir("dftracer_logger_hash_");
  test_long_hash_and_store(dir);
  test_log_draft_on(dir);
  test_event_count_clamp();
  rmdir(dir.c_str());
  std::printf("test_logger_hash passed\n");
  return 0;
}
