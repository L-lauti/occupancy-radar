#!/usr/bin/env bash
# Prepara una Raspberry Pi 4B recién instalada (Raspberry Pi OS Lite de 64 bits,
# Debian 13) como servidor de occupancy-radar. Se puede correr más de una vez.
#
# Uso, en la Pi y con el repo clonado:
#   sudo occupancy-radar/server/pi/setup.sh
#
# Qué hace:
#   - actualiza el sistema e instala git, Docker Engine con Compose, los clientes
#     de mosquitto, Python con venv y avahi (la Pi responde como <hostname>.local);
#   - activa las actualizaciones de seguridad automáticas;
#   - pone un tope a los logs de Docker para no llenar la SD;
#   - apaga el ahorro de energía del Wi-Fi (el broker tiene que responder siempre);
#   - deja el SSH solo con clave, si el usuario ya tiene una clave autorizada;
#   - libera la UART de GPIO14/15 para el simulador de tramas del LD2450 (fase 1).
# Al final avisa si hace falta reiniciar.
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
  echo "Correrlo con sudo." >&2
  exit 1
fi

TARGET_USER="${SUDO_USER:-pi}"
TARGET_HOME=$(getent passwd "$TARGET_USER" | cut -d: -f6)
BOOT=/boot/firmware
reboot_needed=0

step() { printf '\n== %s\n' "$*"; }

step "Sistema actualizado y paquetes base"
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get -y full-upgrade
apt-get -y install ca-certificates curl git iw mosquitto-clients python3-venv avahi-daemon unattended-upgrades

step "Actualizaciones de seguridad automáticas"
cat > /etc/apt/apt.conf.d/20auto-upgrades <<'EOF'
APT::Periodic::Update-Package-Lists "1";
APT::Periodic::Unattended-Upgrade "1";
EOF

step "Docker Engine y Compose (repositorio oficial de Docker)"
if ! command -v docker >/dev/null 2>&1; then
  install -m 0755 -d /etc/apt/keyrings
  curl -fsSL https://download.docker.com/linux/debian/gpg -o /etc/apt/keyrings/docker.asc
  chmod a+r /etc/apt/keyrings/docker.asc
  codename=$(. /etc/os-release && echo "$VERSION_CODENAME")
  cat > /etc/apt/sources.list.d/docker.sources <<EOF
Types: deb
URIs: https://download.docker.com/linux/debian
Suites: $codename
Components: stable
Architectures: $(dpkg --print-architecture)
Signed-By: /etc/apt/keyrings/docker.asc
EOF
  apt-get update
  apt-get -y install docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin
fi
if [ ! -f /etc/docker/daemon.json ]; then
  # Tope de logs por contenedor: 3 archivos de 10 MB.
  cat > /etc/docker/daemon.json <<'EOF'
{
  "log-driver": "json-file",
  "log-opts": { "max-size": "10m", "max-file": "3" }
}
EOF
  systemctl restart docker
fi
systemctl enable --now docker
usermod -aG docker "$TARGET_USER"

step "Wi-Fi sin ahorro de energía"
if command -v nmcli >/dev/null 2>&1; then
  conf=/etc/NetworkManager/conf.d/90-wifi-powersave-off.conf
  if [ ! -f "$conf" ]; then
    # 2 = ahorro de energía desactivado. Se aplica al reiniciar; mientras tanto, con iw.
    printf '[connection]\nwifi.powersave = 2\n' > "$conf"
    reboot_needed=1
  fi
  iw dev wlan0 set power_save off 2>/dev/null || true
fi

step "SSH solo con clave"
if [ -s "$TARGET_HOME/.ssh/authorized_keys" ]; then
  # sshd se queda con el primer valor que lee: este archivo va antes que 50-cloud-init.conf.
  cat > /etc/ssh/sshd_config.d/10-occupancy-radar.conf <<'EOF'
PasswordAuthentication no
KbdInteractiveAuthentication no
PermitRootLogin no
EOF
  sshd -t
  systemctl try-reload-or-restart ssh.service
else
  echo "  $TARGET_USER no tiene claves en ~/.ssh/authorized_keys: el ingreso con contraseña sigue activo."
fi

step "UART de GPIO14/15 para el simulador de tramas"
# El simulador escribe a 256000 baudios: se usa la UART PL011 en GPIO14/15 (/dev/serial0)
# y se apaga el Bluetooth de la Pi, que la ocupa por defecto. Sin consola serie en esos pines.
if ! grep -q '^dtoverlay=disable-bt' "$BOOT/config.txt"; then
  printf '\n[all]\n# occupancy-radar: UART PL011 en GPIO14/15 para el simulador de tramas\nenable_uart=1\ndtoverlay=disable-bt\n' >> "$BOOT/config.txt"
  reboot_needed=1
fi
if grep -qE 'console=(serial0|ttyAMA0|ttyS0),[0-9]+ ' "$BOOT/cmdline.txt"; then
  sed -i -E 's/console=(serial0|ttyAMA0|ttyS0),[0-9]+ //' "$BOOT/cmdline.txt"
  reboot_needed=1
fi
systemctl disable --now hciuart.service 2>/dev/null || true
usermod -aG dialout "$TARGET_USER"

step "Resumen"
docker --version
docker compose version
[ -f /var/run/reboot-required ] && reboot_needed=1
if [ "$reboot_needed" -eq 1 ]; then
  echo "Falta reiniciar para aplicar todos los cambios: sudo reboot"
fi
echo "El grupo docker se aplica en la próxima sesión de $TARGET_USER."
