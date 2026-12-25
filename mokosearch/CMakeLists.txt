cmake_minimum_required(VERSION 3.16)

project(mokosearch_engine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT DEFINED MOKO_BUILD_TESTS)
  option(MOKO_BUILD_TESTS "Build mokosearch tests" ON)
endif()
if(NOT DEFINED MOKO_BUILD_BENCHMARKS)
  option(MOKO_BUILD_BENCHMARKS "Build mokosearch benchmarks" ON)
endif()

find_package(Threads REQUIRED)

add_subdirectory(
  "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/lmdb"
  "${CMAKE_CURRENT_BINARY_DIR}/lmdb")

add_library(moko STATIC
  moko/record/DataType.cpp
  moko/record/Value.cpp
  moko/record/FieldMeta.cpp
  moko/record/RecordMeta.cpp
  moko/record/RecordLayout.cpp
  moko/record/RecordCodec.cpp
  moko/search/Analyzer.cpp
  moko/search/Query.cpp
  moko/search/SearchEngine.cpp
  moko/storage/Keys.cpp
  moko/storage/StorageCodec.cpp
  moko/storage/Lmdb.cpp
  moko/storage/Shard.cpp)

target_include_directories(moko
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(moko PUBLIC lmdb Threads::Threads)
target_compile_options(moko PRIVATE -Wall -Wextra -Wpedantic)

if(MOKO_BUILD_TESTS)
  enable_testing()
  find_package(GTest QUIET)
  if(GTest_FOUND)
    add_executable(moko-tests
      moko/base/tests/VarintTest.cpp
      moko/record/tests/DataTypeTest.cpp
      moko/record/tests/FieldMetaTest.cpp
      moko/record/tests/RecordMetaTest.cpp
      moko/record/tests/RecordLayoutTest.cpp
      moko/record/tests/RecordCodecTest.cpp
      moko/record/tests/ValueTest.cpp
      moko/search/tests/AnalyzerTest.cpp
      moko/search/tests/QueryTest.cpp
      moko/search/tests/SearchEngineTest.cpp
      moko/storage/tests/KeysTest.cpp
      moko/storage/tests/LmdbTest.cpp
      moko/storage/tests/StorageCodecTest.cpp
      moko/storage/tests/ShardTest.cpp)
    target_link_libraries(moko-tests PRIVATE
      moko
      GTest::gtest_main)
    target_compile_options(moko-tests PRIVATE -Wall -Wextra -Wpedantic)
    include(GoogleTest)
    gtest_discover_tests(moko-tests)
  else()
    message(WARNING "GTest not found; moko-tests will not be built")
  endif()
endif()

if(MOKO_BUILD_BENCHMARKS)
  add_executable(moko-bench benchmarks/bench.cpp)
  target_link_libraries(moko-bench PRIVATE moko)
  target_compile_options(moko-bench PRIVATE -Wall -Wextra -Wpedantic)

  add_executable(moko-lmdb-stats benchmarks/lmdb_stats.cpp)
  target_link_libraries(moko-lmdb-stats PRIVATE moko)
  target_compile_options(moko-lmdb-stats PRIVATE -Wall -Wextra -Wpedantic)
endif()
