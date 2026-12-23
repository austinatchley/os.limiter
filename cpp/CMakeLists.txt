cmake_minimum_required(VERSION 3.16)
project(oslimiter_core CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Quality switches (#12). OSL_WERROR: strict GCC warnings as errors (clang adds -Wsign-conversion to
# -Wconversion, which flags every int index, so the strict set is GCC's). OSL_SANITIZE: ASan + UBSan.
option(OSL_WERROR "Strict warnings as errors (GCC; /W4 /WX on MSVC)" OFF)
option(OSL_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
# OSL_RTSAN: RealtimeSanitizer (clang >= 20). Functions marked OSL_NONBLOCKING (Limiter::process and the
# setters the audio thread calls) abort on any allocation, lock or blocking system call.
option(OSL_RTSAN "Build with RealtimeSanitizer (clang >= 20)" OFF)
if(OSL_WERROR AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  add_compile_options(-Wall -Wextra -Wconversion -Wshadow -Wdouble-promotion -Werror)
endif()
if(OSL_WERROR AND MSVC)                   # the MSVC counterpart (#12): level 4, warnings as errors
  add_compile_options(/W4 /WX)
endif()
if(OSL_SANITIZE AND NOT MSVC)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()
if(OSL_RTSAN)
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 20)
    message(FATAL_ERROR "OSL_RTSAN needs clang >= 20 (configure with -DCMAKE_CXX_COMPILER=clang++-20)")
  endif()
  add_compile_options(-fsanitize=realtime)
  add_link_options(-fsanitize=realtime)
endif()
# OSL_WERROR_CLANG: the strict set with clang, whose -Wconversion also turns on -Wsign-conversion
# (#12). Buffers indexed by int go through osl::IndexedVector so the engine stays clean under it.
option(OSL_WERROR_CLANG "Strict warnings as errors (clang, includes -Wsign-conversion)" OFF)
if(OSL_WERROR_CLANG AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options(-Wall -Wextra -Wconversion -Wshadow -Wdouble-promotion -Werror)
endif()

add_library(osl_core INTERFACE)
target_include_directories(osl_core INTERFACE include)

# The command-line tools: osl_<name> from tools/osl_<name>.cpp
foreach(tool render process convert meter analyze bench compare cpubench)
  add_executable(osl_${tool} tools/osl_${tool}.cpp)
  target_link_libraries(osl_${tool} osl_core)
  if(NOT MSVC)
    target_compile_options(osl_${tool} PRIVATE -Wall -Wextra)
  endif()
endforeach()
target_compile_definitions(osl_cpubench PRIVATE OSL_PROFILE_SLOTS)
if(NOT MSVC)
  # optimised whatever the build type: timings mean nothing otherwise
  target_compile_options(osl_cpubench PRIVATE -O2)
  target_compile_options(osl_render PRIVATE -O2)
endif()

add_executable(osl_tests tests/main.cpp tests/test_ceiling.cpp tests/test_config.cpp tests/test_dither.cpp tests/test_latency.cpp
               tests/test_offline.cpp tests/test_realtime.cpp)
target_link_libraries(osl_tests osl_core)
target_include_directories(osl_tests SYSTEM PRIVATE third_party)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  # osl_tests replaces global operator new/delete with a malloc/free pair to count allocations; GCC
  # cannot see they match.
  target_compile_options(osl_tests PRIVATE -Wno-mismatched-new-delete)
endif()

enable_testing()
add_test(NAME osl_tests COMMAND osl_tests)
if(OSL_RTSAN)
  add_executable(osl_rtsan_selfcheck tests/rtsan_selfcheck.cpp)
  target_link_libraries(osl_rtsan_selfcheck osl_core)
  add_test(NAME rtsan_selfcheck COMMAND osl_rtsan_selfcheck)
  set_tests_properties(rtsan_selfcheck PROPERTIES WILL_FAIL TRUE)
endif()

# osl_bench against the stored results, without Python (ctest --test-dir cpp/build). Each line of runs.txt
# is a name and the arguments, the first of which is the mode.
set(OSL_REPO ${CMAKE_CURRENT_SOURCE_DIR}/..)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${OSL_REPO}/fixtures/expected/runs.txt)
file(STRINGS ${OSL_REPO}/fixtures/expected/runs.txt bench_runs REGEX "^[^#]")
foreach(line ${bench_runs})
  separate_arguments(args UNIX_COMMAND "${line}")
  list(GET args 0 run)
  list(GET args 1 mode)
  list(REMOVE_AT args 0)
  set(dir ${CMAKE_CURRENT_BINARY_DIR}/bench_check/${run})
  add_test(NAME bench_run_${run} COMMAND osl_bench ${args} --fixtures fixtures/corpus --out ${dir}
           WORKING_DIRECTORY ${OSL_REPO})
  add_test(NAME bench_matches_expected_${run}
           COMMAND osl_compare ${OSL_REPO}/fixtures/expected/${run} ${dir} ${mode})
  set_tests_properties(bench_run_${run} PROPERTIES FIXTURES_SETUP bench_${run})
  set_tests_properties(bench_matches_expected_${run} PROPERTIES FIXTURES_REQUIRED bench_${run})
endforeach()

# the analysis metrics on stored clips vs stored values, without Python or the engine (#8)
add_test(NAME analysis_matches_expected COMMAND osl_analyze --check ${CMAKE_CURRENT_SOURCE_DIR}/../fixtures/analysis)
