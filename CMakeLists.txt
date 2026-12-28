cmake_minimum_required(VERSION 3.22)
project(agent_protocols VERSION 2.0.0 LANGUAGES CXX)

find_package(nlohmann_json 3.12 QUIET)
if(NOT nlohmann_json_FOUND)
  set(json_header "${CMAKE_CURRENT_BINARY_DIR}/vendor/nlohmann/json.hpp")
  set(json_sha aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63)
  file(DOWNLOAD
    "https://raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp"
    "${json_header}" EXPECTED_HASH SHA256=${json_sha} TLS_VERIFY ON TIMEOUT 60)
  add_library(agent_protocols_json INTERFACE)
  target_include_directories(agent_protocols_json SYSTEM INTERFACE "${CMAKE_CURRENT_BINARY_DIR}/vendor")
  add_library(nlohmann_json::nlohmann_json ALIAS agent_protocols_json)
endif()

# 既存のスキーマをそのまま組み込み、実行時のパスやネットワークへの依存をなくす。
set(registry "")
foreach(kind IN ITEMS common IntentContract TaskSeed Acceptance PublishGate Evidence CloudEvent)
  set(schema "${CMAKE_CURRENT_SOURCE_DIR}/schemas/v2/${kind}.schema.json")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${schema}")
  file(READ "${schema}" body)
  string(APPEND registry "{\"${kind}\", Json::parse(R\"schema(${body})schema\")},\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/schema_registry.inc" CONTENT "${registry}")

add_library(agent_protocols STATIC
  cpp/src/gates.cpp cpp/src/policy.cpp cpp/src/validation.cpp cpp/src/graph.cpp
  cpp/src/migration.cpp cpp/src/schema.cpp cpp/src/id.cpp)
add_library(agent_protocols::agent_protocols ALIAS agent_protocols)
target_compile_features(agent_protocols PUBLIC cxx_std_20)
target_include_directories(agent_protocols PUBLIC cpp/include PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(agent_protocols PUBLIC nlohmann_json::nlohmann_json)
if(WIN32)
  target_link_libraries(agent_protocols PRIVATE bcrypt)
else()
  find_package(OpenSSL REQUIRED COMPONENTS Crypto)
  target_link_libraries(agent_protocols PRIVATE OpenSSL::Crypto)
endif()

add_executable(agent-protocols cpp/src/main.cpp)
target_link_libraries(agent-protocols PRIVATE agent_protocols)
if(MSVC)
  target_compile_options(agent_protocols PUBLIC /utf-8 /permissive- /W4)
else()
  target_compile_options(agent_protocols PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(MINGW)
  target_link_options(agent-protocols PRIVATE -static -municode)
endif()

if(PROJECT_IS_TOP_LEVEL)
  include(CTest)
  if(BUILD_TESTING)
    add_test(NAME native-contract COMMAND agent-protocols validate
      "${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/intent.json")
    add_test(NAME native-reject-v1 COMMAND agent-protocols validate
      "${CMAKE_CURRENT_SOURCE_DIR}/examples/intent.sample.json")
    set_tests_properties(native-reject-v1 PROPERTIES WILL_FAIL TRUE)
    option(AGENT_PROTOCOLS_PARITY "Run comparisons against the original TypeScript build" OFF)
    if(AGENT_PROTOCOLS_PARITY)
      find_program(NODE_EXECUTABLE node REQUIRED)
      foreach(test IN ITEMS parity migration)
        add_test(NAME ${test}
          COMMAND "${NODE_EXECUTABLE}" "cpp/tests/${test}.mjs" "$<TARGET_FILE:agent-protocols>"
          WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
      endforeach()
    endif()
  endif()
endif()
