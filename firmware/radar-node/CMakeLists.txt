cmake_minimum_required(VERSION 3.16)

# Los componentes compartidos están en la raíz del repositorio.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")

# La versión de la app sale de `git describe` (los tags tienen la forma v0.1.0).
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(radar-node)
