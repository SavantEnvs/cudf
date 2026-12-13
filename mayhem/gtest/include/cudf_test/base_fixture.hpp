// Host-only stand-in for cpp/include/cudf_test/base_fixture.hpp, used by mayhem/build.sh to build
// upstream's host-only parquet footer gtests without the GPU test library (libcudftestutil/rmm).
#pragma once
#include <gtest/gtest.h>
namespace cudf::test {
struct BaseFixture : public ::testing::Test {};
}
