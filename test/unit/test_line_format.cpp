// The compile-time line formatter (serialization/line_format.h), and the
// exact bytes JsonLines writes for each kind of line: they must not change
// when the way a line is built does. Metadata has one key where it appears,
// since a Metadata is an unordered_map and its order is not fixed.
#include <dftracer/core/common/datastructure.h>
#include <dftracer/core/common/event_draft.h>
#include <dftracer/core/ipc/event_codec.h>
#include <dftracer/core/serialization/json_line.h>
#include <dftracer/core/serialization/line_format.h>

#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"

using namespace dftracer;

namespace {
DFTRACER_LINE_FORMAT(Plain, "no placeholders");
DFTRACER_LINE_FORMAT(Json, R"({"a":{},"b":"{}","c":{}})");
DFTRACER_LINE_FORMAT(Literal, "x{{}}y{}");
DFTRACER_LINE_FORMAT(Leading, "{}-{}");

// The pieces are split at compile time.
static_assert(line_format::Compiled<Plain>::holes == 0);
static_assert(line_format::Compiled<Json>::holes == 3);
static_assert(line_format::Compiled<Json>::piece<0>() == R"({"a":)");
static_assert(line_format::Compiled<Json>::piece<1>() == R"(,"b":")");
static_assert(line_format::Compiled<Json>::piece<3>() == "}");
static_assert(line_format::Compiled<Literal>::holes == 1);
static_assert(line_format::Compiled<Literal>::piece<0>() == "x{}y");
static_assert(line_format::Compiled<Leading>::piece<0>().empty());

template <typename F, typename... A>
std::string format(const A&... a) {
  static char buf[DFTRACER_SERIALIZATION_EVENT_MAX + 16];
  line_format::Line w(buf);
  line_format::append<F>(w, a...);
  return std::string(buf, w.size());
}

void test_formatter() {
  DFT_CHECK(format<Plain>() == "no placeholders");
  DFT_CHECK(format<Json>(-7, "str", 18446744073709551615ULL) ==
            R"({"a":-7,"b":"str","c":18446744073709551615})");
  DFT_CHECK(format<Json>(0, std::string("s"), 1u) ==
            R"({"a":0,"b":"s","c":1})");
  DFT_CHECK(format<Json>(1, std::string_view("v"), 2L) ==
            R"({"a":1,"b":"v","c":2})");
  const char* null_str = nullptr;
  DFT_CHECK(format<Json>(1, null_str, 2) == R"({"a":1,"b":"","c":2})");
  DFT_CHECK(format<Json>(1, "say \"hi\"\\\n\x01", 2) ==
            R"({"a":1,"b":"say \"hi\"\\\u000a\u0001","c":2})");
  DFT_CHECK(format<Leading>(line_format::Raw{"[\"a\"]"}, "\"") ==
            R"(["a"]-\")");
  DFT_CHECK(line_format::quoted("a\"b\tc") == R"("a\"b\u0009c")");
  DFT_CHECK(format<Literal>(5) == "x{}y5");
  DFT_CHECK(format<Leading>(1, 2) == "1-2");

  // A line longer than the limit is cut, and still ends in a newline.
  static char buf[DFTRACER_SERIALIZATION_EVENT_MAX + 16];
  std::string big(DFTRACER_SERIALIZATION_EVENT_MAX * 2, 'z');
  line_format::Line w(buf);
  line_format::append<Json>(w, 1, big, 2);
  DFT_CHECK(w.cut());
  const size_t n = w.finish("test", 0);
  DFT_CHECK(n == DFTRACER_SERIALIZATION_EVENT_MAX - 1);
  DFT_CHECK(buf[n - 1] == '\n' && buf[n] == '\0');

  // With an overflow string the same line goes there whole.
  std::string overflow;
  line_format::Line whole(buf, &overflow);
  line_format::append<Json>(whole, 1, big, 2);
  DFT_CHECK(!whole.cut());
  DFT_CHECK(whole.finish("test", 0) == 0);
  DFT_CHECK(overflow == "{\"a\":1,\"b\":\"" + big + "\",\"c\":2}\n");
  // A line that fits does not touch it.
  std::string unused;
  line_format::Line small(buf, &unused);
  line_format::append<Json>(small, 1, "a", 2);
  DFT_CHECK(small.finish("test", 0) == format<Json>(1, "a", 2).size() + 1);
  DFT_CHECK(unused.empty());
  std::cout << "✓ line_format" << std::endl;
}

std::string dbl(double v) {
  char tmp[line_format::kDoubleChars];
  return std::string(tmp, line_format::format_double(tmp, v));
}

// "%g" text in the C locale, and null where JSON has no number.
void test_format_double() {
  DFT_CHECK(dbl(0.0) == "0");
  DFT_CHECK(dbl(-2.5) == "-2.5");
  DFT_CHECK(dbl(0.1) == "0.1");
  DFT_CHECK(dbl(123456789.125) == "1.23457e+08");
  DFT_CHECK(dbl(1e21) == "1e+21");
  DFT_CHECK(dbl(1e-7) == "1e-07");
  DFT_CHECK(dbl(std::numeric_limits<double>::quiet_NaN()) == "null");
  DFT_CHECK(dbl(std::numeric_limits<double>::infinity()) == "null");
  DFT_CHECK(dbl(-std::numeric_limits<double>::infinity()) == "null");
  std::cout << "✓ format_double" << std::endl;
}

// No size cap: a key past the u16 length field, a value past one record and
// more args than a u16 count, written whole through the overflow string.
void test_no_cap_draft() {
  JsonLines js;
  char host[] = "hh";
  js.initialize(nullptr, host);
  static char buf[DFTRACER_SERIALIZATION_EVENT_MAX + 16];
  const std::string key(EventDraft::kLongKey + 10, 'k');
  const std::string value(3 * DFTRACER_SERIALIZATION_EVENT_MAX, 'v');
  constexpr uint32_t kMany = 66000;

  EventDraft args;
  args.set(key, value);
  for (uint32_t i = 0; i < kMany; ++i)
    args.set("a" + std::to_string(i), static_cast<int64_t>(i));
  DFT_CHECK(args.count() == kMany + 1);
  DFT_CHECK(args.entries()[0].key_view() == key);
  DFT_CHECK(args.entries()[0].value_view() == value);
  // A copy keeps the long entries.
  EventDraft copy = args;
  DFT_CHECK(copy.count() == kMany + 1);
  DFT_CHECK(copy.entries()[0].key_view() == key);
  DFT_CHECK(copy.entries()[0].value_view() == value);

  std::string overflow;
  const size_t n = js.data(
      buf, 9, "big", "APP", TraceEventType::TRACE_TYPE_LIBC_IO, 1, 2, &copy, 42,
      7, SHM_EVENT_INC_METADATA | SHM_EVENT_HAS_METADATA, &overflow);
  DFT_CHECK(n == 0);
  std::string want =
      "{\"id\":9,\"name\":\"big\",\"cat\":\"APP\",\"type\":3,"
      "\"pid\":42,\"tid\":7,\"ts\":1,\"dur\":2,\"ph\":1,"
      "\"args\":{\"hhash\":\"hh\",\"" +
      key + "\":\"" + value + "\"";
  for (uint32_t i = 0; i < kMany; ++i)
    want += ",\"a" + std::to_string(i) + "\":" + std::to_string(i);
  want += "}}\n";
  DFT_CHECK(overflow == want);
  std::cout << "✓ no cap on a draft" << std::endl;
}

std::string line(const char* buf, size_t n) { return std::string(buf, n); }

// A data event as the service decodes it from the ring.
const ipc::DecodedEvent& decoded(std::vector<uint8_t>& bytes,
                                 ipc::DecodedEvent& event, int index,
                                 const char* name, const char* category,
                                 TimeResolution ts, TimeResolution dur,
                                 const EventDraft* args, bool include) {
  ipc::ByteWriter w(bytes);
  ipc::encode_event_entries(w, index, name, category,
                            TraceEventType::TRACE_TYPE_LIBC_IO, ts, dur, args,
                            42, 7,
                            (include ? SHM_EVENT_INC_METADATA : 0) |
                                (args != nullptr ? SHM_EVENT_HAS_METADATA : 0));
  DFT_CHECK(ipc::decode_event(bytes.data(), bytes.size(), event));
  return event;
}

void test_json_lines_bytes() {
  JsonLines js;
  char host[] = "hh";
  js.initialize(nullptr, host);
  static char buf[DFTRACER_SERIALIZATION_EVENT_MAX + 16];

  std::vector<uint8_t> bytes;
  ipc::DecodedEvent event;
  size_t n = js.data(
      buf, decoded(bytes, event, 3, "read", "POSIX", 100, 20, nullptr, true));
  DFT_CHECK(line(buf, n) ==
            "{\"id\":3,\"name\":\"read\",\"cat\":\"POSIX\",\"type\":3,"
            "\"pid\":42,\"tid\":7,\"ts\":100,\"dur\":20,\"ph\":1}\n");

  EventDraft args;
  args.set("size", static_cast<int64_t>(4096));
  n = js.data(buf,
              decoded(bytes, event, 4, "write", "POSIX", 5, 6, &args, true));
  DFT_CHECK(line(buf, n) ==
            "{\"id\":4,\"name\":\"write\",\"cat\":\"POSIX\",\"type\":3,"
            "\"pid\":42,\"tid\":7,\"ts\":5,\"dur\":6,\"ph\":1,"
            "\"args\":{\"hhash\":\"hh\",\"size\":4096}}\n");

  auto* m = new Metadata();
  m->insert_or_assign("fname", std::string("/a/b"));
  n = js.counter(buf, 1, "mem", "PAPI", TraceEventType::TRACE_TYPE_PAPI, 9, 42,
                 7, m);
  DFT_CHECK(line(buf, n) ==
            "{\"name\":\"mem\",\"cat\":\"PAPI\",\"type\":11,\"ts\":9,"
            "\"ph\":2,\"pid\":42,\"tid\":7,"
            "\"args\":{\"hhash\":\"hh\",\"fname\":\"/a/b\"}}\n");
  n = js.counter(buf, 1, "mem", "PAPI", TraceEventType::TRACE_TYPE_PAPI, 9, 42,
                 7, nullptr);
  DFT_CHECK(line(buf, n) ==
            "{\"name\":\"mem\",\"cat\":\"PAPI\",\"type\":11,\"ts\":9,"
            "\"ph\":2,\"pid\":42,\"tid\":7}\n");

  n = js.metadata(buf, "/a/b", "f00d", "FH",
                  TraceEventType::TRACE_TYPE_DFTRACER, 42, 7, true);
  DFT_CHECK(line(buf, n) ==
            "{\"name\":\"FH\",\"cat\":\"dftracer\",\"type\":1,\"pid\":42,"
            "\"tid\":7,\"ph\":4,\"args\":{\"hhash\":\"hh\",\"name\":\"/a/b\","
            "\"value\":\"f00d\"}}\n");
  n = js.metadata(buf, "/a\"b\n", "f00d", "FH",
                  TraceEventType::TRACE_TYPE_DFTRACER, 42, 7, true);
  DFT_CHECK(line(buf, n) ==
            "{\"name\":\"FH\",\"cat\":\"dftracer\",\"type\":1,\"pid\":42,"
            "\"tid\":7,\"ph\":4,\"args\":{\"hhash\":\"hh\","
            "\"name\":\"/a\\\"b\\u000a\",\"value\":\"f00d\"}}\n");
  n = js.metadata(buf, "rank", "3", "PR", TraceEventType::TRACE_TYPE_DFTRACER,
                  42, 7, false);
  DFT_CHECK(line(buf, n) ==
            "{\"name\":\"PR\",\"cat\":\"dftracer\",\"type\":1,\"pid\":42,"
            "\"tid\":7,\"ph\":4,\"args\":{\"hhash\":\"hh\",\"name\":\"rank\","
            "\"value\":3}}\n");

  n = js.record(buf, "FS", "\"level\":\"file\"",
                TraceEventType::TRACE_TYPE_DFTRACER, 42, 7);
  DFT_CHECK(line(buf, n) ==
            "{\"name\":\"FS\",\"cat\":\"dftracer\",\"type\":1,\"pid\":42,"
            "\"tid\":7,\"ph\":4,\"args\":{\"hhash\":\"hh\","
            "\"level\":\"file\"}}\n");
  Metadata fields;
  fields.insert_or_assign("level", std::string("dir"));
  n = js.record(buf, "FS", &fields, TraceEventType::TRACE_TYPE_DFTRACER, 42, 7);
  DFT_CHECK(line(buf, n) ==
            "{\"name\":\"FS\",\"cat\":\"dftracer\",\"type\":1,\"pid\":42,"
            "\"tid\":7,\"ph\":4,\"args\":{\"hhash\":\"hh\","
            "\"level\":\"dir\"}}\n");

  // Without DFTRACER_INC_METADATA an event keeps no optional args.
  args.reset();
  args.set("size", static_cast<int64_t>(1));
  n = js.data(buf,
              decoded(bytes, event, 5, "read", "POSIX", 1, 2, &args, false));
  DFT_CHECK(line(buf, n) ==
            "{\"id\":5,\"name\":\"read\",\"cat\":\"POSIX\",\"type\":3,"
            "\"pid\":42,\"tid\":7,\"ts\":1,\"dur\":2,\"ph\":1}\n");
  std::cout << "✓ JsonLines bytes" << std::endl;
}
}  // namespace

int main() {
  test_formatter();
  test_format_double();
  test_no_cap_draft();
  test_json_lines_bytes();
  return 0;
}
