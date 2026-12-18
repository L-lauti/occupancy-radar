# Tests unitarios en la PC: los componentes de lógica pura se compilan y se corren en la PC con Unity.
#
#   cmake -S tests/host -B build-host [-DOCC_SANITIZE=ON]
#   cmake --build build-host
#   ctest --test-dir build-host --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(occupancy_radar_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(OCC_SANITIZE "Compilar con AddressSanitizer y UndefinedBehaviorSanitizer" OFF)
if(OCC_SANITIZE)
    if(MSVC)
        message(FATAL_ERROR "OCC_SANITIZE solo funciona con GCC o Clang")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    add_link_options(-fsanitize=address,undefined)
endif()

include(FetchContent)
FetchContent_Declare(
    unity
    GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
    GIT_TAG v2.6.1
    GIT_SHALLOW TRUE
)
# cJSON es el mismo que trae ESP-IDF (componente json). Solo se usan sus fuentes: SOURCE_SUBDIR apunta a una
# carpeta que no existe para que no se configure su propio CMakeLists.
FetchContent_Declare(
    cjson
    GIT_REPOSITORY https://github.com/DaveGamble/cJSON.git
    GIT_TAG v1.7.19
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR sin-cmake
)
FetchContent_MakeAvailable(unity cjson)
# Los tests comparan números de los JSON con TEST_ASSERT_EQUAL_DOUBLE.
target_compile_definitions(unity PUBLIC UNITY_INCLUDE_DOUBLE)

set(COMPONENTS_DIR "${CMAKE_CURRENT_LIST_DIR}/../../components")

# Warnings estrictos para el código bajo prueba.
if(MSVC)
    set(OCC_STRICT_WARNINGS /W4 /WX)
    set(OCC_TEST_WARNINGS /W4 /WX)
else()
    set(OCC_STRICT_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Werror)
    set(OCC_TEST_WARNINGS -Wall -Wextra -Werror)
endif()

# --- Componentes bajo prueba -----------------------------------------------

add_library(devcfg_host STATIC "${COMPONENTS_DIR}/devcfg/device_id.c")
target_include_directories(devcfg_host PUBLIC "${COMPONENTS_DIR}/devcfg/include")
target_compile_options(devcfg_host PRIVATE ${OCC_STRICT_WARNINGS})

add_library(ld2450_host STATIC "${COMPONENTS_DIR}/ld2450/ld2450.c")
target_include_directories(ld2450_host PUBLIC "${COMPONENTS_DIR}/ld2450/include")
target_compile_options(ld2450_host PRIVATE ${OCC_STRICT_WARNINGS})

add_library(cjson_host STATIC "${cjson_SOURCE_DIR}/cJSON.c")
target_include_directories(cjson_host PUBLIC "${cjson_SOURCE_DIR}")
if(NOT MSVC)
    target_link_libraries(cjson_host PUBLIC m)
endif()

add_library(net_host STATIC "${COMPONENTS_DIR}/net/backoff.c")
target_include_directories(net_host PUBLIC "${COMPONENTS_DIR}/net/include")
target_compile_options(net_host PRIVATE ${OCC_STRICT_WARNINGS})

add_library(mqtt_msg_host STATIC "${COMPONENTS_DIR}/mqtt_link/mqtt_msg.c")
target_include_directories(mqtt_msg_host PUBLIC "${COMPONENTS_DIR}/mqtt_link/include")
target_link_libraries(mqtt_msg_host PUBLIC cjson_host)
target_compile_options(mqtt_msg_host PRIVATE ${OCC_STRICT_WARNINGS})

add_library(occupancy_host STATIC "${COMPONENTS_DIR}/occupancy/occupancy.c")
target_include_directories(occupancy_host PUBLIC "${COMPONENTS_DIR}/occupancy/include")
target_link_libraries(occupancy_host PUBLIC ld2450_host)
if(NOT MSVC)
    target_link_libraries(occupancy_host PUBLIC m)
endif()
target_compile_options(occupancy_host PRIVATE ${OCC_STRICT_WARNINGS})

add_library(event_queue_host STATIC "${COMPONENTS_DIR}/event_queue/event_queue.c")
target_include_directories(event_queue_host PUBLIC "${COMPONENTS_DIR}/event_queue/include")
target_compile_options(event_queue_host PRIVATE ${OCC_STRICT_WARNINGS})

add_library(ota_check_host STATIC "${COMPONENTS_DIR}/ota/ota_check.c")
target_include_directories(ota_check_host PUBLIC "${COMPONENTS_DIR}/ota/include")
target_compile_options(ota_check_host PRIVATE ${OCC_STRICT_WARNINGS})

# --- Tests -----------------------------------------------------------------

enable_testing()

# occ_add_test(<nombre> <bibliotecas...>) compila <nombre>.c como ejecutable de test.
function(occ_add_test name)
    add_executable(${name} "${name}.c")
    target_link_libraries(${name} PRIVATE unity::framework ${ARGN})
    target_compile_options(${name} PRIVATE ${OCC_TEST_WARNINGS})
    add_test(NAME ${name} COMMAND ${name})
    # Un test que se cuelga falla en vez de trabar el CI.
    set_tests_properties(${name} PROPERTIES TIMEOUT 60)
endfunction()

occ_add_test(test_backoff net_host)
occ_add_test(test_device_id devcfg_host)
occ_add_test(test_event_queue event_queue_host)
occ_add_test(test_ld2450 ld2450_host)
target_compile_definitions(test_ld2450 PRIVATE LD2450_FIXTURES_DIR="${CMAKE_CURRENT_LIST_DIR}/../fixtures/ld2450")
occ_add_test(test_mqtt_msg mqtt_msg_host)
occ_add_test(test_occupancy occupancy_host)
target_compile_definitions(test_occupancy PRIVATE OCCUPANCY_FIXTURES_DIR="${CMAKE_CURRENT_LIST_DIR}/../fixtures/occupancy")
occ_add_test(test_ota_check ota_check_host)
