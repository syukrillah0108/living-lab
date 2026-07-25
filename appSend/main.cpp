#include <iostream>
#include <fstream>
#include <string>
#include <unistd.h>
#include <sys/statvfs.h>
#include <mosquitto.h>
#include <cmath>

using namespace std;

// Fungsi untuk membaca suhu CPU (Armbian/Linux)
float getCpuTemp() {
    ifstream file("/sys/class/thermal/thermal_zone0/temp");
    float temp = 0;
    if (file.is_open()) {
        file >> temp;
        file.close();
    }
    return temp / 1000.0;
}

// Fungsi untuk membaca persentase RAM
float getRamUsage() {
    ifstream file("/proc/meminfo");
    string key;
    long total = 0, available = 0;
    while (file >> key) {
        if (key == "MemTotal:") file >> total;
        else if (key == "MemAvailable:") file >> available;
        file.ignore(256, '\n');
    }
    if (total == 0) return 0;
    return ((float)(total - available) / total) * 100.0;
}

// Fungsi untuk membaca persentase ROM (Root Partition)
float getRomUsage() {
    struct statvfs stat;
    if (statvfs("/", &stat) != 0) return 0;
    unsigned long total = stat.f_blocks * stat.f_frsize;
    unsigned long free = stat.f_bfree * stat.f_frsize;
    return ((float)(total - free) / total) * 100.0;
}

// Fungsi dummy untuk CPU (Bisa dikembangkan dengan baca /proc/stat 2 kali)
float getCpuUsage() {
    // Implementasi sederhana, asumsikan load average 1 menit
    ifstream file("/proc/loadavg");
    float load = 0;
    if (file.is_open()) {
        file >> load;
        file.close();
    }
    return load * 25.0; // Angka estimasi kasar
}

void publish_data(struct mosquitto *mosq, const char* topic, float value) {
    // Bulatkan nilai float ke integer terdekat (contoh: 17.25 -> 17)
    int rounded_value = std::round(value); 
    
    // Ubah ke string, hasil pastinya tidak akan ada koma
    string payload = to_string(rounded_value);
    
    mosquitto_publish(mosq, NULL, topic, payload.length(), payload.c_str(), 0, false);
}

int main(int argc, char *argv[]) {
    if (argc < 4) {
        cout << "Usage: ./stb_sender <mqtt-host> <mqtt-user> <mqtt-pass>\n";
        return 1;
    }

    const char* host = argv[1];
    const char* user = argv[2];
    const char* pass = argv[3];

    mosquitto_lib_init();
    struct mosquitto *mosq = mosquitto_new("stb_sender", true, NULL);
    mosquitto_username_pw_set(mosq, user, pass);

    if (mosquitto_connect(mosq, host, 1883, 60) != MOSQ_ERR_SUCCESS) {
        cerr << "Gagal konek ke MQTT broker.\n";
        return 1;
    }

    mosquitto_loop_start(mosq);

    while (true) {
        publish_data(mosq, "stb/monitor/temp", getCpuTemp());
        publish_data(mosq, "stb/monitor/ram", getRamUsage());
        publish_data(mosq, "stb/monitor/rom", getRomUsage());
        publish_data(mosq, "stb/monitor/cpu", getCpuUsage());
        
        sleep(2); // Kirim setiap 2 detik
    }

    mosquitto_loop_stop(mosq, true);
    mosquitto_destroy(mosq);
    mosquitto_lib_cleanup();
    return 0;
}

// g++ main.cpp -o stb_sender -lmosquitto
//./stb_sender localhost user1 1234