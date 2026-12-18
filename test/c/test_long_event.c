// An event and a metadata value longer than one buffer record go in whole,
// and the events after them still go in.
#include <dftracer/dftracer.h>
#include <string.h>

// Four records long; the quote and the tab need escaping.
#define LONG_ARG (64 * 1024)
#define LONG_META (40 * 1000)

int main(void) {
  static char value[LONG_ARG + 1];
  static char meta[LONG_META + 1];
  memset(value, 'z', LONG_ARG);
  value[LONG_ARG / 2] = '"';
  value[LONG_ARG / 2 + 1] = '\t';
  memset(meta, 'y', LONG_META);
  DFTRACER_C_INIT(NULL, NULL, NULL);
  set_app_metadata_string("long_meta", meta);
  DFTRACER_C_REGION_START(LONG_EVENT);
  DFTRACER_C_REGION_UPDATE_STR(LONG_EVENT, "value", value);
  DFTRACER_C_REGION_END(LONG_EVENT);
  for (int i = 0; i < 5; ++i) {
    DFTRACER_C_REGION_START(AFTER_LONG);
    DFTRACER_C_REGION_END(AFTER_LONG);
  }
  DFTRACER_C_FINI();
  return 0;
}
