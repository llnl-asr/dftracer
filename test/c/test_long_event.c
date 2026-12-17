// An event too long for one buffer record goes in as a line cut at the line
// limit, and the events after it still go in.
#include <dftracer/dftracer.h>
#include <string.h>

// Under the 16 KB argument limit of a draft, over one record with the rest.
#define LONG_ARG (16 * 1024 - 64)

int main(void) {
  static char value[LONG_ARG + 1];
  memset(value, 'z', LONG_ARG);
  DFTRACER_C_INIT(NULL, NULL, NULL);
  DFTRACER_C_REGION_START(LONG_EVENT);
  DFTRACER_C_REGION_UPDATE_STR(LONG_EVENT, "value", value);
  DFTRACER_C_REGION_END(LONG_EVENT);
  // dftracer deletes a trace of fewer than 5 events.
  for (int i = 0; i < 5; ++i) {
    DFTRACER_C_REGION_START(AFTER_LONG);
    DFTRACER_C_REGION_END(AFTER_LONG);
  }
  DFTRACER_C_FINI();
  return 0;
}
