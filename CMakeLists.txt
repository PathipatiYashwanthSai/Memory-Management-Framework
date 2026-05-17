cmake_minimum_required(VERSION 3.16)

project(memory_contexts LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(memory_contexts
    src/memory_context.cpp
)

target_include_directories(memory_contexts
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(memory_context_example
    examples/main.cpp
)

target_link_libraries(memory_context_example
    PRIVATE memory_contexts
)
