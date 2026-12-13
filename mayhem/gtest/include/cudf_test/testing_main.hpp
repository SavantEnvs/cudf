// Host-only stand-in for cpp/include/cudf_test/testing_main.hpp: CUDF_TEST_PROGRAM_MAIN() becomes a
// plain GoogleTest main (upstream's run_test_main sets up rmm/CUDA memory resources).
#pragma once
#include <gtest/gtest.h>
#define CUDF_TEST_PROGRAM_MAIN()                    \
  int main(int argc, char** argv)                   \
  {                                                 \
    ::testing::InitGoogleTest(&argc, argv);         \
    return RUN_ALL_TESTS();                         \
  }
