#include <WiFi.h>
#include <WiFiUdp.h>
#include <MQTT.h>   // Libreria "MQTT" de Joel Gaehwiler (Gestor de librerias)
#include <DHT.h>

const char* SSID = "iPhone de Pablo";      // (o usa #include "RedPrivada.h")
const char* PASS = "Pablo2006";
const char* MQTT_HOST = "172.20.10.8";  // en la Raspberry: hostname -I
const char* TEMA = "aeolusfit/exterior/clima";
const unsigned long INTERVALO = 5000;  // demo: 5 s. Uso real: 1800000 (30 min)

DHT dht(13, DHT11);
WiFiClient red;
MQTTClient mqtt(256);
WiFiUDP udp;
unsigned long ultimoEnvio = 0, ultimoIntento = 0;

// Un intento cada 5 s, sin bloquear: mientras no haya MQTT se envía por UDP
void conectarMQTT() {
  if (mqtt.connected() || millis() - ultimoIntento < 5000) return;
  ultimoIntento = millis();
  bool ok = mqtt.connect("aeolusfit-exterior");
  Serial.printf("MQTT %s:1883 -> %s\n", MQTT_HOST, ok ? "conectado" : "sin conexion (se usa UDP)");
}

void setup() {
  Serial.begin(115200);
  dht.begin();
  Serial.print("Conectando a ");
  Serial.println(SSID);
  WiFi.begin(SSID, PASS);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.print("\nConectado, IP: ");
  Serial.println(WiFi.localIP());
  mqtt.begin(MQTT_HOST, 1883, red);
  conectarMQTT();
}

void loop() {
  mqtt.loop();
  conectarMQTT();
  if (millis() - ultimoEnvio < INTERVALO) return;
  ultimoEnvio = millis();

  float t = dht.readTemperature();
  float h = dht.readHumidity();
  if (isnan(t) || isnan(h)) {
    Serial.println("Error leyendo el DHT11");
  } else {
    char msg[96];
    if (mqtt.connected()) {
      // "muestra": identificador de cada lectura. El M5Stack ignora por MQTT los
      // mensajes de clima sin el (asi descarta lecturas antiguas retenidas).
      snprintf(msg, sizeof(msg), "{\"t\":%.1f,\"h\":%.0f,\"muestra\":\"%08lx\"}",
               t, h, (unsigned long)esp_random());
      // retained = true: el broker guarda la ultima lectura para quien se conecte despues
      mqtt.publish(TEMA, msg, true, 1);
      Serial.printf("MQTT %s -> %s\n", TEMA, msg);
    } else {  // plan B: el mismo mensaje de antes por UDP
      snprintf(msg, sizeof(msg), "{\"tipo\":\"clima\",\"t\":%.1f,\"h\":%.0f}", t, h);
      udp.beginPacket(IPAddress(255, 255, 255, 255), 4210);
      udp.print(msg);
      udp.endPacket();
      Serial.printf("UDP -> %s\n", msg);
    }
  }
}