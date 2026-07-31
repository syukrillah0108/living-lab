const int analogPin = PA2; // Sesuaikan dengan pin analog yang dipakai
int sensorValue = 0;

void setup() {
  Serial.begin(115200);
  
  // Mengubah resolusi pembacaan menjadi 8-bit (0 - 255)
  analogReadResolution(10); 
  
  // Catatan: Jika ingin persis seperti Arduino Uno (0 - 1023), 
  // ganti angkanya menjadi 10 -> analogReadResolution(10);
}

void loop() {
  // Hasil bacaan sekarang otomatis berada di rentang 0-255
  sensorValue = 1023 - analogRead(analogPin); 
  
  Serial.println(sensorValue);
  delay(100);
}