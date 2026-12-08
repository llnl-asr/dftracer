/* Regions with explicit start and end times on the R layer, opened and closed
 * out of time order as a sampling profiler writes them after the fact.
 * Checked by test/check_timed_events_trace.py. */
#include <dftracer/dftracer.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>

static const struct DFTracerEventType R_CALL = {"R", DFTRACER_TRACE_TYPE_R,
                                                DF_DATA_EVENT, 0};

int main(void) {
  TimeResolution before, after, t0;
  struct DFTracerData *outer, *inner, *backwards, *probe, *untyped;
  /* Reading the clock before init must not start tracing. */
  if (dftracer_get_time() != 0) {
    fprintf(stderr, "dftracer_get_time is not 0 before init\n");
    return 1;
  }
  /* App metadata before init is dropped, and must not start tracing. */
  set_app_metadata_double("early", 1.0);
  set_app_metadata_int("early_int", 1);
  set_app_metadata_string("early_str", "x");
  mark_used("early_layer");
  if (dftracer_get_time() != 0) {
    fprintf(stderr, "a call before init started tracing\n");
    return 1;
  }
  DFTRACER_C_INIT_NO_BIND(NULL, NULL, NULL);
  /* A decimal comma must not reach the JSON (when the locale is there). */
  if (setlocale(LC_NUMERIC, "de_DE.UTF-8") == NULL)
    setlocale(LC_NUMERIC, "fr_FR.UTF-8");
  if (localeconv()->decimal_point[0] != ',')
    fprintf(stderr, "warning: no decimal-comma locale, not checked\n");
  set_app_metadata_double("rate", 0.1);
  set_app_metadata_double("neg", -2.5);
  set_app_metadata_double("not_a_number", NAN);
  set_app_metadata_double("inf", INFINITY);
  DFTRACER_C_APP_METADATA_DOUBLE("scale", 1e-300);
  set_app_metadata_double("big", 1234567.890625);

  before = dftracer_get_time();
  probe = initialize_typed_region("probe", &R_CALL);
  finalize_region(probe);
  after = dftracer_get_time();
  if (before == 0 || after < before) {
    fprintf(stderr, "dftracer_get_time: before %llu after %llu\n", before,
            after);
    return 1;
  }

  /* All in the past, the outer region opened and closed first. */
  t0 = before - 1000;
  outer = initialize_typed_region_at("outer", &R_CALL, t0);
  update_metadata_uint64(outer, "before", before);
  update_metadata_uint64(outer, "after", after);
  update_metadata_uint64(outer, "t0", t0);
  update_metadata_append_string(outer, "stack", NULL, "main");
  inner = initialize_typed_region_at("inner", &R_CALL, t0 + 10);
  finalize_region_at(outer, t0 + 100);
  update_metadata_string(inner, "fn", "f");
  finalize_region_at(inner, t0 + 50);

  backwards = initialize_typed_region_at("backwards", &R_CALL, t0 + 30);
  finalize_region_at(backwards, t0 + 20);

  untyped = initialize_typed_region_at("untyped", NULL, t0 + 5);
  finalize_region_at(untyped, t0 + 7);

  DFTRACER_C_FINI();
  if (dftracer_get_time() != 0) {
    fprintf(stderr, "dftracer_get_time is not 0 after finalize\n");
    return 1;
  }
  return 0;
}
