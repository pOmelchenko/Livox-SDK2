cmake_minimum_required(VERSION 3.20)

project(livox_upgrade_lifecycle_tests LANGUAGES CXX)

enable_testing()
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/LivoxSdkTestSource.cmake")

option(UPGRADE_LIFECYCLE_ENABLE_SANITIZERS
  "Enable address and undefined sanitizers" OFF)

find_package(Threads REQUIRED)

add_executable(livox_upgrade_lifecycle_tests
  upgrade_lifecycle_tests.cpp
  "${LIVOX_SDK_SOURCE_DIR}/sdk_core/upgrade/livox_lidar_upgrader.cpp"
  "${LIVOX_SDK_SOURCE_DIR}/sdk_core/upgrade/firmware.cpp"
  "${LIVOX_SDK_SOURCE_DIR}/3rdparty/FastCRC/FastCRCsw.cpp"
)

target_compile_features(livox_upgrade_lifecycle_tests PRIVATE cxx_std_11)
target_include_directories(livox_upgrade_lifecycle_tests PRIVATE
  "${LIVOX_SDK_SOURCE_DIR}/include"
  "${LIVOX_SDK_SOURCE_DIR}/sdk_core"
)
target_include_directories(livox_upgrade_lifecycle_tests SYSTEM PRIVATE
  "${LIVOX_SDK_SOURCE_DIR}/3rdparty"
)
target_link_libraries(livox_upgrade_lifecycle_tests PRIVATE Threads::Threads)

if(UPGRADE_LIFECYCLE_ENABLE_SANITIZERS)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    message(FATAL_ERROR "Upgrade lifecycle sanitizers require Clang or GCC")
  endif()
  set(UPGRADE_LIFECYCLE_SANITIZERS
    -fsanitize=address,undefined
    -fno-omit-frame-pointer
    -fno-sanitize-recover=all
  )
  target_compile_options(livox_upgrade_lifecycle_tests PRIVATE
    ${UPGRADE_LIFECYCLE_SANITIZERS}
  )
  target_link_options(livox_upgrade_lifecycle_tests PRIVATE
    ${UPGRADE_LIFECYCLE_SANITIZERS}
  )
endif()

add_test(
  NAME livox_upgrade_lifecycle_tests
  COMMAND livox_upgrade_lifecycle_tests
)
set_tests_properties(livox_upgrade_lifecycle_tests PROPERTIES
  TIMEOUT 45
  LABELS downstream_regression
)
