SET(TEST_WITH_VALKEY_VERSION "7.2.5" CACHE STRING "Valkey version used when running tests.")

if(ENABLE_TLS)
  # Generate TLS certs and keys when needed
  set(TLS_CONFIGS ca.crt ca.key ca.txt valkey.crt valkey.key client.crt client.key)
  add_custom_command(
    OUTPUT ${TLS_CONFIGS}
    COMMAND openssl genrsa -out ca.key 4096
    COMMAND openssl req -x509 -new -nodes -sha256 -key ca.key -days 3650 -subj '/CN=Valkey Test CA' -out ca.crt
    COMMAND openssl genrsa -out valkey.key 2048
    COMMAND openssl req -new -sha256 -key valkey.key -subj '/CN=Valkey Server Test Cert' | openssl x509 -req -sha256 -CA ca.crt -CAkey ca.key -CAserial ca.txt -CAcreateserial -days 365 -out valkey.crt
    COMMAND openssl genrsa -out client.key 2048
    COMMAND openssl req -new -sha256 -key client.key -subj '/CN=Valkey Client Test Cert' | openssl x509 -req -sha256 -CA ca.crt -CAkey ca.key -CAserial ca.txt -CAcreateserial -days 365 -out client.crt
    )
  add_custom_target(generate_tls_configs DEPENDS ${TLS_CONFIGS})
  set(TLS_LIBRARY valkey_tls)
endif()

if(ENABLE_IPV6_TESTS)
  set(NO_IPV6 "")
else()
  set(NO_IPV6 "true") # Ignore command
endif()

# Targets to setup clusters for testing
if(TEST_WITH_REDIS_VERSION)
  set(CLUSTER_SCRIPT "${CMAKE_SOURCE_DIR}/tests/scripts/redis-cluster")
  set(CLUSTER_VERSION "REDIS_VERSION=${TEST_WITH_REDIS_VERSION}")
else()
  set(CLUSTER_SCRIPT "${CMAKE_SOURCE_DIR}/tests/scripts/valkey-cluster")
  set(CLUSTER_VERSION "VALKEY_VERSION=${TEST_WITH_VALKEY_VERSION}")
endif()
if(ENABLE_TLS)
  # A TLS-only server for the TLS case in ct_adapters.c.
  set(TLS_SERVER PORT=7300 CERT_DIR=${CMAKE_CURRENT_BINARY_DIR} ${CLUSTER_VERSION}
                 "${CMAKE_SOURCE_DIR}/tests/scripts/tls-server")
  set(TLS_SERVER_START COMMAND ${TLS_SERVER} start)
  set(TLS_SERVER_STOP COMMAND ${TLS_SERVER} stop)
endif()
add_custom_target(start
  COMMAND PORT=7000 ${CLUSTER_VERSION} ${CLUSTER_SCRIPT} start
  COMMAND PORT=7100 ${CLUSTER_VERSION} ADDITIONAL_OPTIONS='--requirepass secretword --masterauth secretword' ADDITIONAL_CLI_OPTIONS='-a secretword' ${CLUSTER_SCRIPT} start
  COMMAND ${NO_IPV6} PORT=7200 ${CLUSTER_VERSION} CLUSTER_HOST=::1 ADDITIONAL_OPTIONS='--bind ::1' ADDITIONAL_CLI_OPTIONS='-h ::1' ${CLUSTER_SCRIPT} start
  ${TLS_SERVER_START}
)
add_custom_target(stop
  COMMAND PORT=7000 ${CLUSTER_SCRIPT} stop
  COMMAND PORT=7100 ${CLUSTER_SCRIPT} stop
  COMMAND ${NO_IPV6} PORT=7200 ${CLUSTER_SCRIPT} stop
  ${TLS_SERVER_STOP}
)
if(ENABLE_TLS)
  add_dependencies(start generate_tls_configs)
endif()

find_library(LIBEVENT_LIBRARY event HINTS /usr/lib/x86_64-linux-gnu)
find_path(LIBEVENT_INCLUDE_DIR event2/event.h)
if(LIBEVENT_INCLUDE_DIR)
  include_directories(${LIBEVENT_INCLUDE_DIR})
endif()
if(MSVC OR MINGW)
  find_library(LIBEVENT_LIBRARY Libevent)
else()
  # Undefine any -DNDEBUG to make sure that tests can assert.
  # CMake defines NDEBUG in Release and RelWithDebInfo.
  add_compile_options("-UNDEBUG")
endif()

# Build tests/ct_adapters.c with tests/adapters/loop_<name>.h: ct_adapter_<name>.
# Extra arguments are libraries to link.
function(add_ct_adapter_test name)
  add_executable(ct_adapter_${name} ct_adapters.c test_utils.c)
  target_compile_definitions(ct_adapter_${name} PRIVATE
                             TEST_LOOP_HEADER="adapters/loop_${name}.h")
  if(ENABLE_TLS)
    # The certificates are created by the start target.
    target_compile_definitions(ct_adapter_${name} PRIVATE VALKEY_TEST_TLS
                               TLS_CA_CERT="${CMAKE_CURRENT_BINARY_DIR}/ca.crt")
  endif()
  target_link_libraries(ct_adapter_${name} valkey ${TLS_LIBRARY} ${ARGN})
  add_test(NAME ct_adapter_${name} COMMAND "$<TARGET_FILE:ct_adapter_${name}>")
endfunction()

# Add the non-cluster test binary.
# Some tests are unit tests which require us to include private headers.
add_executable(client_test client_test.c)
target_include_directories(client_test PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(client_test valkey_unittest)
add_test(NAME client_test COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/test.sh")
if(ENABLE_TLS)
  target_compile_definitions(client_test PUBLIC VALKEY_TEST_TLS=1)
  set_property(TEST client_test APPEND PROPERTY ENVIRONMENT "TEST_TLS=1")
endif()
if(ENABLE_RDMA)
  target_compile_definitions(client_test PUBLIC VALKEY_TEST_RDMA=1)
  set_property(TEST client_test APPEND PROPERTY ENVIRONMENT "TEST_RDMA=1")
endif()
if(ENABLE_CARES AND NOT WIN32)
  target_compile_definitions(client_test PUBLIC VALKEY_USE_CARES=1)
endif()
if(LIBEVENT_LIBRARY)
  target_compile_definitions(client_test PUBLIC VALKEY_TEST_ASYNC=1)
  target_link_libraries(client_test ${LIBEVENT_LIBRARY})
  set_property(TEST client_test APPEND PROPERTY ENVIRONMENT "TEST_CLUSTER=1")
endif()
if(TEST_WITH_REDIS_VERSION)
  set_property(TEST client_test APPEND PROPERTY ENVIRONMENT "VALKEY_SERVER=redis-server")
endif()

# Unit tests
add_executable(ut_parse_cmd ut_parse_cmd.c test_utils.c)
target_include_directories(ut_parse_cmd PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(ut_parse_cmd valkey_unittest)
add_test(NAME ut_parse_cmd COMMAND "$<TARGET_FILE:ut_parse_cmd>")

add_executable(ut_slotmap_update ut_slotmap_update.c)
target_include_directories(ut_slotmap_update PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(ut_slotmap_update valkey_unittest)
add_test(NAME ut_slotmap_update COMMAND "$<TARGET_FILE:ut_slotmap_update>")

add_executable(ut_slot_by_key ut_slot_by_key.c)
target_link_libraries(ut_slot_by_key valkey_unittest)
add_test(NAME ut_slot_by_key COMMAND "$<TARGET_FILE:ut_slot_by_key>")

add_executable(ut_timer ut_timer.c)
target_include_directories(ut_timer PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(ut_timer valkey_unittest)
add_test(NAME ut_timer COMMAND "$<TARGET_FILE:ut_timer>")

if(NOT WIN32 AND NOT CYGWIN AND NOT ENABLE_CARES)
  add_executable(ut_connect_fallback ut_connect_fallback.c)
  target_compile_options(ut_connect_fallback PRIVATE -Wno-pedantic)
  target_link_libraries(ut_connect_fallback valkey_unittest dl)
  add_test(NAME ut_connect_fallback COMMAND "$<TARGET_FILE:ut_connect_fallback>")
endif()

if(ENABLE_CARES AND NOT WIN32)
  add_executable(ut_dns_cares ut_dns_cares.c)
  target_link_libraries(ut_dns_cares valkey_unittest)
  add_test(NAME ut_dns_cares COMMAND "$<TARGET_FILE:ut_dns_cares>")
endif()

# Cluster tests
add_executable(ct_commands ct_commands.c test_utils.c)
target_link_libraries(ct_commands valkey ${TLS_LIBRARY})
add_test(NAME ct_commands COMMAND "$<TARGET_FILE:ct_commands>")

add_executable(ct_async_poll ct_async_poll.c test_utils.c)
target_link_libraries(ct_async_poll valkey ${TLS_LIBRARY})
add_test(NAME ct_async_poll COMMAND "$<TARGET_FILE:ct_async_poll>")
add_ct_adapter_test(poll)

if (LIBEVENT_LIBRARY)
  add_ct_adapter_test(libevent ${LIBEVENT_LIBRARY})

  add_executable(ct_connection ct_connection.c test_utils.c)
  target_link_libraries(ct_connection valkey ${TLS_LIBRARY} ${LIBEVENT_LIBRARY})
  add_test(NAME ct_connection COMMAND "$<TARGET_FILE:ct_connection>")

  add_executable(ct_pipeline ct_pipeline.c)
  target_link_libraries(ct_pipeline valkey ${TLS_LIBRARY} ${LIBEVENT_LIBRARY})
  add_test(NAME ct_pipeline COMMAND "$<TARGET_FILE:ct_pipeline>")

  add_executable(ct_connection_ipv6 ct_connection_ipv6.c)
  target_link_libraries(ct_connection_ipv6 valkey ${TLS_LIBRARY} ${LIBEVENT_LIBRARY})
  add_test(NAME ct_connection_ipv6 COMMAND "$<TARGET_FILE:ct_connection_ipv6>")
  if(NOT ENABLE_IPV6_TESTS)
    set_tests_properties(ct_connection_ipv6 PROPERTIES DISABLED True)
  endif()

  add_executable(ct_out_of_memory_handling ct_out_of_memory_handling.c)
  target_link_libraries(ct_out_of_memory_handling valkey ${TLS_LIBRARY} ${LIBEVENT_LIBRARY})
  add_test(NAME ct_out_of_memory_handling COMMAND "$<TARGET_FILE:ct_out_of_memory_handling>")

  add_executable(ct_specific_nodes ct_specific_nodes.c test_utils.c)
  target_link_libraries(ct_specific_nodes valkey ${TLS_LIBRARY} ${LIBEVENT_LIBRARY})
  add_test(NAME ct_specific_nodes COMMAND "$<TARGET_FILE:ct_specific_nodes>")

  # Tests using simulated Valkey node
  add_executable(clusterclient clusterclient.c)
  target_link_libraries(clusterclient valkey ${TLS_LIBRARY})
  add_executable(clusterclient_async clusterclient_async.c)
  target_link_libraries(clusterclient_async valkey ${TLS_LIBRARY} ${LIBEVENT_LIBRARY})
  add_test(NAME set-get-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/set-get-test.sh"
                   "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME set-get-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/set-get-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME ask-redirect-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/ask-redirect-test.sh"
                    "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME ask-redirect-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/ask-redirect-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME ask-redirect-using-cluster-nodes-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/ask-redirect-using-cluster-nodes-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME moved-redirect-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/moved-redirect-test.sh"
                   "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME moved-redirect-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/moved-redirect-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME moved-redirect-using-cluster-nodes-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/moved-redirect-using-cluster-nodes-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME dbsize-to-all-nodes-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/dbsize-to-all-nodes-test.sh"
                   "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME dbsize-to-all-nodes-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/dbsize-to-all-nodes-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME dbsize-to-all-nodes-during-scaledown-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/dbsize-to-all-nodes-during-scaledown-test.sh"
                   "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME dbsize-to-all-nodes-during-scaledown-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/dbsize-to-all-nodes-during-scaledown-test-async.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME timeout-handling-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/timeout-handling-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME connect-error-using-cluster-nodes-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/connect-error-using-cluster-nodes-test.sh"
                   "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME command-from-callback-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/command-from-callback-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME ask-redirect-connection-error-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/ask-redirect-connection-error-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME cluster-down-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/cluster-down-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME connection-error-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/connection-error-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME redirect-with-hostname-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/redirect-with-hostname-test.sh"
                   "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME redirect-with-ipv6-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/redirect-with-ipv6-test.sh"
                   "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME redirect-with-ipv6-async-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/redirect-with-ipv6-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  if(NOT ENABLE_IPV6_TESTS)
    set_tests_properties(redirect-with-ipv6-test PROPERTIES DISABLED True)
    set_tests_properties(redirect-with-ipv6-async-test PROPERTIES DISABLED True)
  endif()
  add_test(NAME redirect-with-hostname-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/redirect-with-hostname-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME cluster-scale-down-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/cluster-scale-down-test.sh"
                  "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME slots-not-served-test
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/slots-not-served-test.sh"
                   "$<TARGET_FILE:clusterclient>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME slots-not-served-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/slots-not-served-test-async.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME client-disconnect-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/client-disconnect-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME client-disconnect-without-slotmap-update-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/client-disconnect-without-slotmap-update-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME connect-during-cluster-startup-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/connect-during-cluster-startup-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
  add_test(NAME connect-during-cluster-startup-using-cluster-nodes-test-async
           COMMAND "${CMAKE_SOURCE_DIR}/tests/scripts/connect-during-cluster-startup-using-cluster-nodes-test.sh"
                   "$<TARGET_FILE:clusterclient_async>"
           WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/tests/scripts/")
endif()

find_library(LIBUV_LIBRARY uv HINTS /usr/lib/x86_64-linux-gnu)
find_path(LIBUV_INCLUDE_DIR uv.h)
if(LIBUV_LIBRARY AND LIBUV_INCLUDE_DIR)
  add_ct_adapter_test(libuv ${LIBUV_LIBRARY})
  target_include_directories(ct_adapter_libuv SYSTEM PRIVATE ${LIBUV_INCLUDE_DIR})
else()
  add_test(NAME ct_adapter_libuv COMMAND "")
  set_tests_properties(ct_adapter_libuv PROPERTIES DISABLED True)
endif()

find_library(LIBEV_LIBRARY ev HINTS /usr/lib/x86_64-linux-gnu)
find_path(LIBEV_INCLUDE_DIR ev.h)
if(LIBEV_LIBRARY AND LIBEV_INCLUDE_DIR)
  add_ct_adapter_test(libev ${LIBEV_LIBRARY})
  target_include_directories(ct_adapter_libev SYSTEM PRIVATE ${LIBEV_INCLUDE_DIR})
else()
  add_test(NAME ct_adapter_libev COMMAND "")
  set_tests_properties(ct_adapter_libev PROPERTIES DISABLED True)
endif()

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(GLIB_LIBRARY IMPORTED_TARGET glib-2.0)
endif()
if(GLIB_LIBRARY_FOUND)
  add_ct_adapter_test(glib PkgConfig::GLIB_LIBRARY)
  # From clang-22 and https://github.com/llvm/llvm-project/pull/162662 the
  # use of `__COUNTER__` in glib-2.0 causes warnings, e.g. in glib/gmacros.h:1243.
  # Disabling the c2y-extensions warning until corrected in GLib.
  if(CMAKE_C_COMPILER_ID MATCHES "Clang" AND
     CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 22)
    target_compile_options(ct_adapter_glib PRIVATE -Wno-c2y-extensions)
  endif()
else()
  add_test(NAME ct_adapter_glib COMMAND "")
  set_tests_properties(ct_adapter_glib PROPERTIES DISABLED True)
endif()

find_path(LIBSDEVENT_INCLUDE_DIR systemd/sd-event.h)
find_library(LIBSDEVENT_LIBRARY systemd)
if(LIBSDEVENT_INCLUDE_DIR AND LIBSDEVENT_LIBRARY)
  add_ct_adapter_test(libsdevent ${LIBSDEVENT_LIBRARY})
  target_include_directories(ct_adapter_libsdevent SYSTEM PRIVATE ${LIBSDEVENT_INCLUDE_DIR})
else()
  add_test(NAME ct_adapter_libsdevent COMMAND "")
  set_tests_properties(ct_adapter_libsdevent PROPERTIES DISABLED True)
endif()

find_path(IVYKIS_INCLUDE_DIR iv.h)
find_library(IVYKIS_LIBRARY ivykis)
if(IVYKIS_INCLUDE_DIR AND IVYKIS_LIBRARY)
  add_ct_adapter_test(ivykis ${IVYKIS_LIBRARY})
  target_include_directories(ct_adapter_ivykis SYSTEM PRIVATE ${IVYKIS_INCLUDE_DIR})
else()
  add_test(NAME ct_adapter_ivykis COMMAND "")
  set_tests_properties(ct_adapter_ivykis PROPERTIES DISABLED True)
endif()

find_path(LIBHV_INCLUDE_DIR hv/hloop.h)
find_library(LIBHV_LIBRARY hv)
if(LIBHV_INCLUDE_DIR AND LIBHV_LIBRARY)
  add_ct_adapter_test(libhv ${LIBHV_LIBRARY})
  target_include_directories(ct_adapter_libhv SYSTEM PRIVATE ${LIBHV_INCLUDE_DIR})
else()
  add_test(NAME ct_adapter_libhv COMMAND "")
  set_tests_properties(ct_adapter_libhv PROPERTIES DISABLED True)
endif()
