// Fuzz libcudf's Parquet page-level thrift parsers, which read raw file bytes outside the footer:
//   selector % 4 == 0: ColumnIndex       (reader_impl_helpers.cpp, read_column_indexes:
//                                         reader.read(&col.column_index.value()))
//   selector % 4 == 1: OffsetIndex       (same lambda, reader.read(&col.offset_index.value()))
//   selector % 4 == 2: PageHeader        through the public
//                      cudf::io::parquet::experimental::dictionary_page_length (hybrid_scan.cpp),
//                      which parses PageHeader and its DataPage/DictionaryPage/DataPageV2 headers
//   selector % 4 == 3: BloomFilterHeader (bloom_filter_reader.cu, parse_bloom_filter_header:
//                                         cp.read(&header))
// Byte 0 is the selector; the rest is the serialized struct, exactly the span upstream hands to
// CompactProtocolReader (the page-index blob at col.*_index_offset, the page bytes, or the bloom
// filter bytes at bloom_filter_offset). All of it is host code (compact_protocol_reader.cpp).
#include "io/parquet/compact_protocol_reader.hpp"
#include <cudf/io/parquet_schema.hpp>

#include <cudf/io/experimental/hybrid_scan.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <span>

namespace pq = cudf::io::parquet;

template <typename T>
static void parse(uint8_t const* data, size_t size)
{
  T obj{};
  pq::detail::CompactProtocolReader reader(data, size);
  try {
    reader.read(&obj);
  } catch (std::exception const&) {
    // Malformed thrift is reported with exceptions (cudf::logic_error).
  }
}

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, size_t size)
{
  if (size < 1) { return -1; }
  uint8_t const* body    = data + 1;
  size_t const body_size = size - 1;
  switch (data[0] % 4) {
    case 0: parse<pq::ColumnIndex>(body, body_size); break;
    case 1: parse<pq::OffsetIndex>(body, body_size); break;
    case 2:
      // Catches its own parse errors and returns nullopt.
      (void)pq::experimental::dictionary_page_length(std::span<uint8_t const>(body, body_size));
      break;
    default: parse<pq::BloomFilterHeader>(body, body_size); break;
  }
  return 0;
}
