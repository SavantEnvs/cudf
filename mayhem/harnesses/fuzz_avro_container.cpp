// Fuzz libcudf's Avro object container header parser, cudf::io::avro::container::parse
// (cpp/src/io/avro/avro.cpp). read_avro() (cpp/src/io/avro/reader_impl.cu, init_and_select_rows)
// runs it on the host over the whole raw file before any GPU work: magic, metadata map, varints,
// the JSON schema (schema_parser) and the block list with its sync markers, then the column list.
// Byte 0 stands in for read_avro's options: the low nibble is skip_rows (0-15), the high nibble
// num_rows (0-14, or 15 for read_avro's default of -1, which converts to SIZE_MAX exactly as the
// size_type -> size_t parameter conversion in init_and_select_rows does). The rest is the file.
#include "io/avro/avro.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, size_t size)
{
  if (size < 1) { return -1; }
  size_t const first_row    = data[0] & 0x0f;
  size_t const num_rows_sel = data[0] >> 4;
  size_t const max_num_rows = num_rows_sel == 0x0f ? SIZE_MAX : num_rows_sel;
  cudf::io::avro::file_metadata md;
  cudf::io::avro::container pod(data + 1, size - 1);
  try {
    (void)pod.parse(&md, max_num_rows, first_row);
  } catch (std::exception const&) {
    // parse() reports broken invariants with CUDF_EXPECTS (cudf::logic_error).
  }
  return 0;
}
