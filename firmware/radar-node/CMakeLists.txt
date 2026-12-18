cmake_minimum_required(VERSION 3.16)

# Los componentes compartidos están en la raíz del repositorio.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")

# La versión de la app sale de `git describe` (los tags tienen la forma v0.1.0).
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# dependencies.lock anota el target: la placa de pruebas (ESP32, sdkconfig.esp32-pruebas, que se compila con
# -D IDF_TARGET=esp32) usa su propio lock para no pisar el del ESP32-C3.
if(IDF_TARGET AND NOT IDF_TARGET STREQUAL "esp32c3")
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_CURRENT_LIST_DIR}/dependencies.lock.${IDF_TARGET}")
endif()

project(radar-node)
