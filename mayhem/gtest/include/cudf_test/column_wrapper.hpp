// Host-only stand-in for cpp/include/cudf_test/column_wrapper.hpp. Only read_written_footer() in
// cpp/tests/io/experimental/parquet_footer_facade_test.cpp uses column wrappers, to build a table for
// cudf::io::write_parquet (a GPU writer). Converting one throws, so that helper can never run here;
// mayhem/test.sh filters out its two callers (RealFooterRoundTrip, EmptyKeyValueValueWrittenByWriter).
#pragma once
#include <cudf/column/column_view.hpp>
#include <initializer_list>
#include <stdexcept>
#include <string>
namespace cudf::test {
struct gpu_column_wrapper {
  operator cudf::column_view() const { throw std::runtime_error("column wrappers need a CUDA GPU"); }
};
template <typename T>
struct fixed_width_column_wrapper : gpu_column_wrapper {
  fixed_width_column_wrapper(std::initializer_list<T>) {}
};
struct strings_column_wrapper : gpu_column_wrapper {
  strings_column_wrapper(std::initializer_list<std::string>) {}
};
}  // namespace cudf::test
