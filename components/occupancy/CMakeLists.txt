# occupancy: decide cuántas personas hay a partir de los reportes del LD2450 (seguimiento entre tramas, tiempos de
# confirmación y espera, zonas, línea de paso). Lógica pura, sin dependencias de ESP-IDF: tests/host la compila y la
# prueba en la PC con escenarios del simulador.
idf_component_register(
    SRCS "occupancy.c"
    INCLUDE_DIRS "include"
    REQUIRES ld2450
)
