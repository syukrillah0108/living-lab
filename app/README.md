# STM32 Monitor v2.0

Program CLI C++ untuk membaca data sensor dari STM32 via USB Serial
dan menyimpannya ke database MySQL/MariaDB secara otomatis.

## Isi Paket

```
stm32-monitor/
├── src/
│   └── main.cpp            <- Source C++ aplikasi laptop/Armbian
├── include/                <- json.hpp diunduh otomatis saat build
├── STM32_Monitor.ino       <- Sketch Arduino untuk STM32
├── Makefile
├── install.sh              <- Install otomatis (build + DB + config + service)
├── uninstall.sh            <- Hapus dari sistem
└── README.md
```

Tambahan syncron waktu dari RTC ke Sistem Linux

```c++
            static bool timeSynced = false;
            if (!timeSynced) {
                std::string tgl = jS(j["date"]["tanggal"]); // Format dari STM32: DD/MM/YYYY
                std::string wkt = jS(j["date"]["waktu"]);   // Format dari STM32: HH:MM:SS
            
                // Pastikan format string valid agar tidak error saat substring
                if (tgl.length() == 10 && wkt.length() == 8) {
                    // Konversi DD/MM/YYYY menjadi YYYY-MM-DD
                    std::string yyyy = tgl.substr(6, 4);
                    std::string mm = tgl.substr(3, 2);
                    std::string dd = tgl.substr(0, 2);
                
                    // Buat command shell: date -s 'YYYY-MM-DD HH:MM:SS'
                    std::string cmd = "date -s '" + yyyy + "-" + mm + "-" + dd + " " + wkt + "' > /dev/null 2>&1";
                
                    // Eksekusi command di Linux
                    int res = system(cmd.c_str());
                    if (res == 0) {
                        log.info("Waktu Linux tersinkronisasi dengan RTC: " + yyyy + "-" + mm + "-" + dd + " " + wkt);
                    } else {
                        log.warn("Gagal set waktu Linux. Pastikan program punya akses root (sudo)!");
                    }
                
                    // Set flag true agar sinkronisasi hanya dilakukan 1x saat program baru jalan
                    // (agar tidak nge-spam command `date` tiap detik/menit)
                    //timeSynced = true; 
                }
            }
```

---

## Install Cepat (Armbian/Ubuntu/Debian)

```bash
chmod +x install.sh
./install.sh
```

Script ini otomatis:

1. Install dependensi (gcc, libmysqlclient, wget)
2. Download `json.hpp`
3. Build binary
4. Install ke `/usr/local/bin`
5. Tambah user ke grup `dialout`
6. Buat database & tabel MySQL
7. Buat config file di `~/.config/stm32-monitor/config.json`
8. Opsional: pasang sebagai systemd service (autostart saat boot)

---

## Upload Sketch ke STM32

Buka `STM32_Monitor.ino` di Arduino IDE, pilih board STM32, lalu Upload.

Setelah upload, test koneksi via Serial Monitor:

```json
{"ping":1}
```

Harus balas: `{"status":"pong"}`

---

## Penggunaan

```bash
# Jalankan (config otomatis dari ~/.config/stm32-monitor/config.json)
stm32-monitor

# Atau dengan argumen manual
stm32-monitor --port /dev/ttyACM0 --user admin-lab --pass lab-admin
```

---

## Perintah Interaktif

| Perintah                                              | Keterangan               |
| ----------------------------------------------------- | ------------------------ |
| `help`                                              | Tampilkan bantuan        |
| `status`                                            | Data sensor terakhir     |
| `setdate`                                           | Sync RTC ke waktu sistem |
| `setdate 2026-06-06 14:00:00`                       | Set RTC manual           |
| `cal`                                               | Lihat kalibrasi aktif    |
| `cal s1_dry=3200 s1_wet=800 s2_dry=3200 s2_wet=800` | Set kalibrasi            |
| `log`                                               | 10 data terakhir dari DB |
| `log 50`                                            | 50 data terakhir dari DB |
| `port /dev/ttyACM0`                                 | Ganti serial port        |
| `verbose`                                           | Toggle debug output      |
| `config show`                                       | Tampilkan config aktif   |
| `config save`                                       | Simpan config ke file    |
| `config set port /dev/ttyACM0`                      | Set & simpan config      |
| `config set user admin-lab`                         | Set DB user              |
| `config set pass lab-admin`                         | Set DB password          |
| `config set db stm32_monitor`                       | Set DB name              |
| `quit`                                              | Keluar                   |

---

## Config File

Lokasi: `~/.config/stm32-monitor/config.json`

```json
{
  "serial_port": "/dev/ttyACM0",
  "baud_rate": 115200,
  "db_host": "localhost",
  "db_user": "admin-lab",
  "db_pass": "lab-admin",
  "db_name": "stm32_monitor",
  "db_port": 3306,
  "verbose": false,
  "log_file": "/var/log/stm32-monitor.log"
}
```

Edit langsung atau lewat perintah `config set` di dalam program.

---

## Systemd Service

Jika dipasang sebagai service:

```bash
# Status
sudo systemctl status stm32-monitor

# Log realtime
sudo journalctl -u stm32-monitor -f

# Restart
sudo systemctl restart stm32-monitor

# Stop
sudo systemctl stop stm32-monitor
```

---

## Troubleshooting

| Masalah                            | Solusi                                                                             |
| ---------------------------------- | ---------------------------------------------------------------------------------- |
| `Permission denied /dev/ttyACM0` | `sudo usermod -aG dialout $USER` lalu re-login                                   |
| `Gagal koneksi MySQL`            | Cek user/pass/nama DB di config                                                    |
| `json.hpp not found`             | `make include/json.hpp`                                                          |
| `mysql_config not found`         | `sudo apt install default-libmysqlclient-dev`                                    |
| Tanggal STM32`01/01/2000`        | Baterai CR2032 di DS3231 habis, atau kirim`setdate`                              |
| Backup                             | mysqldump -h IP -P 3306 --skip-ssl -u user -ppwd stm32_monitor > living_lab.sql |
| DHT temp/hum`null`               | Cek kabel DHT21 ke pin PA0, tambah resistor pull-up 4.7k                           |

---

## Uninstall

```bash
./uninstall.sh
```
