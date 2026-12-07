cmake_minimum_required(VERSION 3.20)
project(cpp2c
    VERSION 1.0.0
    DESCRIPTION "Translates a subset of C++ to C"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

# The compiler as a library – used by the program and by the tests
add_library(cpp2c_lib STATIC
    src/error.cpp
    src/lexer.cpp
    src/types.cpp
    src/preprocessor.cpp
    src/parser.cpp
    src/sema.cpp
    src/sema_expr.cpp
    src/sema_stmt.cpp
    src/sema_template.cpp
    src/codegen.cpp
    src/compiler.cpp)
target_include_directories(cpp2c_lib PUBLIC src)

add_executable(cpp2c src/main.cpp)
target_link_libraries(cpp2c PRIVATE cpp2c_lib)

# ----- Tests -----------------------------------------------------------------
enable_testing()

add_executable(unit_tests tests/unit_tests.cpp)
target_link_libraries(unit_tests PRIVATE cpp2c_lib)
add_test(NAME unit COMMAND unit_tests)

add_executable(error_tests tests/error_tests.cpp)
target_link_libraries(error_tests PRIVATE cpp2c_lib)
add_test(NAME errors COMMAND error_tests)

add_executable(integration_tests tests/integration_tests.cpp)
target_link_libraries(integration_tests PRIVATE cpp2c_lib)
target_compile_definitions(integration_tests PRIVATE
    CPP2C_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    CPP2C_WORK_DIR="${CMAKE_CURRENT_BINARY_DIR}/testtmp")
add_test(NAME integration COMMAND integration_tests)
