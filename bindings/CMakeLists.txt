pybind11_add_module(lob_engine lob_bindings.cpp)
target_link_libraries(lob_engine PRIVATE lob_core)

set_target_properties(lob_engine PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/python_ext
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/python_ext
)
