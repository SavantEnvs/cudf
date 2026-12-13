// Fuzz libcudf's ORC protobuf metadata parser, cudf::io::orc::protobuf_reader (cpp/src/io/orc/orc.cpp).
// orc::metadata::metadata (orc.cpp) runs it on the host over the raw file tail: the PostScript, then
// the (decompressed) Footer and Metadata sections; aggregate_orc_metadata.cpp runs it on each
// StripeFooter. Byte 0 selects the message, the rest is its serialized bytes:
//   selector % 4 == 0: PostScript   1: Footer   2: Metadata   3: StripeFooter
// The metadata constructor itself is not used: it needs a cudf::io::datasource and the codec
// dispatch (cudf::io::detail::decompress), which do not link without the nvcc build.
#include "io/orc/orc.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>

namespace orc = cudf::io::orc::detail;

template <typename T>
static void parse(uint8_t const* data, size_t size)
{
  T obj{};
  try {
    orc::protobuf_reader(data, size).read(obj);
  } catch (std::exception const&) {
    // Malformed protobuf is reported with exceptions (cudf::logic_error).
  }
}

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, size_t size)
{
  if (size < 1) { return -1; }
  uint8_t const* body    = data + 1;
  size_t const body_size = size - 1;
  switch (data[0] % 4) {
    case 0: parse<orc::PostScript>(body, body_size); break;
    case 1: parse<orc::Footer>(body, body_size); break;
    case 2: parse<orc::Metadata>(body, body_size); break;
    default: parse<orc::StripeFooter>(body, body_size); break;
  }
  return 0;
}
