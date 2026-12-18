#include <dftracer/core/common/singleton.h>
#include <dftracer/core/utils/configuration_manager.h>
#include <dftracer/service/pipeline/ring_sink.h>

#include <filesystem>
#include <fstream>
#include <random>

#include "check.h"
#include "test_files.h"

using namespace dftracer;
namespace fs = std::filesystem;

int main(int argc, char** argv) {
  DFT_CHECK(argc == 2);
  const std::string mode = argv[1];
  const std::string dir = make_temp_dir("dft-service-");
  const std::string base = dir + "/trace";
  const std::string name = "/delivery-" + std::to_string(getpid());
  DrainOptions options;
  options.min_threads = options.max_threads = 1;
  options.node_file = base + ".pfw.gz";
  if (mode == "reap") {
    auto region = ipc::ShmRegion::create(name, 16, 65536);
    ipc::ParallelBlockClaimer blocks(region->ring());
    ipc::RingProducer producer(region->ring(), getpid(), 1);
    ClientTable clients("abc");
    auto client = clients.process(getpid(), 1);
    client->said_goodbye = true;
    client->goodbye_ns = 1;
    ipc::Reservation r;
    DFT_CHECK(producer.try_reserve(1, SHM_KIND_RAW, r) ==
              ipc::RingProducer::Result::OK);
    producer.commit(r);
    producer.flush();
    uint64_t seq;
    DFT_CHECK(blocks.claim(seq));
    auto pending = [&](uint32_t pid) { return blocks.pending(pid); };
    DFT_CHECK(clients.take_finished(10, 1, pending).empty());
    blocks.release(seq);
    DFT_CHECK(clients.take_finished(10, 1, pending).size() == 1);
  } else if (mode == "rollover") {
    NodeTraceFile file;
    DFT_CHECK(file.open(options.node_file, 1));
    DFT_CHECK(file.write("a", 1));
    fs::create_directory(base + "-1.pfw.gz");
    DFT_CHECK(file.write("b", 1));
    file.close();
    DFT_CHECK(fs::file_size(options.node_file) == 2);
  } else {
    RingSink sink;
    DFT_CHECK(sink.create(name, 16, mode == "retry" ? 4096 : 65536));
    if (mode == "write") options.node_file = "/dev/full";
    if (mode == "compact" || mode == "stop") options.node_file.clear();
    DFT_CHECK(sink.start(options));
    auto region = ipc::ShmRegion::open(name);
    DFT_CHECK(region);
    auto& ring = region->ring();
    if (mode == "large" || mode == "write") {
      const auto path = base + "-abc-spill.pfw.gz";
      NodeTraceFile file;
      DFT_CHECK(file.open(path));
      const size_t size = 5u << 20;
      ChunkWriter writer(file, size, 1);
      std::mt19937 random(7);
      for (size_t i = 0; i < size; ++i)
        writer.data()[i] = static_cast<char>(random());
      writer.flush(writer.data(), size);
      file.close();
      DFT_CHECK(fs::file_size(path) > 4u << 20);
      DFT_CHECK(ring.announce_spill(path.data(), path.size()));
      sink.stop();
      if (mode == "large") {
        DFT_CHECK(!fs::exists(path));
        DFT_CHECK(fs::file_size(options.node_file) == file.bytes());
      } else
        DFT_CHECK(fs::exists(path));
    } else if (mode == "entry") {
      // Entry 0: its producer died before the rename. Entry 1: renamed in
      // while the service stops. Both are counted before they exist.
      const auto first = ring.header()->announced.fetch_add(2);
      const auto dead = ring.spill_entry(first);
      const auto late = ring.spill_entry(first + 1);
      std::ofstream(dead + ".part") << "half";
      const auto path = base + "-abc-spill.pfw.gz";
      std::ofstream(path) << "bad";
      std::thread rename([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::ofstream(late + ".part") << path << '\0';
        DFT_CHECK(::rename((late + ".part").c_str(), late.c_str()) == 0);
      });
      sink.stop();
      rename.join();
      DFT_CHECK(!fs::exists(dead + ".part"));
      DFT_CHECK(!fs::exists(dead));
      DFT_CHECK(!fs::exists(late));  // read, so its spill was seen
      DFT_CHECK(fs::exists(path));   // kept: not a gzip file
      fs::remove(path);
    } else if (mode == "spill") {
      const auto path = base + "-abc-spill.pfw.gz";
      std::ofstream(path) << "bad";
      DFT_CHECK(ring.announce_spill(path.data(), path.size()));
      sink.stop();
      DFT_CHECK(fs::exists(path));
    } else if (mode == "stop" || mode == "compact") {
      ipc::RingProducer producer(ring, getpid(), 1);
      ipc::Reservation r;
      if (mode == "compact") {
        DFT_CHECK(producer.try_reserve(0, SHM_KIND_COMPACT, r) ==
                  ipc::RingProducer::Result::OK);
        producer.commit(r);
      }
      DFT_CHECK(producer.try_reserve(128, SHM_KIND_COMPACT, r) ==
                ipc::RingProducer::Result::OK);
      compact::Encoder encoder;
      encoder.event(r.payload, 1, "ok", "cat", TRACE_TYPE_C_APP, 10, 1, nullptr,
                    getpid(), 1, 0);
      std::thread publish([&] {
        if (mode == "stop")
          std::this_thread::sleep_for(std::chrono::milliseconds(15));
        producer.commit(r);
        producer.flush();
      });
      if (mode == "compact") publish.join();
      sink.stop();
      if (publish.joinable()) publish.join();
      DFT_CHECK(sink.stats().records[SHM_KIND_COMPACT] ==
                (mode == "stop" ? 1 : 2));
      DFT_CHECK(sink.stats().malformed == (mode == "stop" ? 0 : 1));
    } else {
      Singleton<ConfigurationManager>::get_instance()->service_shm = name;
      ServiceBufferManager manager;
      std::thread log([&] {
        char hash[] = "abc";
        if (mode == "startup")
          DFT_CHECK(!manager.log_data_event(1, "early", "cat", TRACE_TYPE_C_APP,
                                            10, 1, nullptr, getpid(), 1));
        std::vector<std::unique_ptr<ipc::RingProducer>> producers;
        ipc::Reservation held[16];
        if (mode == "overflow") {
          for (auto& r : held) {
            auto producer =
                std::make_unique<ipc::RingProducer>(ring, getpid(), 2);
            DFT_CHECK(producer->try_reserve(1, SHM_KIND_RAW, r) ==
                      ipc::RingProducer::Result::OK);
            producers.push_back(std::move(producer));
          }
          for (unsigned i = 0; i < DFT_SHM_SPILL_SLOTS; ++i)
            DFT_CHECK(ring.announce_spill(base.data(), base.size()));
        }
        DFT_CHECK(manager.initialize((base + "-app.pfw.gz").c_str(), hash) ==
                  0);
        const auto before = manager.pushed();
        if (mode == "overflow") {
          std::string value(70000, 'a');
          manager.log_metadata_event("key", value.c_str(), "rec",
                                     TRACE_TYPE_C_APP, getpid(), 1);
          DFT_CHECK(before == 0);
          for (size_t i = 0; i < producers.size(); ++i) {
            producers[i]->cancel(held[i]);
            producers[i]->flush();
          }
          const auto deadline =
              std::chrono::steady_clock::now() + std::chrono::seconds(2);
          while (ring.header()->tail.load() < 16) {
            DFT_CHECK(std::chrono::steady_clock::now() < deadline);
            std::this_thread::yield();
          }
        } else if (mode == "startup" || mode == "finalize") {
          DFT_CHECK(manager.log_data_event(1, "late", "cat", TRACE_TYPE_C_APP,
                                           10, 1, nullptr, getpid(), 1));
        } else if (mode == "oversized") {
          manager.log_data_event(1, std::string(20000, 'a'), "cat",
                                 TRACE_TYPE_C_APP, 10, 1, nullptr, getpid(), 1);
          DFT_CHECK(manager.pushed() == before);
          std::string big(70000, 'b');
          manager.log_metadata_event(big.c_str(), "v", "rec", TRACE_TYPE_C_APP,
                                     getpid(), 1);
          manager.log_counter_event(2, big.c_str(), "cat", TRACE_TYPE_C_APP, 10,
                                    getpid(), 1, nullptr);
          manager.log_record(big.c_str(), nullptr, TRACE_TYPE_C_APP, getpid(),
                             1);
          DFT_CHECK(manager.pushed() == before);
          DFT_CHECK(manager.spilled() == 4);
        } else {
          std::string value(5000, 'a');
          for (int i = 0; i < 3; ++i) {
            manager.log_metadata_event("key", value.c_str(), "rec",
                                       TRACE_TYPE_C_APP, getpid(), 1);
            manager.log_metadata_event("key", "v", "rec", TRACE_TYPE_C_APP,
                                       getpid(), 1);
          }
          DFT_CHECK(manager.pushed() == before + 3);
        }
        manager.finalize(10, getpid());
        if (mode == "finalize") DFT_CHECK(ring.header()->head.load() >= 2);
      });
      log.join();
      sink.stop();
      DFT_CHECK(sink.stats().records[SHM_KIND_GOODBYE] == 1);
      if (mode == "overflow") {
        DFT_CHECK(sink.stats().records[SHM_KIND_HELLO] == 0);
        DFT_CHECK(!fs::exists(base + "-spill.pfw.gz"));
        DFT_CHECK(fs::file_size(options.node_file) > 0);
      }
    }
  }
  fs::remove_all(dir);
}
