cmake_minimum_required(VERSION 3.16)

project(mokosearch LANGUAGES C CXX)

include(CTest)

option(MOKO_BUILD_ENGINE "Build the C++ search engine (mokosearch/)" ON)
option(MOKO_BUILD_TESTS "Build mokosearch tests" ${BUILD_TESTING})
option(MOKO_BUILD_BENCHMARKS "Build mokosearch benchmarks" ON)

if(MOKO_BUILD_TESTS)
  enable_testing()
endif()

if(MOKO_BUILD_ENGINE)
  add_subdirectory(mokosearch)
endif()
