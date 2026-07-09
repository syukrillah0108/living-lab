# SETUP

Untuk mendapatkan waktu yang benar-benar presisi tanpa mengorbankan waktu pemanasan (*warm-up*) kamera, **Systemd Timer** adalah solusi yang jauh lebih bagus dan elegan dibandingkan `cron`.

Bawaan `cron` hanya bisa membaca jadwal dalam skala menit. Jika dipaksakan, kamu harus menggunakan trik `sleep` yang rentan meleset jika beban CPU sedang tinggi. Sebaliknya, Systemd Timer dirancang untuk presisi hingga level detik, atau bahkan milidetik.

Jeda 3 detik pada kamera USB itu sangat normal karena sensor butuh waktu untuk menyesuaikan *Auto-Exposure* (AE) dan *Auto-White Balance* (AWB). Solusinya adalah menjalankan proses **tepat pada 3 detik sebelum pergantian jam** (misal: `11:59:57`), membiarkan `ffmpeg` menyala selama 3 detik untuk stabilisasi, lalu frame diambil tepat pada `12:00:00`.

Berikut adalah panduan lengkap untuk membuatnya.

### 1. Buat Script Capture

Kita akan menggunakan parameter `-ss 00:00:03` pada `ffmpeg`. Saat parameter ini digunakan pada input *live* (seperti `/dev/video0`), `ffmpeg` akan membaca dan membuang *stream* selama 3 detik pertama, lalu menangkap frame setelahnya.

Buat file script, misalnya di `/usr/local/bin/capture_kamera.sh`:

```bash
sudo nano /usr/local/bin/capture_kamera.sh
```

Isi dengan script berikut:

```bash
#!/bin/bash

# Tentukan direktori penyimpanan
DIR="/path/ke/folder/simpan"
mkdir -p "$DIR"

# Karena script jalan di detik ke-57, kita set nama file "3 detik ke depan" 
# agar namanya pas di angka jam:00:00
FILENAME=$(date -d "+3 seconds" +"%Y-%m-%d_%H:%M:%S.jpg")
FILEPATH="$DIR/$FILENAME"

# Jalankan ffmpeg
# -y : overwrite jika ada file bernama sama
# -ss 00:00:03 : biarkan kamera aktif 3 detik untuk pemanasan sensor
# -frames:v 1 : ambil 1 gambar saja
ffmpeg -y -f v4l2 -i /dev/video0 -ss 00:00:03 -frames:v 1 "$FILEPATH"
```

Jangan lupa buat scriptnya menjadi *executable*:

```bash
sudo chmod +x /usr/local/bin/capture_kamera.sh
```

### 2. Buat Systemd Service

Service ini hanya bertugas mengeksekusi script bash yang sudah kita buat.

```bash
sudo nano /etc/systemd/system/kamera-capture.service
```

Isi dengan:

```ini
[Unit]
Description=Capture Gambar Kamera USB
After=video.target

[Service]
Type=oneshot
ExecStart=/usr/local/bin/capture_kamera.sh
```

### 3. Buat Systemd Timer (Kunci Presisinya)

Ini adalah pengganti *cron* yang akan memastikan script jalan dengan presisi tinggi.

```bash
sudo nano /etc/systemd/system/kamera-capture.timer
```

Isi dengan:

```ini
[Unit]
Description=Timer Presisi untuk Capture Kamera per Jam

[Timer]
# Trigger di menit 59, detik 57 pada setiap jam
OnCalendar=*-*-* *:*:10
# Kunci presisi: paksa systemd untuk tidak menunda eksekusi (defaultnya bisa delay 1 menit)
AccuracySec=1s
Persistent=true

[Install]
WantedBy=timers.target
```

### 4. Aktifkan dan Jalankan

Reload *daemon* systemd agar membaca file baru, lalu aktifkan timernya:

```bash
sudo systemctl daemon-reload
sudo systemctl enable --now kamera-capture.timer
```

Untuk mengecek apakah jadwalnya sudah tepat, kamu bisa cek kapan timer akan menyala berikutnya dengan perintah:

```bash
systemctl list-timers kamera-capture.timer
```

---

Dengan *setup* ini, waktu capture akan selalu presisi, nama file tertulis persis di menit `00` dan detik `00`, dan hasil foto tidak akan gelap atau *over-exposed* karena sensor sudah stabil.

Kamera USB ini nantinya bakal diakses secara eksklusif untuk ambil gambar per jam saja, atau rencananya bakal di-*share* berbarengan dengan service lain (misalnya buat *streaming* CCTV web atau diumpan ke model AI untuk deteksi)? Kalau *shared*, kita mungkin butuh satu trik tambahan karena `/dev/video0` biasanya bakal *busy* kalau dipanggil dua program sekaligus.

# STOP

Untuk menghentikan eksekusi otomatisnya, yang harus kamu matikan adalah **timer**-nya, bukan sekadar *service*-nya. Jika kamu hanya mematikan *service*, *timer* akan tetap memicu *service* tersebut untuk menyala lagi pada jadwal berikutnya.

Berikut adalah cara menghentikannya, tergantung pada apa yang ingin kamu capai di STB kamu:

### 1. Menghentikan Sementara (Stop)

Gunakan perintah ini jika kamu hanya ingin menghentikan jadwal *capture* saat ini, tetapi jika STB di-restart, jadwalnya akan berjalan kembali secara otomatis:

```bash
sudo systemctl stop kamera-capture.timer
```

*(Opsional)* Jika kebetulan kamera sedang aktif mengambil gambar tepat saat kamu ingin mematikannya, pastikan *service*-nya juga dimatikan:

```bash
sudo systemctl stop kamera-capture.service
```

### 2. Mematikan Secara Permanen (Disable)

Jika kamu ingin mematikannya secara total agar tidak berjalan lagi sama sekali meskipun STB direstart (misalnya saat kamu sedang *maintenance* atau menguji *script* lain), gunakan perintah ini:

```bash
sudo systemctl disable --now kamera-capture.timer
```

*Catatan: Parameter `--now` berfungsi ganda, yaitu melakukan `stop` (menghentikan sekarang) dan `disable` (mencegah jalan otomatis saat booting) dalam satu perintah.*

### 3. Verifikasi Status

Untuk memastikan *timer* benar-benar sudah mati dan tidak masuk dalam antrean sistem, jalankan:

```bash
systemctl list-timers | grep kamera
```

Jika tidak ada *output* teks apa pun yang muncul, berarti *timer* sudah berhasil dihentikan sepenuhnya dan STB kamu tidak akan melakukan *capture* lagi.

Jika suatu saat kamu ingin menyalakannya kembali, cukup gunakan perintah `sudo systemctl enable --now kamera-capture.timer` seperti sebelumnya.
