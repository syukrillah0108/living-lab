void setup(){
  Serial.begin(115200);
  pinMode(A1, INPUT);
  pinMode(A2, INPUT);
}

void loop(){
  int soil1 = analogRead(A1);
  int soil2 = analogRead(A2);
  Serial.print("Soil1: "); Serial.print(soil1); Serial.print(" | Soil2: "); Serial.println(soil2);
  delay(1000);
}