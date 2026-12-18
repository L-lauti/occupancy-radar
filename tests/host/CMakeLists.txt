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
FetchContent_MakeAvailable(unity)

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

# --- Tests -----------------------------------------------------------------

enable_testing()

# occ_add_test(<nombre> <bibliotecas...>) compila <nombre>.c como ejecutable de test.
function(occ_add_test name)
    add_executable(${name} "${name}.c")
    target_link_libraries(${name} PRIVATE unity::framework ${ARGN})
    target_compile_options(${name} PRIVATE ${OCC_TEST_WARNINGS})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

occ_add_test(test_device_id devcfg_host)
occ_add_test(test_ld2450 ld2450_host)
target_compile_definitions(test_ld2450 PRIVATE LD2450_FIXTURES_DIR="${CMAKE_CURRENT_LIST_DIR}/../fixtures/ld2450")
