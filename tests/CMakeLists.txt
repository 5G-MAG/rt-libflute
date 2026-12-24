# CMake configuration for unit tests
# Assumes parent CMakeLists.txt set option(BUILD_TESTING ...)
cmake_minimum_required(VERSION 3.16)

# GoogleTest requires at least C++17
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

# Fetch GoogleTest only if not already provided and not explicitly disabled

FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.17.0
        GIT_SHALLOW TRUE
)

# For Windows: Prevent overriding the parent project's compiler/linker settings
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

enable_testing()

include(GoogleTest)

function(add_flute_test_executable target_name test_source test_prefix)
  add_executable(${target_name}
          ${test_source}
  )

  target_link_libraries(
          ${target_name}
          PRIVATE
          flute
          GTest::gtest_main
  )

  target_include_directories(${target_name} PRIVATE ${PROJECT_SOURCE_DIR}/include)

  # The tests bind fixed UDP ports and join multicast groups on the loopback interface, so two of them
  # running at the same time (ctest -j) fail on each other; the lock makes ctest run them one at a time.
  gtest_discover_tests(${target_name}
          TEST_PREFIX ${test_prefix}
          PROPERTIES RESOURCE_LOCK flute_udp_ports
  )
endfunction()

add_flute_test_executable(flute_unit_tests test_transmitter.cpp "unit:")
add_flute_test_executable(flute_e2e_tests test_end_to_end.cpp "e2e:")
add_flute_test_executable(flute_protocol_tests test_protocol_fixes.cpp "protocol:")
add_flute_test_executable(flute_fdt_growth_tests test_fdt_growth.cpp "fdt_growth:")
add_flute_test_executable(flute_compression_tests test_compression.cpp "compression:")
add_flute_test_executable(flute_raptor_codec_tests test_raptor_codec.cpp "raptor_codec:")
add_flute_test_executable(flute_raptor_tests test_raptor_fec.cpp "raptor:")
add_flute_test_executable(flute_raptor_e2e_tests test_raptor_e2e.cpp "raptor_e2e:")
add_flute_test_executable(flute_raptor_small_objects_tests test_raptor_small_objects.cpp "raptor_small_objects:")
add_flute_test_executable(flute_c5d650eecf62_raptor_repair_set_tests test_c5d650eecf62_raptor_repair_set.cpp "c5d650eecf62_raptor_repair_set:")
add_flute_test_executable(flute_fdt_carousel_tests test_fdt_carousel.cpp "fdt_carousel:")
add_flute_test_executable(flute_fdt_order_tests test_fdt_order.cpp "fdt_order:")
add_flute_test_executable(flute_fdt_renewal_tests test_fdt_renewal.cpp "fdt_renewal:")
add_flute_test_executable(flute_6346aba7a2f9_fdt_retention_tests test_6346aba7a2f9_fdt_retention.cpp "6346aba7a2f9_fdt_retention:")
add_flute_test_executable(flute_thread_safety_tests test_thread_safety.cpp "thread_safety:")
add_flute_test_executable(flute_fdt_attribute_tests test_fdt_attributes.cpp "fdt_attributes:")
add_flute_test_executable(flute_fdt_repair_attribute_tests test_fdt_repair_attributes.cpp "fdt_repair_attributes:")
add_flute_test_executable(flute_receiver_checksum_tests test_receiver_checksum.cpp "receiver_checksum:")
add_flute_test_executable(flute_receiver_expiry_tests test_receiver_expiry.cpp "receiver_expiry:")
add_flute_test_executable(flute_receiver_fdt_expiry_callback_tests test_receiver_fdt_expiry_callback.cpp "receiver_fdt_expiry_callback:")
add_flute_test_executable(flute_d7077b556ecb_wallclock_tests test_d7077b556ecb_wallclock.cpp "d7077b556ecb_wallclock:")
add_flute_test_executable(flute_9172573cfbe5_traffic_class_tests test_9172573cfbe5_traffic_class.cpp "9172573cfbe5_traffic_class:")
add_flute_test_executable(flute_8880d0636e44_first_packet_tests test_8880d0636e44_first_packet.cpp "8880d0636e44_first_packet:")
add_flute_test_executable(flute_f3a52c4e7ab0_unicast_object_tests test_f3a52c4e7ab0_unicast_object.cpp "f3a52c4e7ab0_unicast_object:")
add_flute_test_executable(flute_receiver_tunnel_tests test_receiver_tunnel.cpp "e2e:receiver_tunnel:")
add_flute_test_executable(flute_ipsec_tests test_ipsec.cpp "ipsec:")
add_flute_test_executable(flute_2f47db13a5f6_tunnel_family_tests test_2f47db13a5f6_tunnel_family.cpp "2f47db13a5f6_tunnel_family:")
add_flute_test_executable(flute_130e1abe9035_profiled_file_etag_tests test_130e1abe9035_profiled_file_etag.cpp "130e1abe9035_profiled_file_etag:")
add_flute_test_executable(flute_8c11385e579f_profiled_cache_control_tests test_8c11385e579f_380e78c7bea3_profiled_cache_control.cpp "8c11385e579f_profiled_cache_control:")
add_flute_test_executable(flute_43ea0c37ee3a_fec_redundancy_level_tests test_43ea0c37ee3a_fec_redundancy_level.cpp "43ea0c37ee3a_fec_redundancy_level:")
add_flute_test_executable(flute_cd1e27bf947d_packet_fec_tests test_cd1e27bf947d_packet_fec.cpp "cd1e27bf947d_packet_fec:")
add_flute_test_executable(flute_example_tests test_examples.cpp "examples:")
# The example tests drive the real flute-receiver program, so they need it built and its path.
add_dependencies(flute_example_tests flute-receiver)
target_compile_definitions(flute_example_tests PRIVATE FLUTE_RECEIVER_BIN="$<TARGET_FILE:flute-receiver>")
add_flute_test_executable(flute_07e4c5643a83_mbms_download_protection_tests test_07e4c5643a83_mbms_download_protection.cpp "07e4c5643a83_mbms_download_protection:")
add_flute_test_executable(flute_07e4c5643a83_fdt_wrapper_tests test_07e4c5643a83_fdt_wrapper.cpp "07e4c5643a83_fdt_wrapper:")
