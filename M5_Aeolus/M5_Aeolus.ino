#include <M5Unified.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <MQTT.h>
#include <ArduinoJson.h>
#include <esp_timer.h>
#include "RedPrivada.h"
#include "FotoMQTT.h"

constexpr uint16_t PUERTO = 4210;
constexpr uint32_t MINUTO = 60000, CADUCA = 2 * MINUTO, SIN_DATOS = 5 * MINUTO;
constexpr uint32_t PITIDO_PUERTA = 30000, VISTA_MANUAL = 20000;
constexpr uint32_t PREVISION_VALIDA = 65 * MINUTO;
constexpr int UMBRAL_HUMEDAD = 80, UMBRAL_LLUVIA = 50;
constexpr int BRILLO = 135;
constexpr int SONIDO = 110;

WiFiUDP udp;
WiFiClient redMqtt;
MQTTClient mqtt(1280);
bool mqttListo = false;
uint64_t tMqtt = 0, tSync = 0;
M5Canvas lienzo(&M5.Display);
bool bufferListo = false;
bool udpListo = false, encendida = false, detalle = false, silencio = false;
bool cambiarPantalla = true, puerta = false, presencia = false;
bool avisoPuerta = false, avisoTiempo = false;
bool perfilRecibido = false, conPerfil = false;
float temperatura = NAN, humedad = NAN, ajuste = 0;
float minima = NAN, maxima = NAN, lluvia = NAN;
String nombre = "Sin sincronizar", titulo, descripcion, mensaje;
uint64_t tClima = 0, tArmario = 0, tPrevision = 0, tPerfil = 0, tConsejo = 0;
uint64_t sinPersona = 0, despertarHasta = 0, tVista = 0, tWifi = 0;
uint64_t hastaMensaje = 0, esperando = 0, tBoton = 0, tUdp = 0;
IPAddress direccion;
char paquete[1025];
JsonDocument json;

uint64_t ahora() { return uint64_t(esp_timer_get_time()) / 1000ULL + 1; }
#include "ControlFoto.h"

bool reciente(uint64_t fecha) { return fecha && ahora() - fecha < CADUCA; }
bool previsionOK() { return tPrevision && ahora() - tPrevision < PREVISION_VALIDA; }

void informar(const String& texto, uint32_t duracion) {
  mensaje = texto;
  hastaMensaje = ahora() + duracion;
  cambiarPantalla = true;
}

String edad(uint64_t fecha) {
  if (!fecha) return "Sin lectura";
  uint32_t minutos = (ahora() - fecha) / MINUTO;
  if (!minutos) return "Ahora";
  return String("Hace ") + minutos + " min";
}

// Las fuentes compactas incluidas en M5GFX solo cubren ASCII.
// Conservamos una representacion legible y evitamos partir bytes UTF-8.
String legible(const char* entrada) {
  String salida;
  salida.reserve(96);
  const uint8_t* p = reinterpret_cast<const uint8_t*>(entrada);
  while (*p && salida.length() < 220) {
    uint8_t c = *p++;
    if (c == 0xC3 && *p) {
      switch (*p++) {
        case 0xA1: c='a'; break; case 0x81: c='A'; break;
        case 0xA9: c='e'; break; case 0x89: c='E'; break;
        case 0xAD: c='i'; break; case 0x8D: c='I'; break;
        case 0xB3: c='o'; break; case 0x93: c='O'; break;
        case 0xBA: case 0xBC: c='u'; break;
        case 0x9A: case 0x9C: c='U'; break;
        case 0xB1: c='n'; break; case 0x91: c='N'; break;
        default: c=' ';
      }
    } else if (c > 126) {
      while ((*p & 0xC0) == 0x80) ++p;
      c=' ';
    }
    if (c < 32) c=' ';
    if (c!=' ' || (salida.length() && !salida.endsWith(" "))) salida += char(c);
  }
  salida.trim();
  return salida;
}

void mantenerRed() {
  const uint64_t t = ahora();
  if (WiFi.status() != WL_CONNECTED) {
    if (mqttListo) { redMqtt.stop(); mqttListo=false; }
    if (udpListo) {
      udp.stop();
      udpListo = false;
      esperando = 0;
      cambiarPantalla = true;
      Serial.println("WiFi desconectada");
    }
    if (t - tWifi >= 15000) {
      tWifi = t;
      WiFi.reconnect();
    }
    return;
  }
  if (udpListo && direccion != WiFi.localIP()) {
    udp.stop();
    udpListo = false;
  }
  if (!udpListo && (!tUdp || t - tUdp >= 2000)) {
    tUdp = t;
    udpListo = udp.begin(PUERTO) != 0;
    direccion = WiFi.localIP();
    Serial.printf("IP %s | UDP %u: %s\n", direccion.toString().c_str(), PUERTO,
                  udpListo ? "OK" : "reintentando");
    cambiarPantalla = true;
  }
  if (!mqtt.connected() && (!tMqtt || t - tMqtt >= 7000)) {
    tMqtt = t;
    char cliente[28];
    snprintf(cliente,sizeof(cliente),"m5-%012llX",ESP.getEfuseMac());
    redMqtt.stop();
    if (redMqtt.connect(MQTT_HOST,1883,450) && mqtt.connect(cliente,true)) {
      bool ok=mqtt.subscribe("aeolusfit/exterior/clima",1)
        && mqtt.subscribe("aeolusfit/armario/estado",1)
        && mqtt.subscribe("aeolusfit/prevision",1)
        && mqtt.subscribe("aeolusfit/perfil/activo",1)
        && mqtt.subscribe("aeolusfit/recomendacion",1)
        && mqtt.subscribe(FotoMQTT::ESTADO,1);
      if(!ok){Serial.println("Fallo de suscripcion");redMqtt.stop();}
    }
    Serial.printf("MQTT %s:1883: %s\n", MQTT_HOST, mqtt.connected() ? "OK" : "reintentando");
  }
  if(udpListo && !mqtt.connected() && (!tSync || t-tSync>=60000)) {
    tSync=t;
    if(udp.beginPacket(MQTT_HOST,PUERTO)){
      udp.print("{\"tipo\":\"sincronizar\"}");
      udp.endPacket();
    }
  }
  if (mqttListo != mqtt.connected()) { mqttListo = mqtt.connected(); cambiarPantalla = true; }
}

void siguientePerfil() {
  uint64_t t = ahora();
  if (!udpListo && !mqtt.connected()) { informar("Sin red",3000);return; }
  if (esperando || (tBoton && t - tBoton < 600)) return;
  tBoton = t;
  if (mqtt.connected()) {
    if(!mqtt.publish("aeolusfit/perfil/siguiente","{}",false,1)){
      informar("Sin confirmacion MQTT",3000);return;
    }
  } else {
    if(!udp.beginPacket(MQTT_HOST,PUERTO)){informar("Error UDP",2000);return;}
    udp.print("{\"tipo\":\"perfil_siguiente\"}");
    if(!udp.endPacket()){informar("Error UDP",2000);return;}
  }
  esperando = ahora();
  informar("Cambiando perfil...", 3000);
}

bool numero(const char* clave, float& valor, float bajo, float alto) {
  JsonVariantConst v = json[clave];
  if (!v.is<float>()) return false;
  float n = v.as<float>();
  if (!isfinite(n) || n < bajo || n > alto) return false;
  valor = n;
  return true;
}

bool binario(const char* clave, bool& valor) {
  JsonVariantConst v = json[clave];
  if (v.is<bool>()) { valor = v.as<bool>(); return true; }
  if (!v.is<int>() || (v.as<int>() != 0 && v.as<int>() != 1)) return false;
  valor = v.as<int>() == 1;
  return true;
}

// tipoMqtt: por MQTT el tipo lo da el tema; por UDP va dentro del JSON.
void procesarPaquete(size_t n, const char* tipoMqtt) {
  if (deserializeJson(json, paquete, n, DeserializationOption::NestingLimit(3))) return;
  const char* tipo = tipoMqtt ? tipoMqtt : (json["tipo"] | "");
  const uint64_t t = ahora();
  float a,b,c;
  if (!strcmp(tipo,"clima")) {
    // El firmware antiguo retenia mensajes sin identificador de muestra.
    if(tipoMqtt && !json["muestra"].is<const char*>()) return;
    if (!numero("t",a,-90,90) || !numero("h",b,0,100)) return;
    if (!reciente(tClima) || fabsf(a-temperatura) >= 0.1f || fabsf(b-humedad) >= 1)
      cambiarPantalla = true;
    Serial.printf("Clima %s %.1f C %.1f %%\n",tipoMqtt?"MQTT":"UDP",a,b);
    temperatura=a; humedad=b; tClima=t;
  } else if (!strcmp(tipo,"armario")) {
    bool abierta, hayAlguien;
    if (!binario("puerta",abierta) || !binario("presencia",hayAlguien)) return;
    Serial.printf("Puerta %s %d presencia %d\n",tipoMqtt?"MQTT":"UDP",abierta,hayAlguien);
    bool retomar = !reciente(tArmario);
    if (retomar || puerta != abierta || presencia != hayAlguien) cambiarPantalla = true;
    if (!abierta || hayAlguien || retomar || !puerta) {
      sinPersona=0; avisoPuerta=false;
    }
    if (!abierta || retomar) avisoTiempo=false;
    if (!retomar && puerta && !abierta) {
      despertarHasta=0;
      detalle=false;
    }
    if (abierta && !hayAlguien && !sinPersona) sinPersona=t;
    puerta=abierta; presencia=hayAlguien; tArmario=t;
  } else if (!strcmp(tipo,"aemet")) {
    if (!numero("min",a,-90,90) || !numero("max",b,-90,90) ||
        !numero("lluvia",c,0,100) || a>b) return;
    minima=a; maxima=b; lluvia=c; tPrevision=t;
    cambiarPantalla=true;
  } else if (!strcmp(tipo,"perfil")) {
    const char* raw = json["nombre"] | "";
    if (!*raw || !numero("ajuste",a,-10,10)) return;
    String nuevo=legible(raw);
    if (nuevo.isEmpty()) nuevo="Perfil";
    if (nuevo!=nombre || a!=ajuste) { titulo=""; descripcion=""; tConsejo=0; }
    nombre=nuevo; ajuste=a; tPerfil=t; perfilRecibido=true;
    conPerfil=nombre!="Sin perfil";
    if (esperando) informar(conPerfil ? "Perfil sincronizado" : "Crea un perfil en la app",2200);
    esperando=0;
    cambiarPantalla=true;
  } else if (!strcmp(tipo,"ia_recomendacion")) {
    if (!conPerfil) return;
    const char* texto = json["titulo"] | "";
    if (!*texto) return;
    titulo=legible(texto);
    descripcion=legible(json["descripcion"] | "");
    tConsejo=t;
    cambiarPantalla=true;
  }
}

void recibir() {
  if (!udpListo) return;
  for (int i=0;i<8;i++) {
    int longitud=udp.parsePacket();
    if (longitud<=0) break;
    int n=udp.read(reinterpret_cast<uint8_t*>(paquete), sizeof(paquete)-1);
    if (longitud>1024 || n!=longitud) {udp.flush(); continue;}
    paquete[n]=0;
    procesarPaquete(n,nullptr);
  }
}

void recibirMqtt(String& tema, String& datos) {
  if(tema==FotoMQTT::ESTADO){Foto::respuesta(datos);return;}
  const char* tipo = tema == "aeolusfit/armario/estado" ? "armario" :
                     tema == "aeolusfit/exterior/clima" ? "clima" :
                     tema == "aeolusfit/prevision" ? "aemet" :
                     tema == "aeolusfit/perfil/activo" ? "perfil" :
                     tema == "aeolusfit/recomendacion" ? "ia_recomendacion" : nullptr;
  if (!tipo || datos.length() > 1024) return;
  size_t n = datos.length();
  memcpy(paquete, datos.c_str(), n);
  paquete[n] = 0;
  procesarPaquete(n, tipo);
}

bool paraguas() {
  return (reciente(tClima) && humedad>=UMBRAL_HUMEDAD) ||
         (previsionOK() && lluvia>=UMBRAL_LLUVIA);
}

void avisos() {
  if (!puerta || !reciente(tArmario)) return;
  if (!avisoPuerta && !presencia && sinPersona && ahora()-sinPersona>=PITIDO_PUERTA) {
    avisoPuerta=true;
    if (!silencio) M5.Speaker.tone(1000,400);
    cambiarPantalla=true;
  } else if (!avisoTiempo && paraguas()) {
    avisoTiempo=true;
    if (!silencio) M5.Speaker.tone(2000,200);
  }
}

// Interfaz 320 x 240. Un lienzo de 8 bits evita parpadeos; si no cabe
// en memoria, las mismas rutinas dibujan directamente sobre el LCD.
lgfx::LGFXBase* pantalla = &M5.Display;
constexpr uint16_t PAPEL=0xFFDE, BLANCO=0xFFFF, TINTA=0x1926, BOSQUE=0x228B;
constexpr uint16_t SALVIA=0xCEFB, GRIS=0x4AEC, AVISO=0x9924, MIEL=0xFD88;
constexpr uint16_t NIEBLA=0xE75C, AZUL=0x1B53;

void texto(String s,int x,int y,int ancho,uint16_t color,int fuente) {
  auto& d=*pantalla;
  if (fuente==3) d.setFont(&fonts::Font4);
  else if (fuente==2) d.setFont(&fonts::FreeSansBold9pt7b);
  else if (fuente==1) d.setFont(&fonts::Font2);
  else d.setFont(&fonts::DejaVu12);
  if (d.textWidth(s.c_str())>ancho) {
    while (s.length() && d.textWidth(s.c_str())+d.textWidth("...")>ancho)
      s.remove(s.length()-1);
    s+="...";
  }
  d.setTextColor(color);
  d.drawString(s,x,y);
}

void dosLineas(String s,int y) {
  auto& d=*pantalla;
  d.setFont(&fonts::Font2);
  int corte=s.length();
  while (corte>0 && d.textWidth(s.substring(0,corte).c_str())>280) --corte;
  if (corte<int(s.length())) {
    int espacio=s.lastIndexOf(' ',corte);
    if (espacio>0) corte=espacio;
  }
  texto(s.substring(0,corte),19,y,282,GRIS,1);
  String resto=s.substring(corte);
  resto.trim();
  if (resto.length()) texto(resto,19,y+16,282,GRIS,1);
}

void iconoWifi() {
  auto& d=*pantalla;
  int barras = !udpListo ? 0 : WiFi.RSSI()>-62 ? 3 : WiFi.RSSI()>-77 ? 2 : 1;
  for (int i=0;i<3;i++) {
    int h=4+i*4;
    d.fillRect(289+i*7,18-h,5,h,i<barras ? BLANCO : 0x6450);
  }
  if (!udpListo) d.drawLine(287,6,309,20,MIEL);
}

void cabecera() {
  auto& d=*pantalla;
  d.fillRect(0,0,320,49,BOSQUE);
  texto("AEOLUSFIT",12,5,109,SALVIA,0);
  String estado = !tArmario ? "Sin puerta" : !reciente(tArmario) ? "Puerta sin datos" :
                  !puerta ? "Cerrada" : presencia ? "Con presencia" : "Abierta";
  texto(estado,137,5,142,BLANCO,0);
  iconoWifi();
  texto(detalle ? "Estado del sistema" : nombre,12,22,224,BLANCO,2);
  if (detalle) texto("02 / 02",254,24,61,SALVIA,1);
  else if (conPerfil) {
    String grados=(ajuste>0 ? "+" : "") + String(ajuste,0) + " C";
    d.fillRoundRect(242,23,66,21,8,SALVIA);
    texto(grados,250,25,55,TINTA,1);
  }
}

void metrica(int x,const char* etiqueta,String valor,uint16_t fondo,uint16_t color) {
  auto& d=*pantalla;
  d.fillRoundRect(x,55,98,56,9,fondo);
  texto(etiqueta,x+8,60,85,GRIS,0);
  texto(valor,x+8,77,85,color,3);
}

void resumen() {
  bool fresco=reciente(tClima);
  uint16_t color=fresco ? TINTA : AVISO;
  metrica(7,"REAL", tClima ? String(temperatura,1) : "--",BLANCO,color);
  metrica(111,"PERCIBIDA", tClima && conPerfil ? String(temperatura+ajuste,1) : "--",
          SALVIA, fresco ? BOSQUE : AVISO);
  metrica(215,"HUMEDAD", tClima ? String(humedad,0)+"%" : "--",BLANCO,color);
  pantalla->fillRoundRect(7,117,306,62,9,BLANCO);
  String linea,extra;
  if (!perfilRecibido) {
    linea="Esperando perfil";
    extra="Elige uno desde la app o pulsa B para pasar al siguiente.";
  } else if (!conPerfil) {
    linea="Crea tu primer perfil";
    extra="Abre Familia en AeolusFit y activa la rotacion del M5Stack.";
  } else if (!fresco) {
    linea=tClima ? "Lectura desactualizada" : "Esperando al sensor";
    extra="El conjunto se actualizara al recibir temperatura y humedad recientes.";
  } else if (reciente(tConsejo) && titulo.length() && titulo!="Datos pendientes") {
    linea=titulo; extra=descripcion;
  } else {
    // El gateway no emite una recomendacion en cada lectura de clima.
    float p=temperatura+ajuste;
    linea=p<5 ? "Abrigo y termica" : p<15 ? "Chaqueta y jersey" :
          p<25 ? "Camiseta y pantalon" : "Ropa ligera";
    extra="Sugerencia local segun la temperatura percibida de "+String(p,1)+" C.";
  }
  texto(linea,18,120,286,BOSQUE,2);
  dosLineas(extra,143);
  if (previsionOK()) {
    texto("Min "+String(minima,0)+" C   Max "+String(maxima,0)+" C",10,181,173,GRIS,1);
    texto("Lluvia "+String(lluvia,0)+"%",195,181,118,AZUL,1);
  } else {
    texto("Temperaturas en C  /  Sin prevision reciente",10,182,302,GRIS,0);
  }
}

void fila(int y,const char* etiqueta,String valor,uint16_t color) {
  pantalla->drawFastHLine(12,y+22,296,NIEBLA);
  texto(etiqueta,12,y+3,105,GRIS,1);
  texto(valor,119,y+3,191,color,1);
}

void diagnostico() {
  fila(51,"Red WiFi",udpListo ? direccion.toString() : "Reconectando...", udpListo ? BOSQUE : AVISO);
  fila(75,"UDP / MQTT",String(udpListo ? "OK" : "--")+" / "+(mqtt.connected() ? "OK" : "--")+"  "+String(WiFi.RSSI())+" dBm",
       mqtt.connected() ? TINTA : AVISO);
  fila(99,"Clima",edad(tClima),reciente(tClima) ? BOSQUE : AVISO);
  fila(123,"Armario",edad(tArmario),reciente(tArmario) ? BOSQUE : AVISO);
  fila(147,"Perfil",tPerfil ? nombre : "Sin sincronizar",TINTA);
  fila(171,"Prevision",edad(tPrevision),previsionOK() ? BOSQUE : GRIS);
}

void pie() {
  String estado;
  uint16_t color=BOSQUE;
  if (ahora()<hastaMensaje) estado=mensaje;
  else if (!udpListo) {estado="Sin WiFi / UDP. Reconectando...";color=AVISO;}
  else if (avisoPuerta && puerta && reciente(tArmario)) {estado="Puerta abierta sin presencia";color=AVISO;}
  else if (tClima && !reciente(tClima)) {
    estado=String(ahora()-tClima>=SIN_DATOS ? "Sin datos recientes: " : "Clima antiguo: ")+edad(tClima);
    color=AVISO;
  } else if (tArmario && !reciente(tArmario)) {estado="Puerta sin actualizar: "+edad(tArmario);color=AVISO;}
  else if (paraguas()) {estado="Lleva paraguas o chubasquero";color=AZUL;}
  else if (!tClima) estado="Esperando datos del exterior";
  else estado="Clima: "+edad(tClima)+"   /   Temperatura en C";
  texto(estado,11,199,300,color,1);
  pantalla->fillRect(0,219,320,21,TINTA);
  texto(detalle ? "A  Inicio" : "A  Estado",19,223,88,BLANCO,0);
  texto("B  Perfil",125,223,90,BLANCO,0);
  texto("C  Foto",233,223,82,BLANCO,0);
}

// Texto centrado que nunca se sale de la pantalla (recorta con "...")
void centrado(String s,int y){
  auto& d=*pantalla;
  if(d.textWidth(s.c_str())>296){
    while(s.length()&&d.textWidth(s.c_str())+d.textWidth("...")>296)s.remove(s.length()-1);
    s+="...";
  }
  d.drawString(s,160,y);
}

void pantallaFoto(){
  auto& d=*pantalla;
  using namespace Foto;
  uint16_t color=fase==FALLO?AVISO:BOSQUE;
  d.fillScreen(PAPEL);
  d.fillRoundRect(10,9,300,35,12,color);
  d.setTextDatum(5);   // 5 = middle_center en M5GFX (4 es middle_left: texto corrido a la derecha)
  d.setTextColor(BLANCO);
  d.setFont(&fonts::Font2);
  d.drawString("AEOLUSFIT    /    FOTO DE HOY",160,26);
  d.setTextColor(color);
  d.setFont(&fonts::Font4);
  if(fase==CUENTA){
    d.drawCircle(160,115,60,color);
    d.drawCircle(160,115,59,color);
    d.setTextSize(3);
    d.drawString(String(Foto::numero),160,115);
    d.setTextSize(1);
    d.setFont(&fonts::Font2);
    d.drawString("Mira a la camara",160,190);
  }else if(fase==CORRECTA||fase==FALLO){
    d.fillCircle(160,80,23,color);
    if(fase==CORRECTA){
      for(int y=0;y<4;y++){
        d.drawLine(147,79+y,156,88+y,BLANCO);
        d.drawLine(156,88+y,173,70+y,BLANCO);
      }
    }else{
      for(int y=-1;y<2;y++){
        d.drawLine(150,70+y,170,90+y,BLANCO);
        d.drawLine(150,90+y,170,70+y,BLANCO);
      }
    }
    centrado(fase==CORRECTA?"Foto subida":"No se pudo",128);
    centrado(fase==CORRECTA?"correctamente":"subir la foto",156);
    d.setFont(&fonts::Font2);
    centrado(fase==CORRECTA?String("Disponible en Hoy"):motivo,190);
  }else{
    d.drawString(fase==PREPARANDO?"Preparando camara":fase==SUBIENDO?"Subiendo foto...":"Foto cancelada",160,113);
    d.setFont(&fonts::Font2);
    if(fase!=CANCELADA)d.drawString("Espera un momento",160,156);
  }
  d.fillRect(0,211,320,29,TINTA);
  d.setFont(&fonts::Font2);
  d.setTextColor(BLANCO);
  d.drawString(fase==CUENTA||fase==PREPARANDO?"A   Cancelar":fase==SUBIENDO?"Confirmando guardado":"A   Volver",160,225);
  d.setTextDatum(0);
  d.setTextSize(1);
  if(bufferListo)lienzo.pushSprite(0,0);
  pintar=false;
}



void dibujar() {
  if(Foto::fase!=Foto::REPOSO){pantallaFoto();return;}
  auto& d=*pantalla;
  d.fillScreen(PAPEL);
  cabecera();
  if (detalle) diagnostico(); else resumen();
  pie();
  if (bufferListo) lienzo.pushSprite(0,0);
}

void setup() {
  Serial.begin(115200);
  M5.begin(M5.config());
  M5.Speaker.setVolume(SONIDO);
  if (M5.Display.width()<M5.Display.height()) M5.Display.setRotation(1);
  M5.Display.setBrightness(BRILLO);
  M5.Display.fillScreen(BOSQUE);
  M5.Display.setTextColor(BLANCO);
  M5.Display.setFont(&fonts::Font4);
  M5.Display.drawString("AeolusFit",100,88);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.drawString("Conectando a la red...",88,134);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(SSID,PASS);
  tWifi=ahora();
  mqtt.begin(MQTT_HOST, 1883, redMqtt);
  mqtt.setOptions(20,true,900);
  mqtt.onMessage(recibirMqtt);
  lienzo.setColorDepth(8);
  bufferListo=lienzo.createSprite(320,240)!=nullptr;
  if (bufferListo) pantalla=&lienzo;
  pantalla->setTextWrap(false,false);
  pantalla->setTextDatum(0);
  despertarHasta=ahora()+VISTA_MANUAL;
  encendida=true;
}

void loop() {
  M5.update();
  mantenerRed();
  if (mqtt.connected()) mqtt.loop();
  recibir();
  const uint64_t t=ahora();
  if(Foto::fase!=Foto::REPOSO){
    Foto::actualizar(M5.BtnA.wasPressed());
  }else if(M5.BtnC.wasPressed()){
    Foto::pedir();
  }else if(M5.BtnA.wasHold()){
    silencio=!silencio;
    if(silencio)M5.Speaker.stop();
    despertarHasta=t+VISTA_MANUAL;
    informar(silencio ? "Avisos silenciados" : "Sonido activado",2000);
  }else if(M5.BtnA.wasClicked() || M5.BtnB.wasPressed()){
    despertarHasta=t+VISTA_MANUAL;
    cambiarPantalla=true;
    if(M5.BtnA.wasClicked())detalle=!detalle;
    if(M5.BtnB.wasPressed()){detalle=false;siguientePerfil();}
  }
  if (esperando && t>=esperando && t-esperando>=3000) {
    esperando=0;
    informar("Sin respuesta de la Raspberry",3500);
  }
  avisos();
  // Si no conocemos la puerta no dejamos al usuario ante una pantalla negra.
  bool mostrar = Foto::fase!=Foto::REPOSO || t<despertarHasta || !reciente(tArmario) || puerta || detalle || !mqtt.connected();
  if (mostrar!=encendida) {
    encendida=mostrar;
    if (!mostrar) { M5.Display.setBrightness(0); detalle=false; }
    else cambiarPantalla=true;
  }
  if (encendida && (Foto::pintar || t-tVista>=1000 || (cambiarPantalla && t-tVista>=150))) {
    dibujar();
    M5.Display.setBrightness(BRILLO);
    tVista=t;
    cambiarPantalla=false;
  }
  delay(10);
}
