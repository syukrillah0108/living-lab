#include <QApplication>
#include <QWidget>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QFrame>
#include <QTimer>
#include <QDateTime>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QVariant>
#include <QShortcut>
#include <mosquitto.h>
#include <QtCharts>

// Variabel global untuk data MQTT
QString mqtt_cpu = "-- %", mqtt_ram = "-- %", mqtt_rom = "-- %", mqtt_temp = "-- °C";

void on_message(struct mosquitto *mosq, void *userdata, const struct mosquitto_message *message) {
    if(message->payloadlen){
        QString topic = QString::fromUtf8(message->topic);
        QString payload = QString::fromUtf8((char*)message->payload);
        if(topic == "stb/monitor/cpu") mqtt_cpu = payload + " %";
        else if(topic == "stb/monitor/ram") mqtt_ram = payload + " %";
        else if(topic == "stb/monitor/rom") mqtt_rom = payload + " %";
        else if(topic == "stb/monitor/temp") mqtt_temp = payload + " °C";
    }
}

class Dashboard : public QWidget {
    Q_OBJECT
public:
    Dashboard(QString dbHost, QString dbUser, QString dbPass, QString dbName, 
              QString mqttHost, QString mqttUser, QString mqttPass, QWidget *parent = nullptr) 
        : QWidget(parent) {
        
        // Tema Terang (Light Mode)
        this->setStyleSheet("background-color: #F4F7F6; color: #333333; font-family: 'Segoe UI', Arial, sans-serif;");
        this->showFullScreen();

        QHBoxLayout *mainLayout = new QHBoxLayout(this);
        mainLayout->setContentsMargins(15, 15, 15, 15);
        mainLayout->setSpacing(20);

        // ==========================================
        // PANEL KIRI: INFO BOX (COMPACT & EXPANDING)
        // ==========================================
        QVBoxLayout *leftPanel = new QVBoxLayout();
        // leftPanel->setAlignment(Qt::AlignTop); // Dihapus agar layout otomatis mengisi ruang kosong ke bawah
        
        // --- SEGMEN WAKTU ---
        QFrame *frameWaktu = createSectionFrame();
        QVBoxLayout *waktuLayout = new QVBoxLayout(frameWaktu);
        waktuLayout->addWidget(createHeader("SINKRONISASI WAKTU"));
        waktuLayout->addWidget(createTimeBox("Sistem (App)", "#E3F2FD", lblSysTime));
        waktuLayout->addWidget(createTimeBox("Database (MySQL)", "#FFF3E0", lblDbTime));
        waktuLayout->addWidget(createTimeBox("STM32 (RTC)", "#E8F5E9", lblStmTime));
        leftPanel->addWidget(frameWaktu);

        // --- SEGMEN STB MONITOR ---
        QFrame *frameSTB = createSectionFrame();
        QVBoxLayout *stbMainLayout = new QVBoxLayout(frameSTB);
        stbMainLayout->addWidget(createHeader("STB ARMBIAN MONITOR"));
        
        QGridLayout *stbGrid = new QGridLayout();
        stbGrid->setSpacing(8);
        stbGrid->addWidget(createValueBox("CPU", "#F3E5F5", lblCpu), 0, 0);
        stbGrid->addWidget(createValueBox("RAM", "#E0F7FA", lblRam), 0, 1);
        stbGrid->addWidget(createValueBox("ROM", "#FCE4EC", lblRom), 1, 0);
        stbGrid->addWidget(createValueBox("Temp", "#FFF9C4", lblCpuTemp), 1, 1);
        stbMainLayout->addLayout(stbGrid);
        leftPanel->addWidget(frameSTB);

        // --- SEGMEN RELAY ---
        QFrame *frameRelay = createSectionFrame();
        QVBoxLayout *relayMainLayout = new QVBoxLayout(frameRelay);
        relayMainLayout->addWidget(createHeader("STATUS POMPA"));
        
        QHBoxLayout *relayHBox = new QHBoxLayout();
        lblR1 = createRelayBox("POMPA 1");
        lblR2 = createRelayBox("POMPA 2");
        relayHBox->addWidget(lblR1);
        relayHBox->addWidget(lblR2);
        relayMainLayout->addLayout(relayHBox);
        leftPanel->addWidget(frameRelay);

        // Proporsi kiri 1 bagian
        mainLayout->addLayout(leftPanel, 1); 

        // ==========================================
        // PANEL KANAN: 6 GRAFIK SENSOR (LUAS)
        // ==========================================
        QGridLayout *rightPanel = new QGridLayout();
        rightPanel->setSpacing(10);

        // --- TAMBAHKAN 3 BARIS INI ---
        rightPanel->setRowStretch(0, 1); // Baris 1: Suhu & Kelembapan
        rightPanel->setRowStretch(1, 1); // Baris 2: Cahaya & TDS
        rightPanel->setRowStretch(2, 1); // Baris 3: Soil 1 & Soil 2
        // -----------------------------
        
        setupChart(seriesTemp, axisX_Temp, axisY_Temp, "Suhu (°C)", QColor("#FF6B6B"), rightPanel, 0, 0);
        setupChart(seriesHum, axisX_Hum, axisY_Hum, "Kelembapan (%)", QColor("#4DB8FF"), rightPanel, 0, 1);
        setupChart(seriesLux, axisX_Lux, axisY_Lux, "Cahaya (Lux)", QColor("#FFA500"), rightPanel, 1, 0);
        setupChart(seriesTds, axisX_Tds, axisY_Tds, "TDS Air", QColor("#20B2AA"), rightPanel, 1, 1);
        setupChart(seriesSoil1, axisX_Soil1, axisY_Soil1, "Soil Moisture 1", QColor("#9370DB"), rightPanel, 2, 0);
        setupChart(seriesSoil2, axisX_Soil2, axisY_Soil2, "Soil Moisture 2", QColor("#FF69B4"), rightPanel, 2, 1);

        // Proporsi kanan 4 bagian
        mainLayout->addLayout(rightPanel, 4); 

        // Setup Database & MQTT
        db = QSqlDatabase::addDatabase("QMYSQL");
        db.setHostName(dbHost); db.setUserName(dbUser); db.setPassword(dbPass); db.setDatabaseName(dbName);

        mosquitto_lib_init();
        mosq = mosquitto_new(NULL, true, NULL);
        mosquitto_username_pw_set(mosq, mqttUser.toStdString().c_str(), mqttPass.toStdString().c_str());
        mosquitto_message_callback_set(mosq, on_message);
        mosquitto_connect(mosq, mqttHost.toStdString().c_str(), 1883, 60);
        mosquitto_subscribe(mosq, NULL, "stb/monitor/#", 0);

        QTimer *timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, &Dashboard::updateLoop);
        timer->start(1000); 
    }

    ~Dashboard() { mosquitto_destroy(mosq); mosquitto_lib_cleanup(); }

private:
    QLabel *lblSysTime, *lblDbTime, *lblStmTime;
    QLabel *lblCpu, *lblRam, *lblRom, *lblCpuTemp;
    QLabel *lblR1, *lblR2;
    
    QLineSeries *seriesTemp, *seriesHum, *seriesLux, *seriesTds, *seriesSoil1, *seriesSoil2;
    QBarCategoryAxis *axisX_Temp, *axisX_Hum, *axisX_Lux, *axisX_Tds, *axisX_Soil1, *axisX_Soil2;
    QValueAxis *axisY_Temp, *axisY_Hum, *axisY_Lux, *axisY_Tds, *axisY_Soil1, *axisY_Soil2;

    QSqlDatabase db;
    struct mosquitto *mosq;

    QFrame* createSectionFrame() {
        QFrame *f = new QFrame();
        // Menambahkan SizePolicy agar frame otomatis membesar ke bawah
        f->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding); 
        f->setStyleSheet("QFrame { background-color: #FFFFFF; border-radius: 12px; border: 1px solid #E0E0E0; }");
        return f;
    }

    QLabel* createHeader(QString text) {
        QLabel *lbl = new QLabel(text);
        lbl->setStyleSheet("font-size: 12px; font-weight: bold; color: #7F8C8D; border: none; margin-bottom: 5px;");
        lbl->setAlignment(Qt::AlignCenter);
        return lbl;
    }

    QFrame* createValueBox(QString title, QString bgColor, QLabel *&valLabel) {
        QFrame *box = new QFrame();
        // Kotak data di dalam frame juga dibuat melar agar rapi
        box->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        box->setStyleSheet(QString("QFrame { background-color: %1; border-radius: 8px; border: none; }").arg(bgColor));
        
        QVBoxLayout *vbox = new QVBoxLayout(box);
        vbox->setContentsMargins(8, 6, 8, 6);
        vbox->setSpacing(2);
        vbox->setAlignment(Qt::AlignCenter); // Pastikan teks tetap di tengah saat kotaknya melar

        QLabel *lblTitle = new QLabel(title);
        lblTitle->setStyleSheet("font-size: 20px; font-weight: bold; color: #555555; border: none; background: transparent;");
        lblTitle->setAlignment(Qt::AlignCenter);

        valLabel = new QLabel("--");
        valLabel->setStyleSheet("font-size: 28px; font-weight: bold; color: #2C3E50; border: none; background: transparent;");
        valLabel->setAlignment(Qt::AlignCenter);

        vbox->addWidget(lblTitle);
        vbox->addWidget(valLabel);
        return box;
    }

    QFrame* createTimeBox(QString title, QString bgColor, QLabel *&valLabel) {
        QFrame *box = new QFrame();
        box->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        box->setStyleSheet(QString("QFrame { background-color: %1; border-radius: 8px; border: none; }").arg(bgColor));
        
        QVBoxLayout *vbox = new QVBoxLayout(box);
        vbox->setContentsMargins(8, 6, 8, 6);
        vbox->setSpacing(2);
        vbox->setAlignment(Qt::AlignCenter); 

        QLabel *lblTitle = new QLabel(title);
        // Ukuran judul waktu dikecilkan jadi 14px
        lblTitle->setStyleSheet("font-size: 14px; font-weight: bold; color: #555555; border: none; background: transparent;");
        lblTitle->setAlignment(Qt::AlignCenter);

        valLabel = new QLabel("--");
        // Ukuran nilai waktu dikecilkan jadi 18px
        valLabel->setStyleSheet("font-size: 18px; font-weight: bold; color: #2C3E50; border: none; background: transparent;");
        valLabel->setAlignment(Qt::AlignCenter);

        vbox->addWidget(lblTitle);
        vbox->addWidget(valLabel);
        return box;
    }

    QLabel* createRelayBox(QString title) {
        QLabel *lbl = new QLabel();
        lbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        lbl->setAlignment(Qt::AlignCenter);
        
        // Gunakan HTML untuk memisahkan ukuran teks: Judul 14px, Value 28px
        QString html = "<div style='text-align: center;'><span style='font-size: 14px;'>" + title + "</span><br><span style='font-size: 28px; font-weight: bold;'>--</span></div>";
        lbl->setText(html);
        
        lbl->setStyleSheet("background-color: #F8F9FA; color: #6C757D; border-radius: 8px; border: 1px solid #DEE2E6;");
        return lbl;
    }

    void setupChart(QLineSeries *&series, QBarCategoryAxis *&axisX, QValueAxis *&axisY, 
                    QString title, QColor color, QGridLayout *layout, int row, int col) {
        series = new QLineSeries();
        QPen pen(color); pen.setWidth(3); series->setPen(pen);

        QChart *chart = new QChart();
        chart->addSeries(series);
        chart->legend()->hide();
        chart->setTitle(title);
        
        chart->setTitleBrush(QBrush(QColor("#2C3E50")));
        QFont titleFont = chart->titleFont(); titleFont.setBold(true); chart->setTitleFont(titleFont);
        chart->setBackgroundBrush(QBrush(QColor("#FFFFFF")));
        chart->layout()->setContentsMargins(0, 0, 0, 0);

        // --- GANTI JADI CATEGORY AXIS ---
        axisX = new QBarCategoryAxis();
        axisX->setLabelsColor(QColor("#7F8C8D"));
        axisX->setGridLineColor(QColor("#ECF0F1"));
        // --- TAMBAHKAN KODE INI UNTUK MENGECILKAN FONT ---
        QFont fontX = axisX->labelsFont();
        fontX.setPointSize(8); // Set ukuran font ke 8 (bisa dikecilkan lagi ke 7 jika masih kepotong)
        axisX->setLabelsFont(fontX);
        // -------------------------------------------------
        chart->addAxis(axisX, Qt::AlignBottom);
        series->attachAxis(axisX);

        axisY = new QValueAxis;
        axisY->setLabelsColor(QColor("#7F8C8D"));
        axisY->setGridLineColor(QColor("#ECF0F1"));
        chart->addAxis(axisY, Qt::AlignLeft);
        series->attachAxis(axisY);

        QChartView *chartView = new QChartView(chart);
        chartView->setRenderHint(QPainter::Antialiasing);
        chartView->setStyleSheet("background: transparent; border: 1px solid #E0E0E0; border-radius: 10px;");
        layout->addWidget(chartView, row, col);
    }

    void updateRelayStyle(QLabel *lbl, QString title, bool state) {
        if (state) {
            QString html = "<div style='text-align: center;'><span style='font-size: 14px;'>" + title + "</span><br><span style='font-size: 28px; font-weight: bold;'>ON</span></div>";
            lbl->setText(html);
            lbl->setStyleSheet("background-color: #D4EDDA; color: #155724; border-radius: 8px; padding: 8px; border: 1px solid #C3E6CB;");
        } else {
            QString html = "<div style='text-align: center;'><span style='font-size: 14px;'>" + title + "</span><br><span style='font-size: 28px; font-weight: bold;'>OFF</span></div>";
            lbl->setText(html);
            lbl->setStyleSheet("background-color: #F8D7DA; color: #721C24; border-radius: 8px; padding: 8px; border: 1px solid #F5C6CB;");
        }
    }

private slots:
    void updateLoop() {
        lblSysTime->setText(QDateTime::currentDateTime().toString("dd/MM/yyyy HH:mm:ss"));
        
        mosquitto_loop(mosq, 0, 1);
        lblCpu->setText(mqtt_cpu); lblRam->setText(mqtt_ram);
        lblRom->setText(mqtt_rom); lblCpuTemp->setText(mqtt_temp);

        if (!db.isOpen()) db.open();
        if (db.isOpen()) {
QSqlQuery q("SELECT * FROM (SELECT * FROM sensor_log ORDER BY id DESC LIMIT 10) sub ORDER BY id ASC");
            
            QVector<QPointF> ptsTemp, ptsHum, ptsLux, ptsTds, ptsSoil1, ptsSoil2;
            QStringList timeCategories; // Buat nyimpen 10 label waktu
            
            int xIndex = 0; // Sumbu X sekarang pake urutan 0 sampai 9 (10 data)
            double minTemp = 999, maxTemp = -999, minHum = 999, maxHum = -999, 
                   minLux = 999, maxLux = -999, minTds = 999, maxTds = -999,
                   minS1 = 999, maxS1 = -999, minS2 = 999, maxS2 = -999;
            
            bool r1 = false, r2 = false;
            
            while (q.next()) {
                // AMBIL WAKTU JAM & MENIT SAJA
                QString wkt = q.value("waktu").toString().left(5); 
                
                // BIKIN SEKAT: Tampil, Kosong, Tampil, Kosong (jadi 5 label)
                // Ditambahkan spasi unik biar Qt nggak error nolak data teks duplikat
                if (xIndex % 2 == 0) {
                    timeCategories << wkt + QString(xIndex, ' '); 
                } else {
                    timeCategories << QString(xIndex + 1, ' '); 
                }

                // KOORDINAT X SEKARANG PAKAI xIndex (0, 1, 2, 3...)
                double tmp = q.value("temp").toDouble(); ptsTemp.append(QPointF(xIndex, tmp));
                minTemp = qMin(minTemp, tmp); maxTemp = qMax(maxTemp, tmp);

                double h = q.value("hum").toDouble(); ptsHum.append(QPointF(xIndex, h));
                minHum = qMin(minHum, h); maxHum = qMax(maxHum, h);

                double l = q.value("lux").toDouble(); ptsLux.append(QPointF(xIndex, l));
                minLux = qMin(minLux, l); maxLux = qMax(maxLux, l);

                double tds = q.value("tds").toDouble(); ptsTds.append(QPointF(xIndex, tds));
                minTds = qMin(minTds, tds); maxTds = qMax(maxTds, tds);

                double s1 = q.value("soil1").toDouble(); ptsSoil1.append(QPointF(xIndex, s1));
                minS1 = qMin(minS1, s1); maxS1 = qMax(maxS1, s1);

                double s2 = q.value("soil2").toDouble(); ptsSoil2.append(QPointF(xIndex, s2));
                minS2 = qMin(minS2, s2); maxS2 = qMax(maxS2, s2);
                
                lblDbTime->setText(q.value("recorded_at").toDateTime().toString("dd/MM/yyyy HH:mm:ss"));
                lblStmTime->setText(q.value("tanggal").toString() + " " + q.value("waktu").toString());
                r1 = q.value("relay1").toBool();
                r2 = q.value("relay2").toBool();
                
                xIndex++;
            }

            if (ptsTemp.count() > 0) {
                seriesTemp->replace(ptsTemp); axisY_Temp->setRange(minTemp - 2, maxTemp + 2);
                seriesHum->replace(ptsHum);   axisY_Hum->setRange(minHum - 5, maxHum + 5);
                seriesLux->replace(ptsLux);   axisY_Lux->setRange(qMax(0.0, minLux - 100), maxLux + 100);
                seriesTds->replace(ptsTds);   axisY_Tds->setRange(qMax(0.0, minTds - 50), maxTds + 50);
                seriesSoil1->replace(ptsSoil1); axisY_Soil1->setRange(qMax(0.0, minS1 - 100), maxS1 + 100);
                seriesSoil2->replace(ptsSoil2); axisY_Soil2->setRange(qMax(0.0, minS2 - 100), maxS2 + 100);

                // BERSIHKAN & UPDATE LABEL WAKTU DI SUMBU X
                axisX_Temp->clear(); axisX_Temp->append(timeCategories);
                axisX_Hum->clear(); axisX_Hum->append(timeCategories);
                axisX_Lux->clear(); axisX_Lux->append(timeCategories);
                axisX_Tds->clear(); axisX_Tds->append(timeCategories);
                axisX_Soil1->clear(); axisX_Soil1->append(timeCategories);
                axisX_Soil2->clear(); axisX_Soil2->append(timeCategories);
            }
            
            updateRelayStyle(lblR1, "POMPA 1", r1);
            updateRelayStyle(lblR2, "POMPA 2", r2);
        }
    }
};

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);

    QString dbHost = "localhost", dbUser = "root", dbPass = "", dbName = "monitoring_db";
    QString mqttHost = "localhost", mqttUser = "", mqttPass = "";
    
    QStringList args = app.arguments();
    for(int i = 1; i < args.count(); i++) {
        if(args[i].startsWith("--db-host=")) dbHost = args[i].split("=")[1];
        else if(args[i].startsWith("--db-user=")) dbUser = args[i].split("=")[1];
        else if(args[i].startsWith("--db-pass=")) dbPass = args[i].split("=")[1];
        else if(args[i].startsWith("--db-name=")) dbName = args[i].split("=")[1];
        else if(args[i].startsWith("--mqtt-host=")) mqttHost = args[i].split("=")[1];
        else if(args[i].startsWith("--mqtt-user=")) mqttUser = args[i].split("=")[1];
        else if(args[i].startsWith("--mqtt-pass=")) mqttPass = args[i].split("=")[1];
    }

    Dashboard window(dbHost, dbUser, dbPass, dbName, mqttHost, mqttUser, mqttPass);
    QShortcut *shortcut = new QShortcut(QKeySequence("Esc"), &window);
    QObject::connect(shortcut, &QShortcut::activated, &app, &QApplication::quit);

    return app.exec();
}

#include "main.moc"
//./monitoring_app --db-host=localhost --db-user=admin-lab --db-pass=lab-admin --db-name=stm32_monitor --mqtt-host=localhost --mqtt-user=user1 --mqtt-pass=1234