cmake_minimum_required(VERSION 3.16)
project(matchbox LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(MB_WERROR "Treat warnings as errors" OFF)
option(MB_SANITIZE "Build with AddressSanitizer + UBSan (non-MSVC)" OFF)

# Header-only engine, exposed as an INTERFACE target.
add_library(matchbox INTERFACE)
target_include_directories(matchbox INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(matchbox INTERFACE cxx_std_20)

# Warning flags applied to our own targets (not propagated to the interface).
add_library(mb_warnings INTERFACE)
if(MSVC)
  target_compile_options(mb_warnings INTERFACE /W4 /permissive-)
  if(MB_WERROR)
    target_compile_options(mb_warnings INTERFACE /WX)
  endif()
else()
  target_compile_options(mb_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
  if(MB_WERROR)
    target_compile_options(mb_warnings INTERFACE -Werror)
  endif()
endif()

if(MB_SANITIZE AND NOT MSVC)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=address,undefined)
endif()

enable_testing()

add_executable(mb_tests tests/test_order_book.cpp)
target_link_libraries(mb_tests PRIVATE matchbox mb_warnings)
target_include_directories(mb_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME mb_tests COMMAND mb_tests)

add_executable(matchbox_cli app/matchbox_cli.cpp)
target_link_libraries(matchbox_cli PRIVATE matchbox mb_warnings)

add_executable(mb_bench bench/bench.cpp)
target_link_libraries(mb_bench PRIVATE matchbox mb_warnings)
