//
// Created by haridev on 3/28/23.
//

#include <dftracer/core/common/core_lifecycle.h>
#include <dftracer/core/common/dftracer_main.h>
#include <dftracer/core/df_logger.h>
#include <dftracer/core/dftracer_preload.h>
#include <dftracer/core/utils/configuration_manager.h>

#include <algorithm>

namespace dftracer {
bool init = false;
}

bool is_init() { return dftracer::init; }

void set_init(bool _init) { dftracer::init = _init; }

void dftracer_init(void) {
  auto conf =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  if (conf != nullptr) {
    DFTRACER_LOG_DEBUG("dftracer_init");
    if (conf->init_type == PROFILER_INIT_LD_PRELOAD) {
      // Preload holds a reference like any library, so an app or Python
      // finalize does not stop the tracing that preload started.
      dftracer::CoreLifecycle::acquire(ProfilerStage::PROFILER_INIT,
                                       ProfileType::PROFILER_PRELOAD, nullptr,
                                       nullptr, nullptr);
    }
  }
}

void dftracer_fini(void) {
  auto conf =
      dftracer::Singleton<dftracer::ConfigurationManager>::get_instance();
  DFTRACER_LOG_DEBUG("dftracer_fini");
  // The process ends: stop the core whoever still holds it, unless exit or a
  // last finalize already did. Thread-local buffers are gone by now, so the
  // C regions still open are not written.
  dftracer::CoreLifecycle::finalize_at_exit();
}