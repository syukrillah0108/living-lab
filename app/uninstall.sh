#!/bin/bash
# =============================================================
#  uninstall.sh — Hapus stm32-monitor dari sistem
# =============================================================

RED='\033[1;31m'
GRN='\033[1;32m'
YLW='\033[1;33m'
RST='\033[0m'

info()  { echo -e "${GRN}[+]${RST} $1"; }
warn()  { echo -e "${YLW}[!]${RST} $1"; }

SUDO=""
[ "$EUID" -ne 0 ] && SUDO="sudo"

echo -e "${RED}Menghapus stm32-monitor...${RST}"

# Stop & hapus service
if systemctl is-active --quiet stm32-monitor 2>/dev/null; then
    $SUDO systemctl stop    stm32-monitor
    $SUDO systemctl disable stm32-monitor
    info "Service dihentikan."
fi
$SUDO rm -f /etc/systemd/system/stm32-monitor.service
$SUDO systemctl daemon-reload 2>/dev/null

# Hapus binary
$SUDO rm -f /usr/local/bin/stm32-monitor
info "Binary dihapus."

# Hapus config (tanya dulu)
CFG="$HOME/.config/stm32-monitor"
if [ -d "$CFG" ]; then
    read -r -p "Hapus config di $CFG? [y/N] " yn
    [[ "$yn" =~ ^[Yy]$ ]] && rm -rf "$CFG" && info "Config dihapus."
fi

echo -e "${GRN}Selesai.${RST}"
