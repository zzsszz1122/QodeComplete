cmake_minimum_required(VERSION 3.21)
project(QodeCompleteCoreTests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Test)

enable_testing()

add_executable(qodecomplete_core_tests
    project_edit_tests.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../QodeComplete/src/projectindex.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../QodeComplete/src/projectindex.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../QodeComplete/src/editops.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../QodeComplete/src/editops.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../QodeComplete/src/providerprofiles.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../QodeComplete/src/providerprofiles.h
)

target_include_directories(qodecomplete_core_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../QodeComplete/src
)
target_link_libraries(qodecomplete_core_tests PRIVATE Qt6::Core Qt6::Test)
if (MSVC)
    target_compile_options(qodecomplete_core_tests PRIVATE /utf-8)
endif()

add_test(NAME qodecomplete_core_tests COMMAND qodecomplete_core_tests)
if (WIN32)
    set_tests_properties(qodecomplete_core_tests PROPERTIES
        ENVIRONMENT "PATH=$<TARGET_FILE_DIR:Qt6::Core>\\;$ENV{PATH}")
endif()
