//
// Created by haridev on 10/8/23.
//

#include <dftracer/core/common/core_lifecycle.h>
#include <dftracer/core/common/cpp_typedefs.h>
#include <dftracer/core/common/datastructure.h>
#include <dftracer/core/common/dftracer_main.h>
#include <dftracer/core/common/enumeration.h>
#include <dftracer/core/common/event_types.h>
#include <dftracer/core/common/profiler.h>
#include <dftracer/core/common/tracer_scope.h>
#include <dftracer/core/utils/utils.h>
#include <dftracer/dftracer.h>
#include <pthread.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {
struct RegionDebugEntry {
  std::size_t id;
  std::string name;
  std::string category;
  int event_type;
  void* profiler;
};

// Live C regions (see release_all_live_regions), sharded by address so that
// threads opening and closing regions do not all take one lock. The debug
// map is only filled with DFTRACER_DEBUG_REGION_TRACK and has a lock of its
// own.
using RegionSet = std::unordered_set<DFTracerData*>;
using RegionDebugMap = std::unordered_map<DFTracerData*, RegionDebugEntry>;
struct alignas(64) RegionShard {
  std::mutex lock;
  RegionSet live;
};
constexpr size_t kRegionShards = 64;
RegionShard g_region_shards[kRegionShards];
RegionShard& region_shard(const DFTracerData* data) {
  // Heap blocks are 16-byte aligned; mix the bits above that.
  auto bits = reinterpret_cast<uintptr_t>(data) >> 4;
  bits ^= bits >> 17;
  return g_region_shards[(bits * 0x9E3779B97F4A7C15ull) >> 58];
}
std::mutex g_region_lock;  // guards g_region_debug_map
RegionDebugMap g_region_debug_map;
std::once_flag g_region_atexit_once;
std::atomic<std::size_t> g_region_id{1};

// A forked child gets a copy of the parent's live regions, which only the
// parent may write. The child forgets them: their memory is left as it is,
// since another thread may have been changing a set or held a lock at the
// fork, and finalize_region on one of them does nothing.
// Byte copies of the dropped containers keep their memory reachable, so leak
// checkers such as valgrind do not report it as lost. A second fork overwrites
// them, so only the last fork's dropped memory stays reachable.
alignas(
    RegionSet) unsigned char g_dropped_sets[kRegionShards][sizeof(RegionSet)];
alignas(
    RegionDebugMap) unsigned char g_dropped_debug_map[sizeof(RegionDebugMap)];

void forget_regions_in_child() {
  for (size_t i = 0; i < kRegionShards; ++i) {
    auto& shard = g_region_shards[i];
    std::memcpy(g_dropped_sets[i], static_cast<void*>(&shard.live),
                sizeof(RegionSet));
    new (&shard.lock) std::mutex();
    new (&shard.live) RegionSet();
  }
  std::memcpy(g_dropped_debug_map, static_cast<void*>(&g_region_debug_map),
              sizeof(RegionDebugMap));
  // Nothing reads the copies, so keep the optimizer from removing the stores.
  asm volatile("" : : "m"(g_dropped_sets), "m"(g_dropped_debug_map) : "memory");
  new (&g_region_lock) std::mutex();
  new (&g_region_debug_map) RegionDebugMap();
}
const int region_fork_hook =
    pthread_atfork(nullptr, nullptr, forget_regions_in_child);

bool region_debug_enabled() {
  static const bool enabled =
      (std::getenv("DFTRACER_DEBUG_REGION_TRACK") != nullptr);
  return enabled;
}

void dump_live_regions() {
  if (!region_debug_enabled()) return;
  std::lock_guard<std::mutex> lock(g_region_lock);
  dftracer_logging_real_fprintf()(
      stderr, "[DFTRACER_REGION_DEBUG] outstanding regions=%zu\n",
      g_region_debug_map.size());
  for (const auto& [data, entry] : g_region_debug_map) {
    dftracer_logging_real_fprintf()(
        stderr,
        "[DFTRACER_REGION_DEBUG] id=%zu data=%p profiler=%p event=%d "
        "name=%s category=%s\n",
        entry.id, static_cast<void*>(data), entry.profiler, entry.event_type,
        entry.name.c_str(), entry.category.c_str());
  }
}

void release_region_nolock(DFTracerData* data, bool at_given_time = false,
                           TimeResolution end = 0) {
  if (!data) return;
  auto profiler = static_cast<DFTracer*>(data->profiler);
  if (profiler) {
    if (at_given_time)
      profiler->finalize_at(end);
    else
      profiler->finalize();
    delete profiler;
  }
  delete data;
}

void release_all_live_regions() {
  std::vector<DFTracerData*> pending;
  for (auto& shard : g_region_shards) {
    std::lock_guard<std::mutex> lock(shard.lock);
    pending.insert(pending.end(), shard.live.begin(), shard.live.end());
    shard.live.clear();
  }
  {
    std::lock_guard<std::mutex> lock(g_region_lock);
    for (auto* data : pending) g_region_debug_map.erase(data);
  }

  for (auto* data : pending) {
    release_region_nolock(data);
  }
}

}  // namespace

DFTracer::DFTracer(ConstEventNameType _name, ConstEventNameType _cat,
                   int event_type, TraceEventType _type)
    : event_type(event_type),
      initialized(true),
      name(_name),
      cat(_cat),
      type(_type),
      metadata(nullptr) {
  DFTRACER_LOG_DEBUG("DFTracer::DFTracer event %s cat %s ", _name, _cat);
  DFTRACER_PROFILE_SCOPE_DYNAMIC(DFTRACER_PROFILE_CAPTURE(_type), false);
  auto dftracer_core = DFTRACER_MAIN_SINGLETON_PTR(
      ProfilerStage::PROFILER_OTHER, ProfileType::PROFILER_CPP_APP);
  if (dftracer_core != nullptr) {
    if (event_type == DF_DATA_EVENT) {
      start_time = dftracer_core->get_time();
    }
    dftracer_core->enter_event();
  }
}

extern "C" void dftracer_register_event_type(
    const struct DFTracerEventType* type) {
  if (type == nullptr || type->layer < 0 || type->layer > 255) return;
  // Metadata events are never aggregated: their types leave the layer as is.
  if (type->kind == DF_DATA_EVENT && !type->aggregatable)
    dftracer::set_event_type_not_aggregatable(
        static_cast<TraceEventType>(type->layer));
}

DFTracer::DFTracer(ConstEventNameType _name, const DFTracerEventType& def)
    : DFTracer(_name, def.category, def.kind,
               static_cast<TraceEventType>(def.layer)) {
  dftracer_register_event_type(&def);
}

DFTracer::DFTracer(ConstEventNameType _name, const DFTracerEventType& def,
                   TimeResolution start)
    : DFTracer(_name, def) {
  start_time = start;
}

// A value for an event's args, or a metadata record's fields; kept only when
// tracing is active.
template <typename T>
static void update_value([[maybe_unused]] TraceEventType layer, int event_type,
                         dftracer::Metadata*& metadata, const char* key,
                         const T& value, MetadataType type) {
  if (key == nullptr) return;
  DFTRACER_PROFILE_SCOPE_DYNAMIC(DFTRACER_PROFILE_CAPTURE(layer), false);
  dftracer::TracerScope scope;
  auto dftracer_core = DFTRACER_MAIN_SINGLETON_PTR(
      ProfilerStage::PROFILER_OTHER, ProfileType::PROFILER_CPP_APP);
  if (dftracer_core != nullptr && dftracer_core->is_active() &&
      (event_type == DF_METADATA_EVENT || dftracer_core->include_metadata)) {
    if (metadata == nullptr) metadata = dftracer::Metadata::acquire();
    metadata->insert_or_assign(key, value, type);
  }
}

void DFTracer::update(const char* key, int value, MetadataType type) {
  DFTRACER_LOG_DEBUG("DFTracer::update event %s cat %s  key %s value %d ", name,
                     cat, key, value);
  if (initialized)
    update_value(this->type, event_type, metadata, key, value, type);
}

void DFTracer::update(const char* key, const char* value, MetadataType type) {
  DFTRACER_LOG_DEBUG("DFTracer::update event %s cat %s  key %s value %s ", name,
                     cat, key, value);
  // Kept by pointer: the string must outlive the region.
  if (initialized)
    update_value(this->type, event_type, metadata, key, value, type);
}

void DFTracer::update_copy(const char* key, const char* value,
                           MetadataType type) {
  DFTRACER_LOG_DEBUG("DFTracer::update_copy event %s cat %s key %s", name, cat,
                     key);
  if (initialized)
    update_value(this->type, event_type, metadata, key,
                 std::string_view(value != nullptr ? value : ""), type);
}

void DFTracer::update_number(const char* key, int64_t value,
                             MetadataType type) {
  if (initialized)
    update_value(this->type, event_type, metadata, key, value, type);
}

void DFTracer::update_number(const char* key, uint64_t value,
                             MetadataType type) {
  if (initialized)
    update_value(this->type, event_type, metadata, key, value, type);
}

void DFTracer::update_number(const char* key, double value, MetadataType type) {
  if (initialized)
    update_value(this->type, event_type, metadata, key, value, type);
}

// A list arg (dftracer::ArgList) in the event's Metadata under its key. The
// first append decides whether the key holds a list or an object of lists;
// appends of the other form, or to a key holding another value, are ignored.
static void append_value([[maybe_unused]] TraceEventType layer,
                         dftracer::Metadata*& metadata, const char* key,
                         const char* sub, dftracer::ArgList::Value value) {
  if (key == nullptr) return;
  DFTRACER_PROFILE_SCOPE_DYNAMIC(DFTRACER_PROFILE_CAPTURE(layer), false);
  dftracer::TracerScope scope;
  if (metadata == nullptr) metadata = dftracer::Metadata::acquire();
  auto it = metadata->find(key);
  if (it == metadata->end())
    it = metadata->insert_or_assign(key, dftracer::ArgList{sub != nullptr, {}})
             .first;
  auto* list = std::get_if<dftracer::ArgList>(&std::get<1>(it->second));
  if (list == nullptr || list->nested != (sub != nullptr)) return;
  for (auto& s : list->subs) {
    if (sub == nullptr || std::strcmp(s.name, sub) == 0) {
      s.values.push_back(value);
      return;
    }
  }
  list->subs.push_back({sub, {value}});
}

void DFTracer::append(const char* key, const char* value) {
  append(key, nullptr, value);
}

void DFTracer::append(const char* key, int64_t value) {
  append(key, nullptr, value);
}

void DFTracer::append(const char* key, const char* sub, const char* value) {
  dftracer::ArgList::Value v{dftracer::ArgList::Value::STRING, {}};
  v.s = value;
  if (initialized) append_value(this->type, metadata, key, sub, v);
}

void DFTracer::append(const char* key, const char* sub, int64_t value) {
  dftracer::ArgList::Value v{dftracer::ArgList::Value::INT, {}};
  v.i = value;
  if (initialized) append_value(this->type, metadata, key, sub, v);
}

void DFTracer::append_id(const char* key, const char* sub, uint64_t id) {
  dftracer::ArgList::Value v{dftracer::ArgList::Value::ID, {}};
  v.u = id;
  if (initialized) append_value(this->type, metadata, key, sub, v);
}

void DFTracer::finalize() { finish(false, 0); }

void DFTracer::finalize_at(TimeResolution end_time) { finish(true, end_time); }

void DFTracer::finish(bool at_given_time, TimeResolution end_time) {
  DFTRACER_LOG_DEBUG("DFTracer::finalize event %s cat %s", name, cat);
  // A region is written once; a second finalize() is a no-op.
  if (!initialized) return;
  // One API event: counted here, the region's other slices are not.
  DFTRACER_PROFILE_SCOPE_DYNAMIC(DFTRACER_PROFILE_CAPTURE(type), true);
  auto dftracer_core = DFTRACER_MAIN_SINGLETON_PTR(
      ProfilerStage::PROFILER_OTHER, ProfileType::PROFILER_CPP_APP);
  if (dftracer_core != nullptr && dftracer_core->is_active()) {
    if (event_type == DF_DATA_EVENT) {
      if (!at_given_time) end_time = dftracer_core->get_time();
      dftracer::DraftScope draft(metadata != nullptr);
      if (metadata != nullptr) draft.get()->set_all(*metadata);
      const TimeResolution duration =
          end_time > start_time ? end_time - start_time : 0;
      dftracer_core->log(name, cat, type, start_time, duration, draft.get());
    } else if (event_type == DF_METADATA_EVENT) {
      // With fields, a record named after the region; without, the
      // key/value pair (name, cat).
      if (metadata != nullptr && !metadata->empty()) {
        dftracer_core->log_record(name, metadata, type);
        metadata = nullptr;
      } else {
        dftracer_core->log_metadata(name, cat, type);
      }
    }

    dftracer_core->exit_event();
  }
  if (metadata != nullptr) {
    dftracer::Metadata::release(metadata);
    metadata = nullptr;
  }
  initialized = false;
}

DFTracer::~DFTracer() {
  DFTRACER_LOG_DEBUG("DFTracer::~DFTracer event %s cat %s", name, cat);
  if (initialized) finalize();
}

void initialize_main(const char* log_file, const char* data_dirs,
                     int* process_id) {
  DFTRACER_LOG_DEBUG("dftracer.initialize_main");
  dftracer::CoreLifecycle::acquire(ProfilerStage::PROFILER_INIT,
                                   ProfileType::PROFILER_C_APP, log_file,
                                   data_dirs, process_id);
}

void initialize_no_bind(const char* log_file, const char* data_dirs,
                        int* process_id) {
  DFTRACER_LOG_DEBUG("dftracer.initialize_no_bind");
  dftracer::CoreLifecycle::acquire(ProfilerStage::PROFILER_OTHER,
                                   ProfileType::PROFILER_C_APP, log_file,
                                   data_dirs, process_id);
}

// Registers a C region (see release_all_live_regions).
static struct DFTracerData* new_region(ConstEventNameType name,
                                       ConstEventNameType cat, int event_type,
                                       DFTracer* profiler) {
  if (region_debug_enabled()) {
    std::call_once(g_region_atexit_once, []() {
      std::atexit(release_all_live_regions);
      std::atexit(dump_live_regions);
    });
  }

  auto data = new DFTracerData();
  data->profiler = profiler;

  {
    RegionShard& shard = region_shard(data);
    std::lock_guard<std::mutex> lock(shard.lock);
    shard.live.insert(data);
  }
  if (region_debug_enabled()) {
    std::lock_guard<std::mutex> lock(g_region_lock);
    {
      RegionDebugEntry entry{g_region_id.fetch_add(1), name ? name : "",
                             cat ? cat : "", event_type, data->profiler};
      g_region_debug_map.insert_or_assign(data, std::move(entry));
      const auto& e = g_region_debug_map[data];
      dftracer_logging_real_fprintf()(
          stderr,
          "[DFTRACER_REGION_DEBUG] alloc id=%zu data=%p profiler=%p "
          "event=%d name=%s category=%s\n",
          e.id, static_cast<void*>(data), e.profiler, e.event_type,
          e.name.c_str(), e.category.c_str());
    }
  }
  return data;
}

struct DFTracerData* initialize_region(ConstEventNameType name,
                                       ConstEventNameType cat, int event_type) {
  DFTRACER_LOG_DEBUG("dftracer.initialize_region event %s cat %s", name, cat);
  DFTRACER_PROFILE_SCOPE_UNCOUNTED(
      DFTRACER_PROFILE_CAPTURE(TraceEventType::TRACE_TYPE_C_APP));
  return new_region(
      name, cat, event_type,
      new DFTracer(name, cat, event_type, TraceEventType::TRACE_TYPE_C_APP));
}

struct DFTracerData* initialize_typed_region(
    ConstEventNameType name, const struct DFTracerEventType* type) {
  DFTRACER_PROFILE_SCOPE_DYNAMIC(
      DFTRACER_PROFILE_CAPTURE(type == nullptr
                                   ? TraceEventType::TRACE_TYPE_C_APP
                                   : static_cast<TraceEventType>(type->layer)),
      false);
  if (type == nullptr)
    return initialize_region(name, C_LOG_CATEGORY, DF_DATA_EVENT);
  DFTRACER_LOG_DEBUG("dftracer.initialize_typed_region event %s cat %s", name,
                     type->category);
  return new_region(name, type->category, type->kind,
                    new DFTracer(name, *type));
}

struct DFTracerData* initialize_typed_region_at(
    ConstEventNameType name, const struct DFTracerEventType* type,
    TimeResolution start) {
  static const DFTracerEventType c_app{
      C_LOG_CATEGORY, TraceEventType::TRACE_TYPE_C_APP, DF_DATA_EVENT, 1};
  if (type == nullptr) type = &c_app;
  DFTRACER_PROFILE_SCOPE_DYNAMIC(
      DFTRACER_PROFILE_CAPTURE(static_cast<TraceEventType>(type->layer)),
      false);
  DFTRACER_LOG_DEBUG("dftracer.initialize_typed_region_at event %s cat %s",
                     name, type->category);
  return new_region(name, type->category, type->kind,
                    new DFTracer(name, *type, start));
}

static void end_region(struct DFTracerData* data, bool at_given_time,
                       TimeResolution end) {
  if (data == nullptr) return;
  // Region bookkeeping of the C API (typed regions are timed as C_APP here;
  // their DFTracer::finalize is timed under their own layer).
  DFTRACER_PROFILE_SCOPE_UNCOUNTED(
      DFTRACER_PROFILE_CAPTURE(TraceEventType::TRACE_TYPE_C_APP));

  {
    RegionShard& shard = region_shard(data);
    std::lock_guard<std::mutex> lock(shard.lock);
    // Not a live region (finalized already, or not one of ours).
    if (shard.live.erase(data) == 0) return;
  }
  if (region_debug_enabled()) {
    std::lock_guard<std::mutex> lock(g_region_lock);
    {
      auto dbg = g_region_debug_map.find(data);
      if (dbg != g_region_debug_map.end()) {
        dftracer_logging_real_fprintf()(
            stderr,
            "[DFTRACER_REGION_DEBUG] free id=%zu data=%p profiler=%p "
            "event=%d name=%s category=%s\n",
            dbg->second.id, static_cast<void*>(data), dbg->second.profiler,
            dbg->second.event_type, dbg->second.name.c_str(),
            dbg->second.category.c_str());
        g_region_debug_map.erase(dbg);
      }
    }
  }

  release_region_nolock(data, at_given_time, end);
}

void finalize_region(struct DFTracerData* data) {
  DFTRACER_LOG_DEBUG("dftracer.finalize_region");
  end_region(data, false, 0);
}

void finalize_region_at(struct DFTracerData* data, TimeResolution end) {
  DFTRACER_LOG_DEBUG("dftracer.finalize_region_at");
  end_region(data, true, end);
}

void finalize_region_cleanup(struct DFTracerData** data) {
  if (data == nullptr || *data == nullptr) return;
  finalize_region(*data);
  *data = nullptr;
}

void update_metadata_int(struct DFTracerData* data, const char* key,
                         int value) {
  DFTRACER_LOG_DEBUG("dftracer.update_metadata_int");
  if (data && data->profiler) {
    auto profiler = (DFTracer*)data->profiler;
    profiler->update(key, value);
  }
}

void update_metadata_string(struct DFTracerData* data, const char* key,
                            const char* value) {
  DFTRACER_LOG_DEBUG("dftracer.update_metadata_string");
  if (data && data->profiler) {
    auto profiler = (DFTracer*)data->profiler;
    profiler->update(key, value);
  }
}

void update_metadata_string_copy(struct DFTracerData* data, const char* key,
                                 const char* value) {
  DFTRACER_LOG_DEBUG("dftracer.update_metadata_string_copy");
  if (data && data->profiler)
    static_cast<DFTracer*>(data->profiler)->update_copy(key, value);
}

void update_metadata_int_type(struct DFTracerData* data, const char* key,
                              int value, int type) {
  DFTRACER_LOG_DEBUG("dftracer.update_metadata_int_type");
  if (data && data->profiler) {
    auto profiler = (DFTracer*)data->profiler;
    MetadataType meta_type;
    convert(type, meta_type);
    profiler->update(key, value, meta_type);
  }
}

void update_metadata_string_type(struct DFTracerData* data, const char* key,
                                 const char* value, int type) {
  DFTRACER_LOG_DEBUG("dftracer.update_metadata_string_type");
  if (data && data->profiler) {
    auto profiler = (DFTracer*)data->profiler;
    MetadataType meta_type;
    convert(type, meta_type);
    profiler->update(key, value, meta_type);
  }
}

void update_metadata_string_copy_type(struct DFTracerData* data,
                                      const char* key, const char* value,
                                      int type) {
  DFTRACER_LOG_DEBUG("dftracer.update_metadata_string_copy_type");
  if (data && data->profiler) {
    MetadataType meta_type;
    convert(type, meta_type);
    static_cast<DFTracer*>(data->profiler)->update_copy(key, value, meta_type);
  }
}

void update_metadata_int64(struct DFTracerData* data, const char* key,
                           int64_t value) {
  if (data && data->profiler)
    static_cast<DFTracer*>(data->profiler)->update(key, value);
}

void update_metadata_uint64(struct DFTracerData* data, const char* key,
                            uint64_t value) {
  if (data && data->profiler)
    static_cast<DFTracer*>(data->profiler)->update(key, value);
}

void update_metadata_double(struct DFTracerData* data, const char* key,
                            double value) {
  if (data && data->profiler)
    static_cast<DFTracer*>(data->profiler)->update(key, value);
}

void update_metadata_append_string(struct DFTracerData* data, const char* key,
                                   const char* sub, const char* value) {
  if (data && data->profiler)
    static_cast<DFTracer*>(data->profiler)->append(key, sub, value);
}

void update_metadata_append_int(struct DFTracerData* data, const char* key,
                                const char* sub, int64_t value) {
  if (data && data->profiler)
    static_cast<DFTracer*>(data->profiler)->append(key, sub, value);
}

void update_metadata_append_id(struct DFTracerData* data, const char* key,
                               const char* sub, uint64_t id) {
  if (data && data->profiler)
    static_cast<DFTracer*>(data->profiler)->append_id(key, sub, id);
}

TimeResolution dftracer_get_time(void) {
  // Reading the clock must not start tracing with default settings.
  auto dftracer = dftracer::Singleton<dftracer::DFTracerCore>::get_existing();
  if (dftracer == nullptr || !dftracer->is_active()) return 0;
  // DFTracerCore::get_time gives -1 before the logger is set up.
  const TimeResolution now = dftracer->get_time();
  return now == static_cast<TimeResolution>(-1) ? 0 : now;
}

TimeResolution get_time() {
  DFTRACER_LOG_DEBUG("dftracer.cpp.get_time");
  auto dftracer = DFTRACER_MAIN_SINGLETON_PTR(ProfilerStage::PROFILER_OTHER,
                                              ProfileType::PROFILER_C_APP);
  if (dftracer != nullptr)
    return dftracer->get_time();
  else
    DFTRACER_LOG_ERROR("dftracer.cpp.get_time dftracer not initialized");
  return 0;
}

void log_event(ConstEventNameType name, ConstEventNameType cat,
               TimeResolution start_time, TimeResolution duration) {
  DFTRACER_LOG_DEBUG("dftracer.cpp.log_event");
  auto dftracer = DFTRACER_MAIN_SINGLETON_PTR(ProfilerStage::PROFILER_OTHER,
                                              ProfileType::PROFILER_C_APP);
  if (dftracer != nullptr)
    dftracer->log(name, cat, TraceEventType::TRACE_TYPE_C_APP, start_time,
                  duration, nullptr);
  else
    DFTRACER_LOG_ERROR("dftracer.cpp.log_event dftracer not initialized");
}

extern "C" void set_app_metadata_int(const char* key, int value) {
  DFTRACER_LOG_DEBUG("dftracer.cpp.set_app_metadata_int");
  // Before init there is no trace to add to, and creating the core here
  // would start tracing with default settings.
  auto dftracer = dftracer::Singleton<dftracer::DFTracerCore>::get_existing();
  if (dftracer != nullptr)
    dftracer->set_app_metadata(key, (int64_t)value);
  else
    DFTRACER_LOG_DEBUG(
        "dftracer.cpp.set_app_metadata_int dftracer not initialized");
}

extern "C" void set_app_metadata_string(const char* key, const char* value) {
  DFTRACER_LOG_DEBUG("dftracer.cpp.set_app_metadata_string");
  // Before init there is no trace to add to, and creating the core here
  // would start tracing with default settings.
  auto dftracer = dftracer::Singleton<dftracer::DFTracerCore>::get_existing();
  if (dftracer != nullptr)
    dftracer->set_app_metadata(key, value);
  else
    DFTRACER_LOG_DEBUG(
        "dftracer.cpp.set_app_metadata_string dftracer not initialized");
}

extern "C" void set_app_metadata_double(const char* key, double value) {
  DFTRACER_LOG_DEBUG("dftracer.cpp.set_app_metadata_double");
  // Before init there is no trace to add to, and creating the core here
  // would start tracing with default settings.
  auto dftracer = dftracer::Singleton<dftracer::DFTracerCore>::get_existing();
  if (dftracer != nullptr)
    dftracer->set_app_metadata(key, value);
  else
    DFTRACER_LOG_DEBUG(
        "dftracer.cpp.set_app_metadata_double dftracer not initialized");
}

extern "C" void mark_used(const char* name) {
  DFTRACER_LOG_DEBUG("dftracer.cpp.mark_used");
  auto dftracer = dftracer::Singleton<dftracer::DFTracerCore>::get_existing();
  if (dftracer != nullptr)
    dftracer->mark_used(name);
  else
    DFTRACER_LOG_DEBUG("dftracer.cpp.mark_used dftracer not initialized");
}

void finalize() {
  DFTRACER_LOG_DEBUG("dftracer.cpp.finalize");
  // Only the last holder stops the core; the others drop their reference.
  dftracer::CoreLifecycle::finalize();
}

void dftracer::CoreLifecycle::shutdown() {
  release_all_live_regions();
  auto dftracer = DFTRACER_MAIN_SINGLETON(ProfilerStage::PROFILER_FINI,
                                          ProfileType::PROFILER_C_APP);
  if (dftracer != nullptr) {
    dftracer->finalize();
    dftracer::Singleton<dftracer::DFTracerCore>::finalize();
  }
  mark_stopped();
}

int dftracer_is_active(void) {
  return dftracer::CoreLifecycle::running() ? 1 : 0;
}