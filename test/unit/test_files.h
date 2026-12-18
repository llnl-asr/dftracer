#ifndef DFTRACER_TEST_UNIT_TEST_FILES_H
#define DFTRACER_TEST_UNIT_TEST_FILES_H

#include <isa-l/igzip_lib.h>
#include <stdlib.h>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "check.h"

// A new, empty directory /tmp/<prefix>XXXXXX.
inline std::string make_temp_dir(const char* prefix) {
  std::string path = std::string("/tmp/") + prefix + "XXXXXX";
  DFT_CHECK(mkdtemp(&path[0]) != nullptr);
  return path;
}

// Every gzip member of z, decompressed one after the other.
inline std::string inflate_all(const std::string& z,
                               size_t* members = nullptr) {
  std::string out;
  std::vector<uint8_t> tmp(1u << 16);
  inflate_state s;
  size_t at = 0;
  if (members != nullptr) *members = 0;
  while (at < z.size()) {
    isal_inflate_init(&s);
    s.crc_flag = ISAL_GZIP;
    s.next_in = reinterpret_cast<uint8_t*>(const_cast<char*>(z.data() + at));
    s.avail_in = static_cast<uint32_t>(z.size() - at);
    while (s.block_state != ISAL_BLOCK_FINISH) {
      s.next_out = tmp.data();
      s.avail_out = static_cast<uint32_t>(tmp.size());
      DFT_CHECK(isal_inflate(&s) == ISAL_DECOMP_OK);
      out.append(reinterpret_cast<char*>(tmp.data()), tmp.size() - s.avail_out);
    }
    at = static_cast<size_t>(reinterpret_cast<const char*>(s.next_in) -
                             z.data());
    if (members != nullptr) ++*members;
  }
  return out;
}

inline std::string read_gzip_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  DFT_CHECK(in.good());
  return inflate_all(std::string((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>()));
}

#endif  // DFTRACER_TEST_UNIT_TEST_FILES_H
