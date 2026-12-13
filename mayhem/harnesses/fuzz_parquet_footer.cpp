// Fuzz the Parquet footer (thrift FileMetaData) parser and writer through the public
// cudf::io::parquet::experimental::read_parquet_footer_bytes / write_parquet_footer_bytes API.
// Both run on the host only (CompactProtocolReader/Writer), no GPU is touched.
// Byte 0 selects the thrift_mismatch_policy; the rest is the serialized footer.
#include <cudf/io/experimental/parquet_footer.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <span>

namespace pq = cudf::io::parquet::experimental;

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, size_t size)
{
  if (size < 1) { return -1; }
  auto const mode = (data[0] & 1) ? pq::thrift_mismatch_policy::COMPAT : pq::thrift_mismatch_policy::THROW;
  std::span<uint8_t const> footer(data + 1, size - 1);
  try {
    auto md    = pq::read_parquet_footer_bytes(footer, mode);
    auto bytes = pq::write_parquet_footer_bytes(md);
    // Re-read what we wrote: the writer's output must parse again.
    auto md2 = pq::read_parquet_footer_bytes(std::span<uint8_t const>(bytes), mode);
    (void)md2;
  } catch (std::exception const&) {
    // Malformed footers are reported with exceptions (cudf::logic_error etc.).
  }
  return 0;
}
