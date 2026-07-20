cmake_minimum_required(VERSION 3.16)
project(lob_market_making_simulator CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")

if(MINGW)
  # Statically link the MinGW runtime so built executables/extension modules
  # don't depend on libgcc_s_seh-1.dll/libstdc++-6.dll/libwinpthread-1.dll
  # being on PATH -- notably important for the pybind11 .pyd, since Python
  # 3.8+'s DLL-search-path hardening ignores PATH entirely for extension
  # module dependencies (see README "Build notes").
  add_link_options(-static-libgcc -static-libstdc++ -static)
endif()

option(LOB_BUILD_TESTS "Build C++ unit tests (fetches GoogleTest)" ON)
option(LOB_BUILD_BINDINGS "Build pybind11 Python bindings" ON)

add_subdirectory(engine)

if(LOB_BUILD_TESTS)
  include(FetchContent)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.14.0
  )
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  add_subdirectory(tests/cpp)
endif()

if(LOB_BUILD_BINDINGS)
  find_package(Python3 COMPONENTS Interpreter Development REQUIRED)
  find_package(pybind11 CONFIG QUIET)
  if(pybind11_FOUND)
    add_subdirectory(bindings)
  else()
    message(WARNING "pybind11 not found via find_package; set CMAKE_PREFIX_PATH to the pybind11 cmake dir "
                     "(python -c \"import pybind11; print(pybind11.get_cmake_dir())\") to enable bindings.")
  endif()
endif()
