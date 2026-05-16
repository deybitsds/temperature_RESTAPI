#include "DHT.h"
#include <WiFi.h>
#include <HTTPClient.h>

// ======================
// CONFIGURACIÓN WIFI
// ======================
const char* ssid = "wifi_tt";
const char* password = "12345678";

// ======================
// API URLs
// ======================
const char* serverURL = "http://34.172.215.14:8691/temperature/api/store/";
const char* semaphoreURL = "http://34.172.215.14:8691/temperature/api/semaphore/";
const char* token = "mi_token_secreto";

// ======================
// DHT11
// ======================
#define DHTPIN 4
#define DHTTYPE DHT11

DHT dht(DHTPIN, DHTTYPE);

// ======================
// LEDs
// ======================
#define LED_R 12
#define LED_Y 14
#define LED_G 27

// ======================
// SETUP
// ======================
void setup() {
  Serial.begin(9600);

  // Inicializar DHT
  dht.begin();

  // Inicializar LEDs
  pinMode(LED_R, OUTPUT);
  pinMode(LED_Y, OUTPUT);
  pinMode(LED_G, OUTPUT);

  digitalWrite(LED_R, LOW);
  digitalWrite(LED_Y, LOW);
  digitalWrite(LED_G, LOW);

  // Conectar WiFi
  WiFi.begin(ssid, password);

  Serial.print("Conectando WiFi");

  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  Serial.println(" CONECTADO");
  Serial.print("IP: ");
  Serial.println(WiFi.localIP());
}

// ======================
// LOOP
// ======================
void loop() {

  // ======================
  // VERIFICAR WIFI
  // ======================
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi desconectado");
    delay(2000);
    return;
  }

  // ======================
  // LEER SENSOR DHT11
  // ======================
  float h = dht.readHumidity();
  float t = dht.readTemperature();
  float f = dht.readTemperature(true);

  if (isnan(h) || isnan(t) || isnan(f)) {
    Serial.println("Error leyendo DHT11");
  } else {

    float hic = dht.computeHeatIndex(t, h, false);

    Serial.println("===== SENSOR =====");
    Serial.print("Humedad: ");
    Serial.print(h);
    Serial.println("%");

    Serial.print("Temperatura: ");
    Serial.print(t);
    Serial.println(" °C");

    Serial.print("Heat Index: ");
    Serial.println(hic);

    // ======================
    // ENVIAR DATOS AL SERVIDOR
    // ======================
    HTTPClient http;

    http.begin(serverURL);
    http.addHeader("Content-Type", "application/json");

    String payload =
      "{"
      "\"temperature\":" + String(t) + ","
      "\"humidity\":" + String(h) + ","
      "\"heat_index\":" + String(hic) + ","
      "\"token\":\"" + String(token) + "\""
      "}";

    int httpCode = http.POST(payload);

    Serial.print("POST HTTP Code: ");
    Serial.println(httpCode);

    http.end();
  }

  // ======================
  // CONSULTAR SEMÁFORO
  // ======================
  HTTPClient httpSem;

  httpSem.begin(semaphoreURL);
  httpSem.addHeader("Accept", "application/json");

  int code = httpSem.GET();

  if (code == 200) {

    String body = httpSem.getString();

    Serial.println("===== SEMÁFORO =====");
    Serial.println(body);

    bool r = body.indexOf("\"red\":true") >= 0;
    bool y = body.indexOf("\"yellow\":true") >= 0;
    bool g = body.indexOf("\"green\":true") >= 0;

    digitalWrite(LED_R, r ? HIGH : LOW);
    digitalWrite(LED_Y, y ? HIGH : LOW);
    digitalWrite(LED_G, g ? HIGH : LOW);

    Serial.print("R: ");
    Serial.print(r);

    Serial.print(" Y: ");
    Serial.print(y);

    Serial.print(" G: ");
    Serial.println(g);

  } else {
    Serial.print("GET Error HTTP: ");
    Serial.println(code);
  }

  httpSem.end();

  // ======================
  // ESPERA
  // ======================
  delay(2000);
}
