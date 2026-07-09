// =============================================================
//  STM32 MONITOR - Serial -> MySQL Logger
//  Build: g++ -std=c++17 -O2 -Iinclude -o stm32-monitor src/main.cpp $(mysql_config --cflags --libs) -lpthread -lrt
// =============================================================

#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <cstring>
#include <csignal>
#include <ctime>
#include <chrono>
#include <thread>
#include <atomic>
#include <mutex>
#include <iomanip>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>

#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <mysql/mysql.h>
#include "../include/json.hpp"

// Check if stdin is a TTY (interactive terminal)
static bool isInteractive() {
    return isatty(STDIN_FILENO);
}

using json = nlohmann::json;

// =============================================================
//  KONFIGURASI
// =============================================================

struct Config {
    std::string serial_port = "/dev/ttyACM0";
    int         baud_rate   = 115200;
    std::string db_host     = "localhost";
    std::string db_user     = "root";
    std::string db_pass     = "password";
    std::string db_name     = "stm32_monitor";
    int         db_port     = 3306;
    bool        verbose     = false;
    bool        daemon_mode = false;
    std::string log_file    = "/var/log/stm32-monitor.log";
    std::string config_file = "";
};

// =============================================================
//  CONFIG FILE LOAD/SAVE
// =============================================================

std::string getDefaultConfigPath() {
    const char* home = getenv("HOME");
    if (home) return std::string(home) + "/.config/stm32-monitor/config.json";
    return "/etc/stm32-monitor/config.json";
}

// Fallback untuk system-wide config (e.g., saat jalan sebagai service)
std::string getSystemConfigPath() {
    return "/etc/stm32-monitor/config.json";
}

bool loadConfig(Config& cfg, const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) return false;
    std::string content((std::istreambuf_iterator<char>(f)),
                         std::istreambuf_iterator<char>());
    f.close();
    try {
        json j = json::parse(content);
        if (j.contains("serial_port")) cfg.serial_port = j["serial_port"].get<std::string>();
        if (j.contains("baud_rate"))   cfg.baud_rate   = j["baud_rate"].get<int>();
        if (j.contains("db_host"))     cfg.db_host     = j["db_host"].get<std::string>();
        if (j.contains("db_user"))     cfg.db_user     = j["db_user"].get<std::string>();
        if (j.contains("db_pass"))     cfg.db_pass     = j["db_pass"].get<std::string>();
        if (j.contains("db_name"))     cfg.db_name     = j["db_name"].get<std::string>();
        if (j.contains("db_port"))     cfg.db_port     = j["db_port"].get<int>();
        if (j.contains("verbose"))     cfg.verbose     = j["verbose"].get<bool>();
        if (j.contains("log_file"))    cfg.log_file    = j["log_file"].get<std::string>();
        return true;
    } catch (...) {
        return false;
    }
}

bool saveConfig(const Config& cfg, const std::string& path) {
    std::string dir = path.substr(0, path.rfind('/'));
    std::string cmd = "mkdir -p \"" + dir + "\"";
    if (::system(cmd.c_str()) != 0) {}
    json j;
    j["serial_port"] = cfg.serial_port;
    j["baud_rate"]   = cfg.baud_rate;
    j["db_host"]     = cfg.db_host;
    j["db_user"]     = cfg.db_user;
    j["db_pass"]     = cfg.db_pass;
    j["db_name"]     = cfg.db_name;
    j["db_port"]     = cfg.db_port;
    j["verbose"]     = cfg.verbose;
    j["log_file"]    = cfg.log_file;
    std::ofstream f(path);
    if (!f.is_open()) return false;
    f << j.dump(2);
    f.close();
    return true;
}

static std::string resolveAbsolutePath(const std::string& path) {
    char* resolved = realpath(path.c_str(), nullptr);
    if (!resolved) return path;
    std::string result(resolved);
    free(resolved);
    return result;
}

// =============================================================
//  WARNA TERMINAL
// =============================================================

namespace C {
    const char* RST  = "\033[0m";
    const char* DIM  = "\033[2m";
    const char* RED  = "\033[1;31m";
    const char* GRN  = "\033[1;32m";
    const char* YLW  = "\033[1;33m";
    const char* CYN  = "\033[1;36m";
    const char* WHT  = "\033[1;37m";
}

// =============================================================
//  LOGGER
// =============================================================

class Logger {
public:
    Logger(const std::string& path, bool verbose) : verbose_(verbose) {
        file_.open(path, std::ios::app);
    }
    void info (const std::string& m) { print("INFO ", C::GRN, m); }
    void warn (const std::string& m) { print("WARN ", C::YLW, m); }
    void error(const std::string& m) { print("ERROR", C::RED, m); }
    void debug(const std::string& m) { if (verbose_) print("DEBUG", C::DIM, m); }

private:
    std::ofstream file_;
    bool verbose_;

    std::string ts() {
        auto now = std::chrono::system_clock::now();
        std::time_t t = std::chrono::system_clock::to_time_t(now);
        char buf[20];
        std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", std::localtime(&t));
        return buf;
    }

    void print(const char* tag, const char* col, const std::string& msg) {
        std::string t = ts();
        std::cout << C::DIM << t << C::RST
                  << " " << col << "[" << tag << "]" << C::RST
                  << " " << msg << "\n";
        if (file_.is_open())
            file_ << t << " [" << tag << "] " << msg << "\n";
    }
};

// =============================================================
//  SERIAL PORT
// =============================================================

class SerialPort {
public:
    SerialPort() : fd_(-1) {}
    ~SerialPort() { close(); }

    bool open(const std::string& port, int baud) {
        fd_ = ::open(port.c_str(), O_RDWR | O_NOCTTY | O_SYNC);
        if (fd_ < 0) return false;
        struct termios tty{};
        tcgetattr(fd_, &tty);
        speed_t spd = toBaud(baud);
        cfsetispeed(&tty, spd);
        cfsetospeed(&tty, spd);
        tty.c_cflag = (tty.c_cflag & ~CSIZE) | CS8;
        tty.c_iflag &= ~IGNBRK;
        tty.c_lflag  = 0;
        tty.c_oflag  = 0;
        tty.c_cc[VMIN]  = 0;
        tty.c_cc[VTIME] = 10;
        tty.c_iflag &= ~(IXON | IXOFF | IXANY);
        tty.c_cflag |=  (CLOCAL | CREAD);
        tty.c_cflag &= ~(PARENB | PARODD | CSTOPB | CRTSCTS);
        return tcsetattr(fd_, TCSANOW, &tty) == 0;
    }

    void close() { if (fd_ >= 0) { ::close(fd_); fd_ = -1; } }
    bool isOpen() const { return fd_ >= 0; }

    std::string readLine() {
        std::string line;
        char c;
        while (::read(fd_, &c, 1) > 0) {
            if (c == '\n') break;
            if (c != '\r') line += c;
        }
        return line;
    }

    bool write(const std::string& data) {
        std::string out = data + "\n";
        return ::write(fd_, out.c_str(), out.size()) == (ssize_t)out.size();
    }

private:
    int fd_;
    speed_t toBaud(int b) {
        switch(b) {
            case 9600:   return B9600;
            case 19200:  return B19200;
            case 38400:  return B38400;
            case 57600:  return B57600;
            case 115200: return B115200;
            case 230400: return B230400;
            default:     return B115200;
        }
    }
};

// =============================================================
//  DATABASE
// =============================================================

class Database {
public:
    Database() : mysql_(nullptr), connected_(false) {}
    ~Database() { disconnect(); }

    bool connect(const Config& cfg) {
        mysql_ = mysql_init(nullptr);
        if (!mysql_) return false;
        unsigned int timeout = 5;
        mysql_options(mysql_, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
        if (!mysql_real_connect(mysql_,
                cfg.db_host.c_str(), cfg.db_user.c_str(),
                cfg.db_pass.c_str(), cfg.db_name.c_str(),
                cfg.db_port, nullptr, 0)) {
            lastErr_ = mysql_error(mysql_);
            return false;
        }
        connected_ = true;
        return true;
    }

    void disconnect() {
        if (mysql_) { mysql_close(mysql_); mysql_ = nullptr; connected_ = false; }
    }

    bool isConnected() const { return connected_; }
    std::string lastError() const { return lastErr_; }

    bool insertSensorLog(const json& j) {
        if (!connected_) return false;
        int cal_id = getLatestCalId();

        auto jF = [](const json& v, float d=0.0f)  { return (v.is_null()||!v.is_number()) ? d : v.get<float>(); };
        auto jI = [](const json& v, int d=0)        { return (v.is_null()||!v.is_number()) ? d : v.get<int>(); };
        auto jB = [](const json& v, bool d=false) -> bool {
            if (v.is_null()) return d;
            if (v.is_boolean()) return v.get<bool>();
            if (v.is_number()) return v.get<int>() != 0;
            return d;
        };
        auto jS = [](const json& v, const char* d="") -> std::string {
            return (v.is_null()||!v.is_string()) ? d : v.get<std::string>();
        };
        auto san = [](std::string s) {
            std::string o;
            for (char c : s) if (c!='\'' && c!='"' && c!='\\') o+=c;
            return o;
        };

        char q[1024];
        snprintf(q, sizeof(q),
            "INSERT INTO sensor_log "
            "(tanggal,waktu,temp,hum,lux,soil1,soil2,relay1,relay2,calibration_id) "
            "VALUES('%s','%s',%.2f,%.2f,%.2f,%d,%d,%d,%d,%d)",
            san(jS(j["date"]["tanggal"])).c_str(),
            san(jS(j["date"]["waktu"])).c_str(),
            jF(j["dht"]["temp"]),
            jF(j["dht"]["hum"]),
            jF(j["light"]["lux"]),
            jI(j["soil"]["soil1"]),
            jI(j["soil"]["soil2"]),
            jB(j["relay"]["relay1"]) ? 1 : 0,
            jB(j["relay"]["relay2"]) ? 1 : 0,
            cal_id
        );
        return exec(q);
    }

    bool upsertCalibration(int s1d, int s1w, int s2d, int s2w) {
        if (!connected_) return false;
        char q[256];
        snprintf(q, sizeof(q),
            "INSERT INTO calibration (s1_dry,s1_wet,s2_dry,s2_wet) VALUES(%d,%d,%d,%d)",
            s1d, s1w, s2d, s2w);
        return exec(q);
    }

    bool initDatabase() {
        if (!connected_) return false;
        
        // Create sensor_log table
        const char* tbl_sensor = 
            "CREATE TABLE IF NOT EXISTS sensor_log ("
            "  id INT AUTO_INCREMENT PRIMARY KEY,"
            "  recorded_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,"
            "  tanggal VARCHAR(20),"
            "  waktu VARCHAR(20),"
            "  temp FLOAT DEFAULT 0,"
            "  hum FLOAT DEFAULT 0,"
            "  lux FLOAT DEFAULT 0,"
            "  soil1 INT DEFAULT 0,"
            "  soil2 INT DEFAULT 0,"
            "  relay1 TINYINT DEFAULT 0,"
            "  relay2 TINYINT DEFAULT 0,"
            "  calibration_id INT DEFAULT 1,"
            "  INDEX idx_timestamp (recorded_at),"
            "  INDEX idx_cal (calibration_id)"
            ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4";
        
        if (mysql_query(mysql_, tbl_sensor) != 0) {
            lastErr_ = mysql_error(mysql_);
            return false;
        }

        // Create calibration table
        const char* tbl_cal = 
            "CREATE TABLE IF NOT EXISTS calibration ("
            "  id INT AUTO_INCREMENT PRIMARY KEY,"
            "  created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,"
            "  s1_dry INT DEFAULT 0,"
            "  s1_wet INT DEFAULT 1023,"
            "  s2_dry INT DEFAULT 0,"
            "  s2_wet INT DEFAULT 1023"
            ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4";
        
        if (mysql_query(mysql_, tbl_cal) != 0) {
            lastErr_ = mysql_error(mysql_);
            return false;
        }

        // Create alerts table
        const char* tbl_alert = 
            "CREATE TABLE IF NOT EXISTS alerts ("
            "  id INT AUTO_INCREMENT PRIMARY KEY,"
            "  alert_time TIMESTAMP DEFAULT CURRENT_TIMESTAMP,"
            "  alert_type VARCHAR(50),"
            "  message TEXT,"
            "  resolved TINYINT DEFAULT 0,"
            "  resolved_at TIMESTAMP NULL,"
            "  INDEX idx_resolved (resolved),"
            "  INDEX idx_type (alert_type)"
            ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4";
        
        if (mysql_query(mysql_, tbl_alert) != 0) {
            lastErr_ = mysql_error(mysql_);
            return false;
        }

        return true;
    }

    int getLatestCalId() {
        if (!connected_) return 1;
        if (mysql_query(mysql_, "SELECT id FROM calibration ORDER BY id DESC LIMIT 1") != 0) return 1;
        MYSQL_RES* res = mysql_store_result(mysql_);
        if (!res) return 1;
        MYSQL_ROW row = mysql_fetch_row(res);
        int id = row ? std::stoi(row[0]) : 1;
        mysql_free_result(res);
        return id;
    }

    std::vector<std::vector<std::string>> queryRows(const std::string& q) {
        std::vector<std::vector<std::string>> rows;
        if (!connected_) return rows;
        if (mysql_query(mysql_, q.c_str()) != 0) return rows;
        MYSQL_RES* res = mysql_store_result(mysql_);
        if (!res) return rows;
        int cols = mysql_num_fields(res);
        MYSQL_ROW row;
        while ((row = mysql_fetch_row(res))) {
            std::vector<std::string> r;
            for (int i = 0; i < cols; i++) r.push_back(row[i] ? row[i] : "NULL");
            rows.push_back(r);
        }
        mysql_free_result(res);
        return rows;
    }

private:
    MYSQL* mysql_;
    bool connected_;
    std::string lastErr_;

    bool exec(const char* q) {
        if (mysql_query(mysql_, q) != 0) { lastErr_ = mysql_error(mysql_); return false; }
        return true;
    }
};

// =============================================================
//  SERVICE / DAEMON HELPERS
// =============================================================

static std::string getHomePath() {
    const char* home = getenv("HOME");
    return home ? std::string(home) : std::string("/");
}

static std::string getServiceFilePath() {
    return getHomePath() + "/.config/systemd/user/stm32-monitor.service";
}

static bool runShellCommand(const std::string& cmd, std::string* output = nullptr) {
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe) return false;
    char buffer[256];
    std::string result;
    while (fgets(buffer, sizeof(buffer), pipe)) {
        result += buffer;
    }
    int code = pclose(pipe);
    if (output) *output = result;
    return code == 0;
}

static bool writeServiceUnit(const std::string& execPath, const std::string& cfgPath) {
    std::string dir = getHomePath() + "/.config/systemd/user";
    std::string cmd = "mkdir -p '" + dir + "'";
    if (system(cmd.c_str()) != 0) return false;

    std::ofstream f(getServiceFilePath());
    if (!f.is_open()) return false;
    f << "[Unit]\n";
    f << "Description=STM32 Monitor Service\n";
    f << "After=network.target\n";
    f << "\n";
    f << "[Service]\n";
    f << "Type=simple\n";
    f << "ExecStart=\"" << execPath << "\" --daemon --config \"" << cfgPath << "\"\n";
    f << "Restart=on-failure\n";
    f << "WorkingDirectory=\"" << getHomePath() << "\"\n";
    f << "StandardOutput=append:\"" << getHomePath() << "/.config/stm32-monitor/stm32-monitor.log\"\n";
    f << "StandardError=append:\"" << getHomePath() << "/.config/stm32-monitor/stm32-monitor.log\"\n";
    f << "\n";
    f << "[Install]\n";
    f << "WantedBy=default.target\n";
    f.close();
    return true;
}

static bool systemdAvailable() {
    std::string output;
    return runShellCommand("systemctl --user --version > /dev/null 2>&1", &output);
}

static bool systemdReload() {
    return runShellCommand("systemctl --user daemon-reload > /dev/null 2>&1");
}

static bool serviceInstall(const std::string& execPath, const std::string& cfgPath) {
    if (!writeServiceUnit(execPath, cfgPath)) return false;
    if (!systemdReload()) return false;
    return true;
}

static bool serviceRemove() {
    std::string path = getServiceFilePath();
    if (unlink(path.c_str()) != 0) return false;
    return systemdReload();
}

static bool serviceControl(const std::string& action) {
    return runShellCommand("systemctl --user " + action + " stm32-monitor.service > /dev/null 2>&1");
}

static bool serviceStatus(std::string& status) {
    return runShellCommand("systemctl --user status stm32-monitor.service 2>&1", &status);
}

static bool daemonize() {
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid > 0) exit(0);
    if (setsid() < 0) return false;
    pid = fork();
    if (pid < 0) return false;
    if (pid > 0) exit(0);
    umask(0);
    int ignore_chdir = chdir("/");
    FILE* ignore_stdin = freopen("/dev/null", "r", stdin);
    FILE* ignore_stdout = freopen("/dev/null", "w", stdout);
    FILE* ignore_stderr = freopen("/dev/null", "w", stderr);
    (void)ignore_chdir;
    (void)ignore_stdin;
    (void)ignore_stdout;
    (void)ignore_stderr;
    return true;
}

// =============================================================
//  PRINT HELPERS
// =============================================================

void printSep(int len = 50) {
    std::cout << C::DIM;
    for (int i = 0; i < len; i++) std::cout << '-';
    std::cout << C::RST << "\n";
}

void printSepD(int len = 50) {
    std::cout << C::DIM;
    for (int i = 0; i < len; i++) std::cout << '=';
    std::cout << C::RST << "\n";
}

void printBanner() {
    std::cout << C::CYN
              << "+----------------------------------------------+\n"
              << "|      STM32 MONITOR  -  Serial -> MySQL       |\n"
              << "|         Armbian CLI Edition  v2.0            |\n"
              << "+----------------------------------------------+\n"
              << C::RST << "\n";
}

void printHelp() {
    std::cout << C::WHT << "\n════════════════════════════════════════════════════════════\n"
              << "                    DAFTAR PERINTAH\n"
              << "════════════════════════════════════════════════════════════\n" << C::RST;

    std::cout << C::YLW << "\n[DEVICE STM32]\n" << C::RST;
    std::cout << C::CYN << "  device status" << C::RST
              << "                   - Tampilkan status koneksi & settings STM32\n";
    std::cout << C::CYN << "  device get" << C::RST
              << "                      - Minta settings terbaru dari STM32\n";
    std::cout << C::CYN << "  device set relay_type <0|1>" << C::RST
              << "      - 0=LOW_ACTIVE, 1=HIGH_ACTIVE\n";
    std::cout << C::CYN << "  device set loop_delay <ms>" << C::RST
              << "       - Delay loop STM32 (100-60000ms)\n";
    std::cout << C::CYN << "  device set send_interval <ms>" << C::RST
              << "    - Interval kirim data (1000-3600000ms)\n";

    std::cout << C::YLW << "\n[WAKTU & RTC]\n" << C::RST;
    std::cout << C::CYN << "  setdate" << C::RST 
              << "                      - Set RTC ke waktu sistem\n";
    std::cout << C::CYN << "  setdate YYYY-MM-DD HH:MM:SS" << C::RST 
              << "    - Set RTC manual\n";

    std::cout << C::YLW << "\n[DATA SENSOR]\n" << C::RST;
    std::cout << C::CYN << "  status" << C::RST 
              << "                        - Tampilkan data sensor terakhir\n";
    std::cout << C::CYN << "  log [N]" << C::RST 
              << "                        - Tampilkan N data terakhir (default 10)\n";
    std::cout << C::CYN << "  log clear" << C::RST 
              << "                       - Hapus semua data log dari database\n";
    std::cout << C::CYN << "  log stat" << C::RST 
              << "                        - Tampilkan statistik data sensor\n";

    std::cout << C::YLW << "\n[KALIBRASI]\n" << C::RST;
    std::cout << C::CYN << "  cal" << C::RST 
              << "                            - Tampilkan kalibrasi aktif\n";
    std::cout << C::CYN << "  cal s1_dry=N s1_wet=N s2_dry=N s2_wet=N" << C::RST 
              << " - Set kalibrasi\n";

    std::cout << C::YLW << "\n[KONFIGURASI]\n" << C::RST;
    std::cout << C::CYN << "  config show" << C::RST 
              << "                    - Tampilkan config aktif\n";
    std::cout << C::CYN << "  config save" << C::RST 
              << "                    - Simpan config ke file\n";
    std::cout << C::CYN << "  config set <key> <val>" << C::RST 
              << "           - Set & simpan config\n";
    std::cout << "    Keys: port, baud, host, user, pass, db, dbport, log\n";
    std::cout << C::CYN << "  port /dev/ttyXXX" << C::RST 
              << "                       - Ganti serial port\n";

    std::cout << C::YLW << "\n[SERVICE MANAGEMENT]\n" << C::RST;
    std::cout << C::CYN << "  service install" << C::RST 
              << "                   - Install service systemd user\n";
    std::cout << C::CYN << "  service remove" << C::RST 
              << "                    - Uninstall service\n";
    std::cout << C::CYN << "  service enable" << C::RST 
              << "                    - Enable autostart on reboot\n";
    std::cout << C::CYN << "  service disable" << C::RST 
              << "                   - Disable autostart\n";
    std::cout << C::CYN << "  service start" << C::RST 
              << "                     - Start service sekarang\n";
    std::cout << C::CYN << "  service stop" << C::RST 
              << "                      - Stop service sekarang\n";
    std::cout << C::CYN << "  service status" << C::RST 
              << "                    - Lihat status service\n";

    std::cout << C::YLW << "\n[DATABASE]\n" << C::RST;
    std::cout << C::CYN << "  db status" << C::RST 
              << "                       - Tampilkan status database\n";
    std::cout << C::CYN << "  db init" << C::RST 
              << "                          - Buat/reset tabel database\n";
    std::cout << C::CYN << "  db tables" << C::RST 
              << "                         - Tampilkan daftar tabel\n";

    std::cout << C::YLW << "\n[LAINNYA]\n" << C::RST;
    std::cout << C::CYN << "  verbose" << C::RST 
              << "                          - Toggle verbose mode\n";
    std::cout << C::CYN << "  info" << C::RST 
              << "                            - Tampilkan informasi sistem\n";
    std::cout << C::CYN << "  help" << C::RST 
              << "                            - Tampilkan bantuan ini\n";
    std::cout << C::CYN << "  quit / exit" << C::RST 
              << "                      - Keluar dari program\n";

    std::cout << C::WHT << "\n════════════════════════════════════════════════════════════\n\n" << C::RST;
}

// Helper null-safe
static float jF(const json& v, float d=0.0f)  { return (v.is_null()||!v.is_number()) ? d : v.get<float>(); }
static int   jI(const json& v, int d=0)        { return (v.is_null()||!v.is_number()) ? d : v.get<int>(); }
static bool  jB(const json& v, bool d=false)   {
    if (v.is_null()) return d;
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number()) return v.get<int>() != 0;
    return d;
}
static std::string jS(const json& v, const std::string& d="--") {
    return (v.is_null()||!v.is_string()) ? d : v.get<std::string>();
}

void printSensorData(const json& j) {
    printSep();
    std::cout << C::WHT << "  DATA SENSOR\n" << C::RST;
    printSep();
    std::cout << C::CYN << "  Tanggal  : " << C::WHT
              << jS(j["date"]["tanggal"]) << "  " << jS(j["date"]["waktu"]) << "\n";
    std::cout << C::CYN << "  Suhu     : " << C::WHT
              << std::fixed << std::setprecision(1) << jF(j["dht"]["temp"]) << " C\n";
    std::cout << C::CYN << "  Lembab   : " << C::WHT << jF(j["dht"]["hum"]) << " %\n";
    std::cout << C::CYN << "  Cahaya   : " << C::WHT << jF(j["light"]["lux"]) << " lux\n";
    std::cout << C::CYN << "  Soil 1   : " << C::WHT << jI(j["soil"]["soil1"]) << "\n";
    std::cout << C::CYN << "  Soil 2   : " << C::WHT << jI(j["soil"]["soil2"]) << "\n";
    bool r1 = jB(j["relay"]["relay1"]);
    bool r2 = jB(j["relay"]["relay2"]);
    std::cout << C::CYN << "  Relay 1  : " << (r1 ? C::GRN : C::DIM) << (r1 ? "[ON ]" : "[OFF]") << C::RST << "\n";
    std::cout << C::CYN << "  Relay 2  : " << (r2 ? C::GRN : C::DIM) << (r2 ? "[ON ]" : "[OFF]") << C::RST << "\n";
    std::cout << C::CYN << "  Cal S1   : " << C::DIM
              << "dry=" << jI(j["cal"]["s1_dry"]) << " wet=" << jI(j["cal"]["s1_wet"]) << "\n";
    std::cout << C::CYN << "  Cal S2   : " << C::DIM
              << "dry=" << jI(j["cal"]["s2_dry"]) << " wet=" << jI(j["cal"]["s2_wet"]) << C::RST << "\n";

    // Tampilkan settings STM32 jika ada di JSON
    if (j.contains("cfg")) {
        int rt = jI(j["cfg"]["relay_type"]);
        int ld = jI(j["cfg"]["loop_delay"]);
        int si = jI(j["cfg"]["send_interval"]);
        std::cout << C::CYN << "  Relay Type: " << C::WHT
                  << (rt == 1 ? "HIGH_ACTIVE" : "LOW_ACTIVE") << "\n";
        std::cout << C::CYN << "  Loop Delay: " << C::WHT << ld << " ms\n";
        std::cout << C::CYN << "  Send Intvl: " << C::WHT << si << " ms\n";
    }

    // Status koneksi
    bool lnx = jB(j["ok"]["linux"]);
    std::cout << C::CYN << "  Linux     : " << (lnx ? C::GRN : C::RED)
              << (lnx ? "[ONLINE ]" : "[OFFLINE]") << C::RST << "\n";
    printSep();
}

void printConfigShow(const Config& cfg) {
    printSep();
    std::cout << C::WHT << "  KONFIGURASI AKTIF\n" << C::RST;
    printSep();
    std::cout << C::CYN << "  File    : " << C::WHT << cfg.config_file << "\n";
    std::cout << C::CYN << "  Port    : " << C::WHT << cfg.serial_port << "\n";
    std::cout << C::CYN << "  Baud    : " << C::WHT << cfg.baud_rate   << "\n";
    std::cout << C::CYN << "  DB Host : " << C::WHT << cfg.db_host     << "\n";
    std::cout << C::CYN << "  DB User : " << C::WHT << cfg.db_user     << "\n";
    std::cout << C::CYN << "  DB Pass : " << C::WHT << std::string(cfg.db_pass.size(), '*') << "\n";
    std::cout << C::CYN << "  DB Name : " << C::WHT << cfg.db_name     << "\n";
    std::cout << C::CYN << "  DB Port : " << C::WHT << cfg.db_port     << "\n";
    std::cout << C::CYN << "  Log     : " << C::WHT << cfg.log_file    << "\n";
    std::cout << C::CYN << "  Verbose : " << C::WHT << (cfg.verbose ? "ON" : "OFF") << "\n" << C::RST;
    printSep();
}

void printSystemInfo(const Config& cfg, const Database& db) {
    printSep();
    std::cout << C::WHT << "  INFORMASI SISTEM\n" << C::RST;
    printSep();
    std::cout << C::CYN << "  Serial Port : " << C::WHT << cfg.serial_port << " @ " << cfg.baud_rate << " baud\n";
    std::cout << C::CYN << "  Database    : " << C::WHT;
    if (db.isConnected())
        std::cout << C::GRN << "TERHUBUNG" << C::RST;
    else
        std::cout << C::RED << "OFFLINE" << C::RST;
    std::cout << "\n";
    std::cout << C::CYN << "  Daemon Mode : " << C::WHT << (cfg.daemon_mode ? "ON" : "OFF") << "\n";
    std::cout << C::CYN << "  Verbose     : " << C::WHT << (cfg.verbose ? "ON" : "OFF") << "\n" << C::RST;
    printSep();
}

// =============================================================
//  GLOBAL STATE
// =============================================================

std::atomic<bool> running(true);
json              lastData;
bool              hasData = false;

// Status koneksi STM32 (ping/pong)
std::atomic<bool>                                stm32Online(false);
std::chrono::steady_clock::time_point            lastPingTime;
bool                                             pingEverReceived = false;
std::mutex                                       pingMutex;

// Settings STM32 yang diketahui (dari JSON data atau get_settings)
struct Stm32Settings {
    int      relay_type    = -1;   // -1 = belum diketahui
    uint32_t loop_delay    = 0;
    uint32_t send_interval = 0;
    bool     known         = false;
};
Stm32Settings stm32cfg;
std::mutex    stm32cfgMutex;

void sigHandler(int) {
    std::cout << "\n" << C::YLW << "[!] Menghentikan program...\n" << C::RST;
    running = false;
}

// =============================================================
//  THREAD SERIAL
// =============================================================

void serialThread(SerialPort& serial, Database& db, Logger& log, Config& cfg) {
    log.info("Serial reader thread dimulai.");

    // JSON parse warning rate-limiter
    auto lastJsonWarn = std::chrono::steady_clock::now() - std::chrono::seconds(60);
    int jsonErrBurst = 0;

    auto extractJson = [](const std::string &s) -> std::string {
        size_t p = s.find('{');
        size_t q = s.rfind('}');
        if (p == std::string::npos || q == std::string::npos || q <= p) return std::string();
        return s.substr(p, q - p + 1);
    };

    // Check if JSON payload looks reasonably valid (basic sanity)
    auto isValidPayload = [](const std::string &p) -> bool {
        if (p.empty() || p.front() != '{' || p.back() != '}') return false;
        if (p.length() > 2048) return false;
        int braces = 0, quote_count = 0, colon_count = 0;
        bool in_string = false;
        bool last_was_escape = false;
        for (size_t i = 0; i < p.length(); i++) {
            char c = p[i];
            if ((unsigned char)c < 0x20 && c != '\t') return false;
            if (c == '"' && !last_was_escape) {
                in_string = !in_string;
                quote_count++;
            }
            last_was_escape = (c == '\\' && !last_was_escape);
            if (!in_string) {
                if (c == '{') braces++;
                else if (c == '}') braces--;
                else if (c == ':') {
                    colon_count++;
                    if (i + 1 < p.length()) {
                        char next = p[i + 1];
                        if (next != '"' && next != '{' && next != '[' &&
                            !std::isdigit(next) && next != '-' &&
                            next != 't' && next != 'f' && next != 'n' &&
                            next != ' ' && next != '\t') {
                            return false;
                        }
                    }
                }
                else if (c == ':' && i > 0 && p[i-1] == ':') return false;
            }
            if (i > 0 && c == '"' && p[i-1] == '"' && !last_was_escape) {
                if (i > 1 && p[i-2] == '"') return false;
            }
        }
        if (braces != 0 || quote_count % 2 != 0 || !in_string == false) return false;
        if (colon_count == 0) return false;
        return true;
    };

    while (running) {
        if (!serial.isOpen()) {
            log.warn("Port tertutup, reconnect dalam 3 detik...");
            std::this_thread::sleep_for(std::chrono::seconds(3));
            serial.open(cfg.serial_port, cfg.baud_rate);
            continue;
        }

        // Cek timeout ping STM32 (anggap offline jika >5 detik tanpa ping)
        {
            std::lock_guard<std::mutex> lk(pingMutex);
            if (pingEverReceived) {
                auto elapsed = std::chrono::steady_clock::now() - lastPingTime;
                bool nowOnline = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count() < 5;
                stm32Online.store(nowOnline);
            }
        }

        std::string line = serial.readLine();
        if (line.empty()) continue;

        std::string payload;
        if (!line.empty() && line.front() == '{') payload = line;
        else payload = extractJson(line);

        if (payload.empty()) {
            if (line.size() >= 2 && line[0] == '>' && line[1] == '>')
                log.debug("STM32 debug: " + line);
            else
                log.debug("Non-JSON: " + line);
            continue;
        }

        if (!isValidPayload(payload)) {
            static auto lastCorruptLog = std::chrono::steady_clock::now() - std::chrono::seconds(60);
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(now - lastCorruptLog).count() >= 60) {
                std::ofstream corrupt_log("/tmp/stm32-monitor-corrupt.log", std::ios::app);
                if (corrupt_log) {
                    char ts[32];
                    time_t t = time(nullptr);
                    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", localtime(&t));
                    std::string p_short = payload.size() > 200 ? payload.substr(0, 200) + "..." : payload;
                    corrupt_log << "[" << ts << "] corrupt: " << p_short << "\n";
                }
                log.warn("Corrupt payload detected. See /tmp/stm32-monitor-corrupt.log");
                lastCorruptLog = now;
            } else {
                log.debug("Skipping corrupt payload (sanity check failed)");
            }
            continue;
        }

        try {
            json j = json::parse(payload);
            jsonErrBurst = 0;

            // ── Ping dari STM32 → balas pong, tandai online ──
            if (j.contains("ping")) {
                // Balas pong agar STM32 tahu Linux online
                serial.write("{\"pong\":1}");
                // Tandai STM32 online
                {
                    std::lock_guard<std::mutex> lk(pingMutex);
                    lastPingTime     = std::chrono::steady_clock::now();
                    pingEverReceived = true;
                    stm32Online      = true;
                }
                log.debug("Ping dari STM32, pong dikirim.");
                continue;
            }

            // ── Status/error/warn/debug dari STM32 ──────────
            if (j.contains("status") || j.contains("error") || j.contains("warn") || j.contains("debug")) {
                log.info("STM32: " + j.dump());
                continue;
            }

            // ── Settings dari STM32 (dari get_settings) ─────
            if (j.contains("settings")) {
                std::lock_guard<std::mutex> lk(stm32cfgMutex);
                auto& s = j["settings"];
                if (s.contains("relay_type"))    stm32cfg.relay_type    = s["relay_type"].get<int>();
                if (s.contains("loop_delay"))     stm32cfg.loop_delay    = s["loop_delay"].get<uint32_t>();
                if (s.contains("send_interval"))  stm32cfg.send_interval = s["send_interval"].get<uint32_t>();
                stm32cfg.known = true;
                log.info("Settings STM32 diterima: " + j.dump());
                continue;
            }

            // ── Data sensor lengkap ──────────────────────────
            if (!j.contains("date") || !j.contains("dht") || !j.contains("soil")) {
                log.warn("JSON tidak lengkap: " + payload);
                continue;
            }

            lastData = j;
            hasData  = true;

            // Update stm32cfg dari field cfg dalam data
            if (j.contains("cfg")) {
                std::lock_guard<std::mutex> lk(stm32cfgMutex);
                auto& c = j["cfg"];
                if (c.contains("relay_type"))    stm32cfg.relay_type    = c["relay_type"].get<int>();
                if (c.contains("loop_delay"))     stm32cfg.loop_delay    = c["loop_delay"].get<uint32_t>();
                if (c.contains("send_interval"))  stm32cfg.send_interval = c["send_interval"].get<uint32_t>();
                stm32cfg.known = true;
            }

            log.debug("Data: " + payload);
            if (db.isConnected()) {
                if (!db.insertSensorLog(j))
                    log.error("Gagal insert DB: " + db.lastError());
                else
                    log.debug("Data tersimpan ke DB.");
            }
        } catch (const json::exception& e) {
            static int suppressedCount = 0;
            ++suppressedCount;
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(now - lastJsonWarn).count() >= 30) {
                std::string p = payload.size() > 200 ? payload.substr(0,200) + "..." : payload;
                if (suppressedCount <= 3) {
                    log.warn(std::string("JSON error: ") + e.what() + " payload: " + p);
                } else {
                    log.warn(std::string("JSON parse errors: ") + std::to_string(suppressedCount) + " in last 30s. example: " + p);
                }
                lastJsonWarn = now;
                suppressedCount = 0;
            } else {
                if (cfg.verbose)
                    log.warn(std::string("JSON error: ") + e.what());
                else
                    log.debug(std::string("JSON parse failed: ") + e.what());
            }
        }
    }

    // Tandai offline saat thread berhenti
    stm32Online = false;
    log.info("Serial reader thread berhenti.");
}

// =============================================================
//  MAIN
// =============================================================

int main(int argc, char* argv[]) {
    signal(SIGINT,  sigHandler);
    signal(SIGTERM, sigHandler);

    // 1. Default config
    Config cfg;
    std::string cfgPath = getDefaultConfigPath();

    // 2. Cek --config dari CLI dulu
    for (int i = 1; i < argc; i++) {
        if (std::string(argv[i]) == "--config" && i+1 < argc) cfgPath = argv[++i];
    }
    cfg.config_file = cfgPath;

    // 3. Load dari file (coba user config dulu, lalu system config)
    bool cfgLoaded = loadConfig(cfg, cfgPath);
    if (!cfgLoaded && cfgPath == getDefaultConfigPath()) {
        cfgLoaded = loadConfig(cfg, getSystemConfigPath());
        if (cfgLoaded) cfg.config_file = getSystemConfigPath();
    }

    // 4. Override dengan CLI args
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--port"    && i+1 < argc) cfg.serial_port = argv[++i];
        if (a == "--baud"    && i+1 < argc) cfg.baud_rate   = std::stoi(argv[++i]);
        if (a == "--host"    && i+1 < argc) cfg.db_host     = argv[++i];
        if (a == "--user"    && i+1 < argc) cfg.db_user     = argv[++i];
        if (a == "--pass"    && i+1 < argc) cfg.db_pass     = argv[++i];
        if (a == "--db"      && i+1 < argc) cfg.db_name     = argv[++i];
        if (a == "--log"     && i+1 < argc) cfg.log_file    = argv[++i];
        if (a == "--daemon"              ) cfg.daemon_mode = true;
        if (a == "--verbose"              ) cfg.verbose     = true;
        if (a == "--help") {
            std::cout << "Usage: stm32-monitor [opsi]\n"
                      << "  --config /path/config.json\n"
                      << "  --port   /dev/ttyACM0\n"
                      << "  --baud   115200\n"
                      << "  --host   localhost\n"
                      << "  --user   root\n"
                      << "  --pass   password\n"
                      << "  --db     stm32_monitor\n"
                      << "  --log    /var/log/stm32-monitor.log\n"
                      << "  --verbose\n";
            return 0;
        }
    }

    printBanner();

    Logger log(cfg.log_file, cfg.verbose);
    log.info("Memulai STM32 Monitor...");

    if (cfgLoaded)
        log.info("Config dimuat dari: " + cfgPath);
    else
        log.warn("Config file tidak ditemukan, pakai default. Ketik 'config save' untuk menyimpan.");

    // Koneksi DB
    Database db;
    log.info("Menghubungkan ke MySQL " + cfg.db_host + "/" + cfg.db_name + "...");
    if (!db.connect(cfg)) {
        log.error("Gagal koneksi MySQL: " + db.lastError());
        log.warn("Program berjalan tanpa database.");
    } else {
        log.info("MySQL terhubung.");
        if (db.initDatabase())
            log.info("Database tables sudah siap.");
        else
            log.error("Gagal initialize database: " + db.lastError());
    }

    // Prepare executable path
    std::string execPath = resolveAbsolutePath(argv[0]);

    if (cfg.daemon_mode) {
        if (!daemonize()) {
            log.error("Daemonize gagal.");
            return 1;
        } else {
            log.info("Menjalankan sebagai daemon.");
        }
    }

    // Buka serial
    SerialPort serial;
    log.info("Membuka " + cfg.serial_port + " @ " + std::to_string(cfg.baud_rate) + " baud...");
    if (!serial.open(cfg.serial_port, cfg.baud_rate)) {
        log.error("Gagal membuka " + cfg.serial_port + ": " + strerror(errno));
        log.warn("Cek: sudo usermod -aG dialout $USER  lalu re-login");
        return 1;
    }
    log.info("Serial port terbuka.");

    std::thread reader(serialThread, std::ref(serial), std::ref(db),
                       std::ref(log), std::ref(cfg));

    if (!cfg.daemon_mode && isInteractive()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        printHelp();
    }

    // ==========================================================
    //  LOOP INTERAKTIF (only if interactive terminal)
    // ==========================================================
    if (!cfg.daemon_mode && isInteractive()) {
        while (running) {
            std::cout << C::WHT << "stm32> " << C::RST;
            std::cout.flush();
            std::string line;
            if (!std::getline(std::cin, line)) { running = false; break; }
            if (line.empty()) continue;

            std::istringstream iss(line);
            std::string cmd;
            iss >> cmd;

            // ── quit ────────────────────────────────────────────
            if (cmd == "quit" || cmd == "exit" || cmd == "q") {
                running = false;
        }

        // ── help ────────────────────────────────────────────
        else if (cmd == "help" || cmd == "h") {
            printHelp();
        }

        // ── status ──────────────────────────────────────────
        else if (cmd == "status") {
            if (!hasData) log.warn("Belum ada data dari STM32.");
            else printSensorData(lastData);
        }

        // ── verbose ─────────────────────────────────────────
        else if (cmd == "verbose") {
            cfg.verbose = !cfg.verbose;
            log.info(std::string("Verbose: ") + (cfg.verbose ? "ON" : "OFF"));
        }

        // ── port ────────────────────────────────────────────
        else if (cmd == "port") {
            std::string p; iss >> p;
            if (p.empty()) { log.warn("Usage: port /dev/ttyXXX"); }
            else {
                serial.close();
                cfg.serial_port = p;
                if (!serial.open(cfg.serial_port, cfg.baud_rate))
                    log.error("Gagal membuka " + p);
                else
                    log.info("Port diganti ke " + p);
            }
        }

        // ── setdate ─────────────────────────────────────────
        else if (cmd == "setdate") {
            std::string ds, ts2;
            iss >> ds >> ts2;
            int y, mo, d, h, mi, s;
            if (ds.empty()) {
                std::time_t now = std::time(nullptr);
                std::tm* t = std::localtime(&now);
                y=t->tm_year+1900; mo=t->tm_mon+1; d=t->tm_mday;
                h=t->tm_hour; mi=t->tm_min; s=t->tm_sec;
            } else if (!ts2.empty()) {
                if (sscanf(ds.c_str(),  "%d-%d-%d", &y, &mo, &d)  != 3 ||
                    sscanf(ts2.c_str(), "%d:%d:%d", &h, &mi, &s)  != 3) {
                    log.warn("Format: setdate YYYY-MM-DD HH:MM:SS");
                    continue;
                }
            } else {
                log.warn("Usage: setdate [YYYY-MM-DD HH:MM:SS]");
                continue;
            }
            char buf[128];
            snprintf(buf, sizeof(buf),
                "{\"setdate\":{\"y\":%d,\"m\":%d,\"d\":%d,\"h\":%d,\"i\":%d,\"s\":%d}}",
                y, mo, d, h, mi, s);
            log.info(std::string("Mengirim: ") + buf);
            serial.write(std::string(buf));
        }

        // ── cal ─────────────────────────────────────────────
        else if (cmd == "cal") {
            std::string tok;
            int s1d=-1, s1w=-1, s2d=-1, s2w=-1;
            while (iss >> tok) {
                if      (tok.substr(0,7) == "s1_dry=") s1d = std::stoi(tok.substr(7));
                else if (tok.substr(0,7) == "s1_wet=") s1w = std::stoi(tok.substr(7));
                else if (tok.substr(0,7) == "s2_dry=") s2d = std::stoi(tok.substr(7));
                else if (tok.substr(0,7) == "s2_wet=") s2w = std::stoi(tok.substr(7));
            }
            if (s1d<0 && s1w<0 && s2d<0 && s2w<0) {
                if (!hasData) log.warn("Belum ada data dari STM32.");
                else {
                    std::cout << C::WHT << "\n  Kalibrasi Aktif:\n" << C::RST;
                    std::cout << "  S1 dry=" << jI(lastData["cal"]["s1_dry"])
                              << "  wet="    << jI(lastData["cal"]["s1_wet"]) << "\n";
                    std::cout << "  S2 dry=" << jI(lastData["cal"]["s2_dry"])
                              << "  wet="    << jI(lastData["cal"]["s2_wet"]) << "\n\n";
                }
            } else {
                std::string jcal = "{\"cal\":{";
                bool first = true;
                auto add = [&](const char* k, int v) {
                    if (v >= 0) {
                        if (!first) jcal += ",";
                        jcal += "\""; jcal += k; jcal += "\":"; jcal += std::to_string(v);
                        first = false;
                    }
                };
                add("s1_dry",s1d); add("s1_wet",s1w);
                add("s2_dry",s2d); add("s2_wet",s2w);
                jcal += "}}";
                log.info("Mengirim kalibrasi: " + jcal);
                serial.write(jcal);
                if (s1d>=0 && s1w>=0 && s2d>=0 && s2w>=0 && db.isConnected()) {
                    if (db.upsertCalibration(s1d, s1w, s2d, s2w))
                        log.info("Kalibrasi disimpan ke DB.");
                    else
                        log.error("Gagal simpan kalibrasi: " + db.lastError());
                }
            }
        }

        // ── config ──────────────────────────────────────────
        else if (cmd == "config") {
            std::string sub; iss >> sub;

            if (sub.empty() || sub == "show") {
                printConfigShow(cfg);

            } else if (sub == "save") {
                if (saveConfig(cfg, cfg.config_file))
                    log.info("Config disimpan ke: " + cfg.config_file);
                else
                    log.error("Gagal simpan config ke: " + cfg.config_file);

            } else if (sub == "set") {
                std::string key, val;
                iss >> key >> val;
                if (key.empty() || val.empty()) {
                    log.warn("Usage: config set <key> <value>");
                    log.warn("Keys: port baud host user pass db dbport log");
                } else {
                    bool ok = true;
                    if      (key == "port")   cfg.serial_port = val;
                    else if (key == "baud")   cfg.baud_rate   = std::stoi(val);
                    else if (key == "host")   cfg.db_host     = val;
                    else if (key == "user")   cfg.db_user     = val;
                    else if (key == "pass")   cfg.db_pass     = val;
                    else if (key == "db")     cfg.db_name     = val;
                    else if (key == "dbport") cfg.db_port     = std::stoi(val);
                    else if (key == "log")    cfg.log_file    = val;
                    else { log.warn("Key tidak dikenal: " + key); ok = false; }
                    if (ok) {
                        if (saveConfig(cfg, cfg.config_file))
                            log.info("'" + key + "' = '" + val + "' disimpan.");
                        else
                            log.error("Gagal simpan config.");
                    }
                }

            } else {
                log.warn("Usage: config [show|save|set <key> <value>]");
            }
        }

        // ── service ─────────────────────────────────────────
        else if (cmd == "service") {
            std::string sub; iss >> sub;
            
            if (sub.empty() || sub == "status") {
                std::string status;
                if (!systemdAvailable()) {
                    log.error("systemd user tidak tersedia.");
                } else if (serviceStatus(status)) {
                    std::cout << status << "\n";
                } else {
                    log.error("Gagal membaca status service.");
                }
            } else if (sub == "install" || sub == "add") {
                if (!systemdAvailable()) {
                    log.error("systemd user tidak tersedia.");
                } else if (serviceInstall(execPath, cfg.config_file)) {
                    log.info("Service terinstall: stm32-monitor.service");
                } else {
                    log.error("Gagal install service.");
                }
            } else if (sub == "remove" || sub == "del" || sub == "delete") {
                if (!systemdAvailable()) {
                    log.error("systemd user tidak tersedia.");
                } else if (serviceRemove()) {
                    log.info("Service dihapus.");
                } else {
                    log.error("Gagal menghapus service.");
                }
            } else if (sub == "enable") {
                if (!systemdAvailable()) {
                    log.error("systemd user tidak tersedia.");
                } else if (serviceControl("enable")) {
                    log.info("Service di-enable.");
                } else {
                    log.error("Gagal enable service.");
                }
            } else if (sub == "disable") {
                if (!systemdAvailable()) {
                    log.error("systemd user tidak tersedia.");
                } else if (serviceControl("disable")) {
                    log.info("Service di-disable.");
                } else {
                    log.error("Gagal disable service.");
                }
            } else if (sub == "start") {
                if (!systemdAvailable()) {
                    log.error("systemd user tidak tersedia.");
                } else if (serviceControl("start")) {
                    log.info("Service dimulai.");
                } else {
                    log.error("Gagal start service.");
                }
            } else if (sub == "stop") {
                if (!systemdAvailable()) {
                    log.error("systemd user tidak tersedia.");
                } else if (serviceControl("stop")) {
                    log.info("Service dihentikan.");
                } else {
                    log.error("Gagal stop service.");
                }
            } else {
                log.warn("Usage: service [install|remove|enable|disable|start|stop|status]");
            }
        }

        // ── db ──────────────────────────────────────────────
        else if (cmd == "db") {
            std::string sub; iss >> sub;
            
            if (sub.empty() || sub == "status") {
                std::cout << C::WHT << "\n  Status Database:\n" << C::RST;
                std::cout << "    Koneksi: ";
                if (db.isConnected())
                    std::cout << C::GRN << "TERHUBUNG" << C::RST;
                else
                    std::cout << C::RED << "OFFLINE" << C::RST;
                std::cout << "\n";
                if (db.isConnected()) {
                    std::cout << "    Host: " << cfg.db_host << ":" << cfg.db_port << "\n";
                    std::cout << "    DB: " << cfg.db_name << "\n\n";
                }
                
            } else if (sub == "init") {
                if (!db.isConnected()) {
                    log.error("Database tidak terhubung.");
                } else {
                    log.info("Menginisialisasi tabel database...");
                    if (db.initDatabase())
                        log.info("Database tables sudah siap.");
                    else
                        log.error("Gagal initialize: " + db.lastError());
                }
                
            } else if (sub == "tables") {
                if (!db.isConnected()) {
                    log.error("Database tidak terhubung.");
                } else {
                    auto rows = db.queryRows(
                        "SELECT table_name FROM information_schema.tables "
                        "WHERE table_schema = '" + cfg.db_name + "' ORDER BY table_name");
                    if (rows.empty()) {
                        log.warn("Tidak ada tabel ditemukan.");
                    } else {
                        std::cout << C::WHT << "\n  Daftar Tabel:\n" << C::RST;
                        for (const auto& row : rows)
                            std::cout << "    - " << row[0] << "\n";
                        std::cout << "\n";
                    }
                }
                
            } else {
                log.warn("Usage: db [status|init|tables]");
            }
        }

        // ── log enhancements ────────────────────────────────
        else if (cmd == "log") {
            std::string sub; iss >> sub;
            
            if (sub.empty() || (sub.length() > 0 && std::isdigit(sub[0]))) {
                // Original log command
                int n = sub.empty() ? 10 : std::stoi(sub);
                if (!db.isConnected()) { log.error("Database tidak terhubung."); }
                else {
                    char q[256];
                    snprintf(q, sizeof(q),
                        "SELECT recorded_at,temp,hum,lux,soil1,soil2,relay1,relay2 "
                        "FROM sensor_log ORDER BY id DESC LIMIT %d", n);
                    auto rows = db.queryRows(q);
                    if (rows.empty()) { log.warn("Tidak ada data di database."); }
                    else {
                        printSepD();
                        std::cout << C::WHT << std::left
                                  << std::setw(21) << "  Waktu"
                                  << std::setw(8)  << "Temp"
                                  << std::setw(7)  << "Hum"
                                  << std::setw(10) << "Lux"
                                  << std::setw(7)  << "S1"
                                  << std::setw(7)  << "S2"
                                  << std::setw(5)  << "R1"
                                  << std::setw(5)  << "R2"
                                  << C::RST << "\n";
                        printSep();
                        for (auto& r : rows) {
                            bool r1 = (r[6]=="1"), r2 = (r[7]=="1");
                            std::cout << C::DIM   << "  " << std::setw(19) << r[0] << "  " << C::RST
                                      << C::WHT   << std::setw(6)  << r[1] << "C  "
                                      << std::setw(4)  << r[2] << "%  "
                                      << std::setw(8)  << r[3] << "  "
                                      << std::setw(5)  << r[4] << "  "
                                      << std::setw(5)  << r[5] << "  "
                                      << (r1 ? C::GRN : C::DIM) << (r1 ? "ON " : "OFF") << "  "
                                      << (r2 ? C::GRN : C::DIM) << (r2 ? "ON " : "OFF")
                                      << C::RST << "\n";
                        }
                        printSepD();
                    }
                }
                
            } else if (sub == "clear") {
                if (!db.isConnected()) { log.error("Database tidak terhubung."); }
                else {
                    auto rows = db.queryRows("SELECT COUNT(*) FROM sensor_log");
                    int count = rows.empty() ? 0 : std::stoi(rows[0][0]);
                    if (count == 0) {
                        log.warn("Database sudah kosong.");
                    } else {
                        std::cout << C::YLW << "  Yakin hapus " << count << " data log? (y/n): " << C::RST;
                        std::cout.flush();
                        std::string confirm;
                        if (std::getline(std::cin, confirm) && (confirm == "y" || confirm == "Y")) {
                            if (db.queryRows("DELETE FROM sensor_log").empty() || 
                                mysql_error(nullptr)[0] == '\0') {
                                log.info("Semua data log dihapus.");
                            } else {
                                log.error("Gagal menghapus data.");
                            }
                        } else {
                            log.info("Dibatalkan.");
                        }
                    }
                }
                
            } else if (sub == "stat") {
                if (!db.isConnected()) { log.error("Database tidak terhubung."); }
                else {
                    auto rows = db.queryRows(
                        "SELECT COUNT(*) as cnt, "
                        "MIN(temp) as temp_min, MAX(temp) as temp_max, AVG(temp) as temp_avg, "
                        "MIN(hum) as hum_min, MAX(hum) as hum_max, AVG(hum) as hum_avg, "
                        "MIN(lux) as lux_min, MAX(lux) as lux_max, AVG(lux) as lux_avg "
                        "FROM sensor_log");
                    if (!rows.empty()) {
                        auto& r = rows[0];
                        std::cout << C::WHT << "\n  Statistik Data Sensor\n" << C::RST;
                        printSep();
                        std::cout << C::CYN << "  Total Data     : " << C::WHT << r[0] << "\n";
                        std::cout << C::CYN << "  Suhu  (min/avg/max) : " << C::WHT 
                                  << r[1] << " / " << r[3] << " / " << r[2] << " °C\n";
                        std::cout << C::CYN << "  Lembab (min/avg/max) : " << C::WHT 
                                  << r[4] << " / " << r[6] << " / " << r[5] << " %\n";
                        std::cout << C::CYN << "  Cahaya (min/avg/max) : " << C::WHT 
                                  << r[7] << " / " << r[9] << " / " << r[8] << " lux\n" << C::RST;
                        printSep();
                    }
                }
                
            } else {
                log.warn("Usage: log [N|clear|stat]");
            }
        }

        // ── info ────────────────────────────────────────────
        else if (cmd == "info") {
            printSystemInfo(cfg, db);
        }

        // ── device ──────────────────────────────────────────
        else if (cmd == "device") {
            std::string sub; iss >> sub;

            if (sub.empty() || sub == "status") {
                // Cek apakah STM32 online (ping diterima dalam 5 detik terakhir)
                bool online = false;
                int  secsAgo = -1;
                {
                    std::lock_guard<std::mutex> lk(pingMutex);
                    online = stm32Online.load();
                    if (pingEverReceived) {
                        auto elapsed = std::chrono::steady_clock::now() - lastPingTime;
                        secsAgo = (int)std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
                    }
                }
                printSep();
                std::cout << C::WHT << "  STATUS DEVICE STM32\n" << C::RST;
                printSep();
                std::cout << C::CYN << "  Koneksi  : ";
                if (online) {
                    std::cout << C::GRN << "ONLINE";
                    if (secsAgo >= 0) std::cout << " (ping " << secsAgo << "s lalu)";
                } else if (!pingEverReceived) {
                    std::cout << C::YLW << "BELUM ADA PING";
                } else {
                    std::cout << C::RED << "OFFLINE (ping " << secsAgo << "s lalu)";
                }
                std::cout << C::RST << "\n";

                // Settings yang diketahui
                {
                    std::lock_guard<std::mutex> lk(stm32cfgMutex);
                    if (stm32cfg.known) {
                        std::cout << C::CYN << "  Relay Type: " << C::WHT
                                  << (stm32cfg.relay_type == 1 ? "HIGH_ACTIVE (1)" : "LOW_ACTIVE  (0)") << "\n";
                        std::cout << C::CYN << "  Loop Delay: " << C::WHT << stm32cfg.loop_delay    << " ms\n";
                        std::cout << C::CYN << "  Send Intvl: " << C::WHT << stm32cfg.send_interval << " ms  ("
                                  << stm32cfg.send_interval/1000 << "s)\n";
                    } else {
                        std::cout << C::DIM << "  Settings STM32 belum diketahui. Ketik: device get\n" << C::RST;
                    }
                }
                printSep();

            } else if (sub == "get") {
                // Minta settings dari STM32
                std::string cmd_json = "{\"get_settings\":1}";
                if (serial.write(cmd_json))
                    log.info("Permintaan settings dikirim ke STM32.");
                else
                    log.error("Gagal kirim ke serial.");

            } else if (sub == "set") {
                std::string key, val;
                iss >> key >> val;
                if (key.empty() || val.empty()) {
                    log.warn("Usage: device set <relay_type|loop_delay|send_interval> <value>");
                    log.warn("  relay_type   : 0 (LOW_ACTIVE) atau 1 (HIGH_ACTIVE)");
                    log.warn("  loop_delay   : ms, range 100-60000");
                    log.warn("  send_interval: ms, range 1000-3600000");
                } else {
                    std::string jset = "{\"set\":{\"" + key + "\":" + val + "}}";
                    log.info("Mengirim ke STM32: " + jset);
                    if (!serial.write(jset))
                        log.error("Gagal kirim ke serial.");
                }

            } else {
                log.warn("Usage: device [status|get|set <key> <value>]");
            }
        }

        // ── unknown ─────────────────────────────────────────
        else {
            log.warn("Perintah tidak dikenal: '" + cmd + "'. Ketik 'help'.");
        }
        }
    } else {
        // Non-interactive mode (systemd, etc): just wait for signal
        log.info("Mode non-interaktif. Serial reader thread berjalan...");
        while (running) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }

    log.info("Menutup program...");
    reader.join();
    serial.close();
    db.disconnect();
    mysql_library_end();

    std::cout << C::GRN << "\nSelamat tinggal!\n" << C::RST;
    return 0;
}
