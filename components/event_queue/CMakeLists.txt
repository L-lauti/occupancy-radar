# event_queue: cola de eventos persistente. Usa solo stdio de C, así que tests/host la prueba en la PC; en el nodo
# va sobre la partición LittleFS "eventq", que monta la app.
idf_component_register(
    SRCS "event_queue.c"
    INCLUDE_DIRS "include"
)
