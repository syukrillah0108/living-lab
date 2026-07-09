#!/bin/bash
# =============================================================
#  install.sh — Install stm32-monitor di Armbian / Ubuntu / Debian
#  Jalankan: chmod +x install.sh && ./install.sh
# =============================================================

set -e

RED='\033[1;31m'
GRN='\033[1;32m'
YLW='\033[1;33m'
CYN='\033[1;36m'
WHT='\033[1;37m'
RST='\033[0m'

info()  { echo -e "${GRN}[+]${RST} $1"; }
warn()  { echo -e "${YLW}[!]${RST} $1"; }
error() { echo -e "${RED}[x]${RST} $1"; exit 1; }
step()  { echo -e "\n${CYN}=== $1 ===${RST}"; }
ask()   { echo -e "${WHT}[?]${RST} $1"; }

echo -e "${CYN}"
echo "+----------------------------------------------+"
echo "|      STM32 MONITOR  -  Installer v2.0        |"
echo "|            Armbian / Debian / Ubuntu          |"
echo "+----------------------------------------------+"
echo -e "${RST}"

# =============================================================
#  CEK ROOT ATAU SUDO
# =============================================================
if [ "$EUID" -ne 0 ]; then
    SUDO="sudo"
    warn "Bukan root, menggunakan sudo."
else
    SUDO=""
fi

# =============================================================
#  DETEKSI DISTRO
# =============================================================
step "Deteksi sistem"
if command -v apt-get &>/dev/null; then
    PKG_MGR="apt-get"
    info "Package manager: apt-get"
elif command -v pacman &>/dev/null; then
    PKG_MGR="pacman"
    info "Package manager: pacman"
elif command -v dnf &>/dev/null; then
    PKG_MGR="dnf"
    info "Package manager: dnf"
else
    error "Package manager tidak dikenali."
fi

# =============================================================
#  INSTALL DEPENDENSI
# =============================================================
step "Install dependensi"

if [ "$PKG_MGR" = "apt-get" ]; then
    $SUDO apt-get update -q
    $SUDO apt-get install -y \
        build-essential \
        libmysqlclient-dev \
        wget curl \
        2>/dev/null \
    || $SUDO apt-get install -y \
        build-essential \
        default-libmysqlclient-dev \
        wget curl
elif [ "$PKG_MGR" = "pacman" ]; then
    $SUDO pacman -Sy --noconfirm gcc mariadb-libs wget curl
elif [ "$PKG_MGR" = "dnf" ]; then
    $SUDO dnf install -y gcc-c++ community-mysql-devel wget curl
fi
info "Dependensi terpasang."

# =============================================================
#  DOWNLOAD json.hpp
# =============================================================
step "Download nlohmann/json"
mkdir -p include
if [ ! -f include/json.hpp ]; then
    URL="https://github.com/nlohmann/json/releases/download/v3.11.3/json.hpp"
    wget -q --show-progress "$URL" -O include/json.hpp \
    || curl -L "$URL" -o include/json.hpp \
    || error "Gagal download json.hpp. Cek koneksi internet."
    info "json.hpp diunduh."
else
    info "json.hpp sudah ada, skip."
fi

# =============================================================
#  BUILD
# =============================================================
step "Build aplikasi"
make clean
make
info "Build selesai."

# =============================================================
#  INSTALL BINARY
# =============================================================
step "Install binary"
$SUDO make install
info "Binary terpasang di /usr/local/bin/stm32-monitor"

# =============================================================
#  IZIN SERIAL PORT
# =============================================================
step "Izin serial port"
if ! groups "$USER" | grep -q dialout; then
    $SUDO usermod -aG dialout "$USER"
    warn "User ditambahkan ke grup 'dialout'."
    warn "LOGOUT lalu LOGIN ULANG agar izin serial port aktif."
else
    info "User sudah ada di grup dialout."
fi

# =============================================================
#  SETUP DATABASE
# =============================================================
step "Setup database MySQL/MariaDB"

# Cek MariaDB / MySQL jalan
if ! command -v mysql &>/dev/null; then
    warn "MySQL/MariaDB tidak ditemukan. Install dulu:"
    warn "  sudo apt install mariadb-server"
    warn "Lanjut tanpa setup database."
else
    ask "Setup database sekarang? [y/N]"
    read -r DO_DB
    if [[ "$DO_DB" =~ ^[Yy]$ ]]; then
        ask "MySQL root password (kosongkan jika pakai auth_socket): "
        read -rs MYSQL_ROOT_PASS
        echo

        ask "Nama database [stm32_monitor]: "
        read -r DB_NAME; DB_NAME=${DB_NAME:-stm32_monitor}

        ask "Nama user database [admin-lab]: "
        read -r DB_USER; DB_USER=${DB_USER:-admin-lab}

        ask "Password user database: "
        read -rs DB_PASS; echo

        # Buat SQL
        SQL=$(cat << SQLEOF
CREATE DATABASE IF NOT EXISTS \`${DB_NAME}\`
  CHARACTER SET utf8mb4
  COLLATE utf8mb4_unicode_ci;

USE \`${DB_NAME}\`;

CREATE TABLE IF NOT EXISTS calibration (
  id         INT       NOT NULL AUTO_INCREMENT,
  updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  s1_dry     INT       NOT NULL DEFAULT 3200,
  s1_wet     INT       NOT NULL DEFAULT 800,
  s2_dry     INT       NOT NULL DEFAULT 3200,
  s2_wet     INT       NOT NULL DEFAULT 800,
  PRIMARY KEY (id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

INSERT INTO calibration (s1_dry,s1_wet,s2_dry,s2_wet)
SELECT 3200,800,3200,800 WHERE NOT EXISTS (SELECT 1 FROM calibration);

CREATE TABLE IF NOT EXISTS sensor_log (
  id             INT         NOT NULL AUTO_INCREMENT,
  recorded_at    TIMESTAMP   NOT NULL DEFAULT CURRENT_TIMESTAMP,
  tanggal        VARCHAR(12) NOT NULL,
  waktu          VARCHAR(10) NOT NULL,
  temp           FLOAT       NOT NULL DEFAULT 0,
  hum            FLOAT       NOT NULL DEFAULT 0,
  lux            FLOAT       NOT NULL DEFAULT 0,
  soil1          INT         NOT NULL DEFAULT 0,
  soil2          INT         NOT NULL DEFAULT 0,
  relay1         TINYINT(1)  NOT NULL DEFAULT 0,
  relay2         TINYINT(1)  NOT NULL DEFAULT 0,
  calibration_id INT         NOT NULL DEFAULT 1,
  PRIMARY KEY (id),
  INDEX idx_recorded_at (recorded_at),
  FOREIGN KEY (calibration_id)
    REFERENCES calibration(id)
    ON UPDATE CASCADE ON DELETE RESTRICT
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE USER IF NOT EXISTS '${DB_USER}'@'localhost' IDENTIFIED BY '${DB_PASS}';
GRANT ALL PRIVILEGES ON \`${DB_NAME}\`.* TO '${DB_USER}'@'localhost';
FLUSH PRIVILEGES;
SQLEOF
)
        if [ -z "$MYSQL_ROOT_PASS" ]; then
            echo "$SQL" | $SUDO mysql -u root \
            && info "Database berhasil dibuat." \
            || warn "Gagal buat database. Buat manual nanti."
        else
            echo "$SQL" | mysql -u root -p"$MYSQL_ROOT_PASS" \
            && info "Database berhasil dibuat." \
            || warn "Gagal buat database. Buat manual nanti."
        fi
    fi
fi

# =============================================================
#  KONFIGURASI AWAL
# =============================================================
step "Konfigurasi aplikasi"

CFG_DIR="$HOME/.config/stm32-monitor"
CFG_FILE="$CFG_DIR/config.json"
mkdir -p "$CFG_DIR"

ask "Serial port [/dev/ttyACM0]: "
read -r SPORT; SPORT=${SPORT:-/dev/ttyACM0}

ask "Baud rate [115200]: "
read -r BAUD; BAUD=${BAUD:-115200}

ask "DB host [localhost]: "
read -r DBHOST; DBHOST=${DBHOST:-localhost}

ask "DB user [admin-lab]: "
read -r DBUSER; DBUSER=${DBUSER:-admin-lab}

ask "DB password: "
read -rs DBPASS; echo

ask "DB name [stm32_monitor]: "
read -r DBNAME; DBNAME=${DBNAME:-stm32_monitor}

ask "Log file [/var/log/stm32-monitor.log]: "
read -r LOGFILE; LOGFILE=${LOGFILE:-/var/log/stm32-monitor.log}

# Buat log file dengan izin yang benar
$SUDO touch "$LOGFILE" 2>/dev/null && $SUDO chmod 666 "$LOGFILE" 2>/dev/null || \
    LOGFILE="$HOME/.local/log/stm32-monitor.log" && mkdir -p "$(dirname $LOGFILE)"

# Tulis config.json
cat > "$CFG_FILE" << CFGEOF
{
  "serial_port": "$SPORT",
  "baud_rate": $BAUD,
  "db_host": "$DBHOST",
  "db_user": "$DBUSER",
  "db_pass": "$DBPASS",
  "db_name": "$DBNAME",
  "db_port": 3306,
  "verbose": false,
  "log_file": "$LOGFILE"
}
CFGEOF

info "Config disimpan ke: $CFG_FILE"

# =============================================================
#  SYSTEMD SERVICE (OPSIONAL)
# =============================================================
step "Systemd service (opsional)"
ask "Pasang sebagai service (autostart saat boot)? [y/N]: "
read -r DO_SVC

if [[ "$DO_SVC" =~ ^[Yy]$ ]]; then
    SVC_FILE="/etc/systemd/system/stm32-monitor.service"
    
    # Buat system config dir & file
    $SUDO mkdir -p /etc/stm32-monitor
    
    # Copy user config ke system config untuk reference
    if [ -f "$CFG_FILE" ]; then
        $SUDO cp "$CFG_FILE" /etc/stm32-monitor/config.json
        $SUDO chmod 644 /etc/stm32-monitor/config.json
        info "System config disimpan ke /etc/stm32-monitor/config.json"
    else
        # Buat system config dari input di atas
        $SUDO tee /etc/stm32-monitor/config.json > /dev/null << CFGEOF2
{
  "serial_port": "$SPORT",
  "baud_rate": $BAUD,
  "db_host": "$DBHOST",
  "db_user": "$DBUSER",
  "db_pass": "$DBPASS",
  "db_name": "$DBNAME",
  "db_port": 3306,
  "verbose": false,
  "log_file": "$LOGFILE"
}
CFGEOF2
        $SUDO chmod 644 /etc/stm32-monitor/config.json
    fi
    
    cat > /tmp/stm32-monitor.service << SVCEOF
[Unit]
Description=STM32 Monitor - Serial to MySQL
After=network.target mariadb.service mysqld.service
Wants=mariadb.service

[Service]
Type=simple
User=$USER
ExecStart=/usr/local/bin/stm32-monitor --daemon
Restart=always
RestartSec=5
StandardOutput=journal
StandardError=journal

[Install]
WantedBy=multi-user.target
SVCEOF

    $SUDO mv /tmp/stm32-monitor.service "$SVC_FILE"
    $SUDO systemctl daemon-reload
    $SUDO systemctl enable stm32-monitor
    $SUDO systemctl start  stm32-monitor

    info "Service aktif."
    info "Cek status : sudo systemctl status stm32-monitor"
    info "Lihat log  : sudo journalctl -u stm32-monitor -f"
fi

# =============================================================
#  SELESAI
# =============================================================
echo ""
echo -e "${GRN}+----------------------------------------------+${RST}"
echo -e "${GRN}|           Instalasi selesai!                 |${RST}"
echo -e "${GRN}+----------------------------------------------+${RST}"
echo ""
echo -e "  Jalankan   : ${WHT}stm32-monitor${RST}"
echo -e "  Config     : ${WHT}$CFG_FILE${RST}"
echo -e "  Log        : ${WHT}$LOGFILE${RST}"
echo ""
if ! groups "$USER" | grep -q dialout; then
    echo -e "  ${YLW}PENTING: Logout & login ulang agar izin serial port aktif!${RST}"
    echo ""
fi
