cmake_minimum_required(VERSION 3.16)
project(healthlog_host_test CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(healthlog_test
  test.cpp
  fake_fs.cpp
  ram_device.cpp
  ../../src/components/healthlog/HealthLog.cpp
  ../../src/libs/littlefs/lfs.c
  ../../src/libs/littlefs/lfs_util.c
)

target_include_directories(healthlog_test PRIVATE
  stubs
  ../../src
  ../../src/libs
)

target_compile_definitions(healthlog_test PRIVATE INFINITIME_SON_BUILD)
target_compile_options(healthlog_test PRIVATE -Wall -Wextra -g -UNDEBUG)
