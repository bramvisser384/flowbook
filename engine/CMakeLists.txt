add_library(lob_core INTERFACE)
target_include_directories(lob_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(lob_core INTERFACE cxx_std_17)

add_executable(gen_data src/gen_data_main.cpp)
target_link_libraries(gen_data PRIVATE lob_core)

add_executable(lob_benchmark src/benchmark_main.cpp)
target_link_libraries(lob_benchmark PRIVATE lob_core)
