# Mosquitto con la configuración adentro de la imagen, con dueño y permisos que el broker exige para
# el archivo de ACL (montarlo desde la Pi lo deja legible por todos y con otro dueño).
FROM eclipse-mosquitto:2
COPY --chown=mosquitto:mosquitto --chmod=0600 mosquitto.conf acl /mosquitto/config/
