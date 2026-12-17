// update_metadata_string_copy keeps the text the buffer held at the call,
// though the caller writes over the buffer before the region ends, in a data
// event and in a metadata record.
#include <dftracer/dftracer.h>
#include <string.h>

// Longer than the small-string buffer, so the copy is on the heap.
#define FIRST "first, a value longer than the small-string buffer"

static const struct DFTracerEventType COPY_RECORD_TYPE = {"C_APP", 2,
                                                          DF_METADATA_EVENT, 0};

int main(void) {
  char text[64];
  DFTRACER_C_INIT(NULL, NULL, NULL);
  DFTRACER_C_REGION_START(COPY_REGION);
  strcpy(text, FIRST);
  DFTRACER_C_REGION_UPDATE_STR_COPY(COPY_REGION, "text", text);
  DFTRACER_C_REGION_UPDATE_STR_COPY_TYPE(COPY_REGION, "typed", text, 0);
  DFTRACER_C_REGION_UPDATE_STR_COPY(COPY_REGION, "none", NULL);
  strcpy(text, "second");
  DFTRACER_C_REGION_END(COPY_REGION);

  DFTRACER_C_TYPED_REGION_START(COPY_RECORD_TYPE, COPY_RECORD);
  strcpy(text, FIRST);
  DFTRACER_C_REGION_UPDATE_STR_COPY(COPY_RECORD, "text", text);
  strcpy(text, "second");
  DFTRACER_C_REGION_END(COPY_RECORD);
  DFTRACER_C_FINI();
  return 0;
}
