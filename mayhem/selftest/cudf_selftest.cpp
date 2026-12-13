// Known-answer tests for the libcudf host code the fuzz harnesses reach: the Parquet footer
// (thrift compact protocol) reader/writer, the regex compiler, the Avro container header parser, the
// Parquet page index / page header / bloom filter header readers and the ORC protobuf tail reader. Built with normal flags by
// mayhem/build.sh; run by mayhem/test.sh. Upstream's own gtests need a GPU, so they cannot run here.
// Usage: cudf_selftest <repo root>. Prints one "PASS <name>" / "FAIL <name>" line per test.
#include "io/avro/avro.hpp"
#include "io/orc/orc.hpp"
#include "io/parquet/compact_protocol_reader.hpp"

#include <cudf/io/experimental/hybrid_scan.hpp>
#include <cudf/io/parquet_schema.hpp>

#include <cudf/io/experimental/parquet_footer.hpp>
#include <cudf/strings/regex/flags.hpp>
#include <cudf/strings/regex/regex_program.hpp>

#include <cstdint>
#include <cstdio>
#include <exception>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace pq = cudf::io::parquet::experimental;
using namespace cudf::strings;

static int failed = 0;
static void check(char const* name, std::function<bool()> fn)
{
  bool ok = false;
  try {
    ok = fn();
  } catch (std::exception const& e) {
    std::printf("  exception: %s\n", e.what());
  }
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) ++failed;
}
static bool throws(std::function<void()> fn)
{
  try {
    fn();
  } catch (std::exception const&) {
    return true;
  }
  return false;
}

static std::vector<uint8_t> slurp(std::string const& path)
{
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static std::vector<uint8_t> footer_of(std::string const& path)
{
  std::ifstream f(path, std::ios::binary);
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (b.size() < 12) return {};
  uint32_t len = b[b.size() - 8] | (b[b.size() - 7] << 8) | (b[b.size() - 6] << 16) |
                 (uint32_t(b[b.size() - 5]) << 24);
  if (len + 8 > b.size()) return {};
  return std::vector<uint8_t>(b.end() - 8 - len, b.end() - 8);
}

int main(int argc, char** argv)
{
  std::string root = argc > 1 ? argv[1] : ".";

  // --- regex compiler ---
  check("regex_groups_count", [] { return regex_program::create("a(b)c(d+)")->groups_count() == 2; });
  check("regex_non_capture", [] {
    return regex_program::create("a(b)c(d+)", regex_flags::DEFAULT, capture_groups::NON_CAPTURE)
             ->groups_count() == 0;
  });
  check("regex_named_noncapture_group", [] { return regex_program::create("(?:ab)(c)")->groups_count() == 1; });
  check("regex_instructions_grow", [] {
    return regex_program::create("abcdef")->instructions_count() >
           regex_program::create("a")->instructions_count();
  });
  check("regex_literal_fast_path_pattern", [] {
    return regex_program::create("hello")->pattern() == "hello";
  });
  check("regex_unbalanced_paren_throws", [] { return throws([] { regex_program::create("a(b"); }); });
  check("regex_bad_quantifier_throws", [] { return throws([] { regex_program::create("*a"); }); });
  check("regex_bad_class_throws", [] { return throws([] { regex_program::create("[a-"); }); });

  // --- parquet footer reader/writer ---
  auto const ex = footer_of(root + "/cpp/examples/parquet_io/example.parquet");
  check("parquet_footer_read", [&] {
    auto md = pq::read_parquet_footer_bytes(ex);
    std::printf("  rows=%lld schema=%zu rgs=%zu\n", (long long)md.num_rows, md.schema.size(),
                md.row_groups.size());
    return md.num_rows > 0 && md.schema.size() > 1 && !md.row_groups.empty() &&
           md.schema[0].num_children + 1 <= static_cast<int>(md.schema.size());
  });
  check("parquet_footer_roundtrip", [&] {
    auto md  = pq::read_parquet_footer_bytes(ex);
    auto out = pq::write_parquet_footer_bytes(md);
    auto md2 = pq::read_parquet_footer_bytes(out);
    auto out2 = pq::write_parquet_footer_bytes(md2);
    return md2.num_rows == md.num_rows && md2.schema.size() == md.schema.size() &&
           md2.row_groups.size() == md.row_groups.size() && md2.created_by == md.created_by &&
           out == out2;
  });
  check("parquet_footer_hand_built", [] {
    cudf::io::parquet::FileMetaData md;
    md.version    = 1;
    md.num_rows   = 42;
    md.created_by = "rlenv";
    md.schema.resize(1);
    md.schema[0].name = "root";
    auto out          = pq::write_parquet_footer_bytes(md);
    auto back         = pq::read_parquet_footer_bytes(out);
    return back.num_rows == 42 && back.created_by == "rlenv" && back.version == 1 &&
           back.schema.size() == 1 && back.schema[0].name == "root";
  });
  check("parquet_footer_garbage_throws", [] {
    std::vector<uint8_t> junk{0xff, 0xff, 0xff, 0xff, 0x0f};
    return throws([&] { (void)pq::read_parquet_footer_bytes(junk); });
  });

  // --- Avro container header (upstream's python/cudf test file: 2 rows of example.avro's User
  // record {name: string, favorite_number: [int, null], favorite_color: [string, null]}) ---
  auto const av = slurp(root + "/python/cudf/cudf/tests/data/avro/example.avro");
  check("avro_container_example", [&] {
    namespace avro = cudf::io::avro;
    avro::file_metadata md;
    avro::container pod(av.data(), av.size());
    if (!pod.parse(&md, SIZE_MAX, 0)) return false;
    std::printf("  codec=%s rows=%d cols=%zu blocks=%zu meta=%zu data=%zu\n", md.codec.c_str(), (int)md.num_rows,
                md.columns.size(), md.block_list.size(), md.metadata_size, md.total_data_size);
    return md.codec == "null" && md.num_rows == 2 && md.total_num_rows == 2 &&
           md.block_list.size() == 1 && md.columns.size() == 3 && md.columns[0].name == "name" &&
           md.columns[1].name == "favorite_number" && md.columns[2].name == "favorite_color" &&
           md.columns[1].schema_null_idx >= 0 && md.columns[0].schema_null_idx == -1 &&
           md.metadata_size + md.total_data_size == av.size();
  });
  check("avro_container_skip_and_limit", [&] {
    namespace avro = cudf::io::avro;
    avro::file_metadata md;
    avro::container pod(av.data(), av.size());
    if (!pod.parse(&md, 1, 1)) return false;
    return md.num_rows == 1 && md.skip_rows == 1 && md.block_list.size() == 1 &&
           md.block_list[0].first_row == 1 && md.block_list[0].num_rows == 1;
  });
  check("avro_container_bad_magic_rejected", [&] {
    namespace avro = cudf::io::avro;
    auto bad = av;
    bad[3]   = 0x02;  // "Obj\x02": wrong container version
    avro::file_metadata md;
    avro::container pod(bad.data(), bad.size());
    return !pod.parse(&md, SIZE_MAX, 0);
  });

  // Parquet page-level thrift (fuzz_parquet_page_index). Bytes are hand-encoded thrift compact
  // protocol, so each expected value follows from parquet.thrift, not from this reader.
  namespace pqs = cudf::io::parquet;
  check("parquet_column_index_hand_built", [] {
    std::vector<uint8_t> const b{0x19, 0x21, 0x02, 0x01,                    // 1: null_pages [false, true]
                                 0x19, 0x28, 0x01, 'a', 0x00,               // 2: min_values ["a", ""]
                                 0x19, 0x28, 0x01, 'z', 0x00,               // 3: max_values ["z", ""]
                                 0x15, 0x02,                                // 4: boundary_order ASCENDING
                                 0x19, 0x26, 0x00, 0x0a,                    // 5: null_counts [0, 5]
                                 0x00};
    pqs::ColumnIndex ci;
    pqs::detail::CompactProtocolReader r(b.data(), b.size());
    r.read(&ci);
    return ci.null_pages == std::vector<bool>{false, true} && ci.min_values.size() == 2 &&
           ci.min_values[0] == std::vector<uint8_t>{'a'} && ci.min_values[1].empty() &&
           ci.max_values[0] == std::vector<uint8_t>{'z'} &&
           ci.boundary_order == pqs::BoundaryOrder::ASCENDING && ci.null_counts.has_value() &&
           *ci.null_counts == std::vector<int64_t>{0, 5} && !r.overread();
  });
  check("parquet_offset_index_hand_built", [] {
    std::vector<uint8_t> const b{0x19, 0x2c,                                // 1: page_locations, 2 structs
                                 0x16, 0x08, 0x15, 0xc8, 0x01, 0x16, 0x00, 0x00,  // {4, 100, 0}
                                 0x16, 0xd0, 0x01, 0x15, 0x64, 0x16, 0x14, 0x00,  // {104, 50, 10}
                                 0x00};
    pqs::OffsetIndex oi;
    pqs::detail::CompactProtocolReader r(b.data(), b.size());
    r.read(&oi);
    auto const& p = oi.page_locations;
    return p.size() == 2 && p[0].offset == 4 && p[0].compressed_page_size == 100 &&
           p[0].first_row_index == 0 && p[1].offset == 104 && p[1].compressed_page_size == 50 &&
           p[1].first_row_index == 10 && !oi.unencoded_byte_array_data_bytes.has_value();
  });
  // PageHeader{type DICTIONARY_PAGE, uncompressed 10, compressed 10,
  //            dictionary_page_header{num_values 3, encoding PLAIN_DICTIONARY}}: 13 bytes.
  std::vector<uint8_t> const dict_hdr{0x15, 0x04, 0x15, 0x14, 0x15, 0x14,
                                      0x4c, 0x15, 0x06, 0x15, 0x04, 0x00, 0x00};
  check("parquet_dictionary_page_length", [&] {
    auto page = dict_hdr;
    page.resize(dict_hdr.size() + 10, 0xab);  // + the 10-byte page body
    auto const len = pqs::experimental::dictionary_page_length(page);
    pqs::PageHeader h;
    pqs::detail::CompactProtocolReader r(dict_hdr.data(), dict_hdr.size());
    r.read(&h);
    return len.has_value() && *len == 23 && h.type == pqs::PageType::DICTIONARY_PAGE &&
           h.dictionary_page_header.num_values == 3 &&
           h.dictionary_page_header.encoding == pqs::Encoding::PLAIN_DICTIONARY && r.bytecount() == 13;
  });
  check("parquet_dictionary_page_length_rejects", [&] {
    auto truncated = dict_hdr;
    truncated.resize(dict_hdr.size() + 9, 0xab);  // body one byte short
    auto data_page = dict_hdr;
    data_page.resize(dict_hdr.size() + 10, 0xab);
    data_page[1] = 0x00;                          // type DATA_PAGE
    return !pqs::experimental::dictionary_page_length(truncated).has_value() &&
           !pqs::experimental::dictionary_page_length(data_page).has_value() &&
           !pqs::experimental::dictionary_page_length({}).has_value();
  });
  check("parquet_bloom_filter_header_hand_built", [] {
    std::vector<uint8_t> const b{0x15, 0x40,               // 1: num_bytes 32
                                 0x1c, 0x1c, 0x00, 0x00,   // 2: algorithm {1: BLOCK}
                                 0x1c, 0x1c, 0x00, 0x00,   // 3: hash {1: XXHASH}
                                 0x1c, 0x1c, 0x00, 0x00,   // 4: compression {1: UNCOMPRESSED}
                                 0x00};
    pqs::BloomFilterHeader h{};
    h.algorithm.algorithm     = pqs::BloomFilterAlgorithm::UNDEFINED;
    h.hash.hash               = pqs::BloomFilterHash::UNDEFINED;
    h.compression.compression = pqs::BloomFilterCompression::UNDEFINED;
    pqs::detail::CompactProtocolReader r(b.data(), b.size());
    r.read(&h);
    return h.num_bytes == 32 && h.algorithm.algorithm == pqs::BloomFilterAlgorithm::SPLIT_BLOCK &&
           h.hash.hash == pqs::BloomFilterHash::XXHASH &&
           h.compression.compression == pqs::BloomFilterCompression::UNCOMPRESSED;
  });

  // ORC protobuf tail (fuzz_orc_tail). Hand-encoded protobuf, values per orc_proto.proto.
  namespace orcd = cudf::io::orc::detail;
  check("orc_postscript_hand_built", [] {
    std::vector<uint8_t> const b{0x08, 0x64,                   // 1: footerLength 100
                                 0x10, 0x01,                   // 2: compression ZLIB
                                 0x18, 0x80, 0x80, 0x10,       // 3: compressionBlockSize 262144
                                 0x22, 0x02, 0x00, 0x0c,       // 4: version [0, 12] (packed)
                                 0x28, 0x1e,                   // 5: metadataLength 30
                                 0x82, 0xf4, 0x03, 0x03, 'O', 'R', 'C'};  // 8000: magic
    orcd::PostScript ps;
    orcd::protobuf_reader(b.data(), b.size()).read(ps);
    return ps.footerLength == 100 && ps.compression == cudf::io::orc::ZLIB &&
           ps.compressionBlockSize == 262144 && ps.version == std::vector<uint32_t>{0, 12} &&
           ps.metadataLength == 30 && ps.magic == "ORC";
  });
  check("orc_footer_hand_built", [] {
    std::vector<uint8_t> const b{0x08, 0x03,                   // 1: headerLength 3
                                 0x1a, 0x0a,                   // 3: stripes, one 10-byte message:
                                 0x08, 0x03, 0x10, 0x0a, 0x18, 0x64, 0x20, 0x14, 0x28, 0x07,
                                 0x30, 0x07,                   // 6: numberOfRows 7
                                 0x40, 0x90, 0x4e};            // 8: rowIndexStride 10000
    orcd::Footer ff;
    orcd::protobuf_reader(b.data(), b.size()).read(ff);
    return ff.headerLength == 3 && ff.stripes.size() == 1 && ff.stripes[0].offset == 3 &&
           ff.stripes[0].indexLength == 10 && ff.stripes[0].dataLength == 100 &&
           ff.stripes[0].footerLength == 20 && ff.stripes[0].numberOfRows == 7 &&
           ff.numberOfRows == 7 && ff.rowIndexStride == 10000 && ff.types.empty();
  });

  std::printf("SUMMARY failed=%d\n", failed);
  return failed ? 1 : 0;
}
