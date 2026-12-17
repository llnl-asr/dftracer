// An aggregated row longer than one buffer record goes in whole: its event
// fits a record, but each tab of the key string is six bytes of JSON.
#include <dftracer/dftracer.h>
#include <string.h>

#define TABS 8000

int main(void) {
  static char tabs[TABS + 1];
  memset(tabs, '\t', TABS);
  DFTRACER_C_INIT(NULL, NULL, NULL);
  for (int i = 0; i < 3; ++i) {
    DFTRACER_C_REGION_START(LONG_AGG);
    DFTRACER_C_REGION_UPDATE_STR(LONG_AGG, "tabs", tabs);
    DFTRACER_C_REGION_END(LONG_AGG);
  }
  for (int i = 0; i < 5; ++i) {
    DFTRACER_C_REGION_START(AFTER_LONG);
    DFTRACER_C_REGION_END(AFTER_LONG);
  }
  DFTRACER_C_FINI();
  return 0;
}
