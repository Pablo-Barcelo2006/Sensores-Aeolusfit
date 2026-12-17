// DFR1154 OV3660 | ESP32S3 Dev Module, OPI PSRAM, 16 MB, Huge APP, USB CDC On Boot
#include <Arduino.h>
#include "esp_camera.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>
#include "Placa.h"
#include "Privado.h"
#include "FotoMQTT.h"

uint32_t intento=0;
int ultimoCodigo=0;   // ultimo codigo HTTP de la Raspberry (0 = fallo antes de enviar)
bool preparada=false;
bool pulsado(){return digitalRead(BOOT_PIN)==LOW;}
void luz(bool encender){digitalWrite(LED_PIN,encender?HIGH:LOW);}
void avisar(bool ok){
  if(ok){luz(true);delay(1400);luz(false);}
  else for(int i=0;i<4;i++){luz(true);delay(130);luz(false);delay(130);}
}

int enviar(String& reserva,camera_fb_t* foto){
  WiFiClientSecure tls;
  tls.setCACert(CA);
  tls.setCertificate(CERT);
  tls.setPrivateKey(CLAVE);
  HTTPClient http;
  http.setConnectTimeout(6000);
  http.setTimeout(25000);
  http.setReuse(false);
  if(!http.begin(tls,String("https://")+SERVIDOR+":8443/foto")){ultimoCodigo=-1;return -1;}
  int codigo;
  if(foto){
    http.addHeader("Content-Type","image/jpeg");
    http.addHeader("X-Captura",reserva);
    codigo=http.POST(foto->buf,foto->len);
  }else{
    codigo=http.GET();
    if(codigo==200)reserva=http.getString();
  }
  ultimoCodigo=codigo;
  Serial.printf("Raspberry HTTPS %d\n",codigo);
  if(codigo==409)Serial.println("Elige un perfil en Hoy y mantenlo hasta terminar.");
  if(codigo<0)Serial.println(http.errorToString(codigo));
  http.end();
  return codigo;
}
WiFiClient red;
MQTTClient cliente(512);
String solicitud, reserva, reto, anteriorId, resultado, idResultado, datoResultado="-";
uint32_t tRed=0,tLista=0,tResultado=0;
bool disparo=false, cancelar=false, pendiente=false, resultadoPendiente=false;
bool botonBloqueado=false;

// Dentro de la devolucion de llamada solo se anotan las ordenes.
void ordenFoto(String& tema,String& mensaje){
  String tipo,id,dato;
  if(tema!=FotoMQTT::ORDEN || !FotoMQTT::leer(mensaje,tipo,id,dato))return;
  if(tipo=="preparar" && solicitud.isEmpty() && id!=anteriorId){
    solicitud=id;
    pendiente=true;
  }else if(!solicitud.isEmpty() && id==solicitud){
    if(tipo=="cancelar")cancelar=true;
    if(tipo=="foto" && dato==reto && reto.length()==32)disparo=true;
  }
}

void conectarControl(){
  if(WiFi.status()!=WL_CONNECTED)return;
  if(cliente.connected()){cliente.loop();return;}
  if(tRed && millis()-tRed<3500)return;
  tRed=millis();
  red.stop();
  char id[30];
  snprintf(id,sizeof(id),"camara-%012llX",ESP.getEfuseMac());
  if(red.connect(SERVIDOR,1883,500) && cliente.connect(id,true)
      && cliente.subscribe(FotoMQTT::ORDEN,1))Serial.println("Control C por MQTT conectado");
  else red.stop();
}

bool prepararFoto(){
  reserva="";
  ultimoCodigo=0;
  // Codigos propios (1-3) para que el M5Stack diga exactamente que falta
  if(!preparada){ultimoCodigo=1;Serial.println("Camara no iniciada (PSRAM o cable plano)");return false;}
  if(WiFi.status()!=WL_CONNECTED){ultimoCodigo=2;Serial.println("Camara sin WiFi");return false;}
  if(time(nullptr)<1700000000){ultimoCodigo=3;Serial.println("Camara sin hora (NTP)");return false;}
  return enviar(reserva,nullptr)==200 && reserva.length()==36;
}

bool hacerFoto(){
  luz(true);
  camera_fb_t* fb=esp_camera_fb_get();
  if(fb)esp_camera_fb_return(fb);
  fb=esp_camera_fb_get();
  luz(false);
  if(!fb||fb->len>240000||fb->format!=PIXFORMAT_JPEG){
    if(fb)esp_camera_fb_return(fb);
    Serial.println("JPEG no disponible");return false;
  }
  int codigo=enviar(reserva,fb);
  esp_camera_fb_return(fb);
  return codigo==201;
}

void comunicarResultado(){
  if(!resultadoPendiente)return;
  if(millis()-tResultado>45000){resultadoPendiente=false;return;}
  if(FotoMQTT::publicar(cliente,FotoMQTT::ESTADO,resultado,idResultado,datoResultado))
    resultadoPendiente=false;
}

void terminarFoto(const char* estado){
  luz(false);
  idResultado=anteriorId=solicitud;
  solicitud="";reserva="";reto="";
  pendiente=disparo=cancelar=false;
  resultado=estado;tResultado=millis();resultadoPendiente=true;
  datoResultado=resultado=="fallo"?String(ultimoCodigo):String("-");
  comunicarResultado();
  Serial.println(estado);
  if(resultado!="cancelada")avisar(resultado=="ok");
}

void manual(){
  if(!prepararFoto()){avisar(false);return;}
  Serial.println("Foto manual en 5 segundos. BOOT cancela.");
  for(int i=0;i<100;i++){
    luz(i%20<10);
    if(pulsado()){botonBloqueado=true;luz(false);return;}
    delay(50);
  }
  avisar(hacerFoto());
}

void gestionarFoto(){
  conectarControl();
  comunicarResultado();
  if(!pulsado())botonBloqueado=false;
  if(!solicitud.isEmpty()){
    if(pulsado()){botonBloqueado=true;cancelar=true;}
    if(cancelar){terminarFoto("cancelada");return;}
    if(pendiente){
      pendiente=false;
      if(!prepararFoto()){terminarFoto("fallo");return;}
      reto=FotoMQTT::aleatorio();
      tLista=millis();
      if(!FotoMQTT::publicar(cliente,FotoMQTT::ESTADO,"lista",solicitud,reto)){
        terminarFoto("fallo");return;
      }
    }
    uint32_t dt=millis()-tLista;
    if(dt>7000){terminarFoto("fallo");return;}
    luz(dt%1000<480);
    if(disparo){
      if(dt<2900){terminarFoto("fallo");return;}
      disparo=false;
      reto="";
      bool ok=hacerFoto();
      terminarFoto(ok?"ok":"fallo");
    }
  }else if(pulsado()&&!botonBloqueado){
    delay(40);
    if(!pulsado())return;
    while(pulsado())delay(15);
    delay(80);
    manual();
  }
}


void setup(){
  Serial.begin(115200);
  pinMode(LED_PIN,OUTPUT);luz(false);
  pinMode(IR_PIN,OUTPUT);digitalWrite(IR_PIN,LOW);
  pinMode(BOOT_PIN,INPUT_PULLUP);
  preparada=psramFound()&&iniciarCamara();
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(SSID,PASS);
  cliente.begin(SERVIDOR,1883,red);
  cliente.setOptions(60,true,1000);
  cliente.onMessage(ordenFoto);
  configTime(0,0,"pool.ntp.org","time.google.com");
}
void loop(){
  if(millis()-intento>12000){
    intento=millis();
    if(WiFi.status()!=WL_CONNECTED)WiFi.reconnect();
    Serial.printf("Camara=%d WiFi=%d Hora=%d. BOOT para foto voluntaria.\n",
                  preparada,WiFi.status()==WL_CONNECTED,time(nullptr)>=1700000000);
  }
  gestionarFoto();
  delay(10);
}
