cmake_minimum_required(VERSION 3.16)
project(zion-ota-agent VERSION 0.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
add_compile_options(-Wall -Wextra)

find_package(Protobuf REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GRPCPP REQUIRED IMPORTED_TARGET grpc++)

# Code generators must match the libraries we link against. A leftover
# grpc_cpp_plugin from another install (e.g. /usr/local/bin) emits stubs for a
# different gRPC ABI (::grpc_impl::) that do not compile against the headers
# found via pkg-config. On host builds prefer the plugin shipped alongside the
# selected grpc++; cross builds (Yocto) pass -DGRPC_CPP_PLUGIN from the native
# sysroot and are left alone.
if(NOT CMAKE_CROSSCOMPILING AND EXISTS "${GRPCPP_PREFIX}/bin/grpc_cpp_plugin")
  set(GRPC_CPP_PLUGIN "${GRPCPP_PREFIX}/bin/grpc_cpp_plugin" CACHE FILEPATH
      "gRPC C++ code generator matching grpc++ ${GRPCPP_VERSION}" FORCE)
elseif(NOT GRPC_CPP_PLUGIN)
  find_program(GRPC_CPP_PLUGIN grpc_cpp_plugin REQUIRED)
endif()

# Yocto passes -DPROTOC_EXECUTABLE from the native sysroot.
if(NOT PROTOC_EXECUTABLE)
  set(PROTOC_EXECUTABLE ${Protobuf_PROTOC_EXECUTABLE})
endif()
if(NOT PROTOC_EXECUTABLE)
  find_program(PROTOC_EXECUTABLE protoc REQUIRED)
endif()

# Generate protobuf + gRPC stubs from proto/zion/ota/v1/ota.proto
set(PROTO_FILE ${CMAKE_CURRENT_SOURCE_DIR}/proto/zion/ota/v1/ota.proto)
set(GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN_DIR}/zion/ota/v1)
set(GEN_SRCS ${GEN_DIR}/zion/ota/v1/ota.pb.cc ${GEN_DIR}/zion/ota/v1/ota.grpc.pb.cc)
add_custom_command(
  OUTPUT ${GEN_SRCS} ${GEN_DIR}/zion/ota/v1/ota.pb.h ${GEN_DIR}/zion/ota/v1/ota.grpc.pb.h
  COMMAND ${PROTOC_EXECUTABLE}
          --proto_path=${CMAKE_CURRENT_SOURCE_DIR}/proto
          --cpp_out=${GEN_DIR} --grpc_out=${GEN_DIR}
          --plugin=protoc-gen-grpc=${GRPC_CPP_PLUGIN}
          ${PROTO_FILE}
  DEPENDS ${PROTO_FILE})

add_library(zion_ota_proto STATIC ${GEN_SRCS})
target_include_directories(zion_ota_proto PUBLIC ${GEN_DIR})
target_link_libraries(zion_ota_proto PUBLIC PkgConfig::GRPCPP protobuf::libprotobuf)
set_target_properties(zion_ota_proto PROPERTIES COMPILE_OPTIONS "-w")

add_library(zion_ota_core STATIC
  src/probe.cpp src/state_reader.cpp src/package_store.cpp src/package_inspector.cpp
  src/boot_files.cpp src/boot_control.cpp src/swupdate_status.cpp src/failure_reason.cpp src/auto_confirm.cpp src/installer.cpp src/service_impl.cpp src/util/sha256.cpp src/util/proc.cpp
  src/util/file.cpp)
target_include_directories(zion_ota_core PUBLIC src)
target_link_libraries(zion_ota_core PUBLIC zion_ota_proto OpenSSL::Crypto pthread)

add_executable(zion-ota-agent src/main.cpp)
target_compile_definitions(zion-ota-agent PRIVATE ZION_OTA_AGENT_VERSION="${PROJECT_VERSION}")
target_link_libraries(zion-ota-agent PRIVATE zion_ota_core)

install(TARGETS zion-ota-agent RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
install(FILES systemd/zion-ota-agent.service DESTINATION lib/systemd/system)

option(ZION_OTA_BUILD_TESTS "Build unit tests" ON)
if(ZION_OTA_BUILD_TESTS)
  find_package(GTest)
  if(GTest_FOUND)
    enable_testing()
    add_executable(zion-ota-tests test/state_reader_test.cpp test/server_test.cpp test/boot_control_test.cpp test/recovery_test.cpp test/auto_confirm_test.cpp
      test/package_store_test.cpp test/failure_reason_test.cpp)
    target_link_libraries(zion-ota-tests PRIVATE zion_ota_core GTest::gtest_main)
    add_test(NAME unit COMMAND zion-ota-tests)
  endif()
endif()
