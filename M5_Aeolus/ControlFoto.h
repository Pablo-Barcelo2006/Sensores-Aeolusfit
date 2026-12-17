#pragma once
namespace Foto {
enum Fase { REPOSO, PREPARANDO, CUENTA, SUBIENDO, CORRECTA, FALLO, CANCELADA };
Fase fase=REPOSO;
String id,reto,motivo;
uint64_t inicio=0;
int numero=0;
bool pintar=false;

void pasar(Fase nueva,const String& razon=""){
  fase=nueva;
  inicio=ahora();
  motivo=razon;
  pintar=true;
  cambiarPantalla=true;
  despertarHasta=inicio+VISTA_MANUAL;
  if(fase==CUENTA)numero=3;
  Serial.printf("Foto estado=%d %s\n",(int)fase,razon.c_str());
}
// Motivo del fallo segun el codigo que manda la camara (codigo HTTP de la Raspberry)
String motivoFallo(const String& dato){
  if(dato=="1")return "Camara sin iniciar: PSRAM";
  if(dato=="2")return "La camara no tiene WiFi";
  if(dato=="3")return "La camara no tiene hora";
  if(dato=="0"||dato=="-")return "Revisa camara, WiFi y hora";
  if(dato.toInt()<0)return "Sin conexion con la Raspberry";
  if(dato=="409")return "Elige un perfil en Hoy";
  if(dato=="401"||dato=="403")return "Certificado rechazado";
  if(dato=="413")return "Foto demasiado grande";
  return "Error de la Raspberry ("+dato+")";
}
void respuesta(const String& mensaje){
  String tipo,recibida,dato;
  if(!FotoMQTT::leer(mensaje,tipo,recibida,dato)||recibida!=id)return;
  if(fase==PREPARANDO && tipo=="lista" && dato.length()==32){
    reto=dato;
    pasar(CUENTA);
  }else if(fase==SUBIENDO && tipo=="ok"){
    pasar(CORRECTA);
  }else if(fase==PREPARANDO||fase==CUENTA||fase==SUBIENDO){
    if(tipo=="fallo")pasar(FALLO,motivoFallo(dato));
    if(tipo=="cancelada")pasar(CANCELADA);
  }
}
void pedir(){
  if(!mqtt.connected()){pasar(FALLO,"Sin conexion MQTT");return;}
  if(esperando){pasar(FALLO,"Espera el cambio de perfil");return;}
  id=FotoMQTT::aleatorio();
  reto="";
  pasar(PREPARANDO);
  if(!FotoMQTT::publicar(mqtt,FotoMQTT::ORDEN,"preparar",id,"-") && fase==PREPARANDO)
    pasar(FALLO,"No se pudo enviar la orden");
}
void actualizar(bool a){
  uint64_t dt=ahora()-inicio;
  if(a && (fase==PREPARANDO||fase==CUENTA)){
    pasar(CANCELADA);
    FotoMQTT::publicar(mqtt,FotoMQTT::ORDEN,"cancelar",id,"-");
    return;
  }
  if(fase==PREPARANDO && dt>22000)pasar(FALLO,"La camara no responde");
  else if(fase==CUENTA){
    if(!mqtt.connected() || dt>4000){pasar(FALLO,"Se interrumpio la conexion");return;}
    if(dt>=3000){
      pasar(SUBIENDO);
      // Orden de un solo uso. Un fallo de red nunca repite el disparo.
      if(!FotoMQTT::publicar(mqtt,FotoMQTT::ORDEN,"foto",id,reto) && fase==SUBIENDO)
        Serial.println("Esperando resultado de la camara");
    }else{
      int valor=3-int(dt/1000);
      if(numero!=valor){numero=valor;pintar=true;}
    }
  }else if(fase==SUBIENDO && dt>48000)pasar(FALLO,"Sin confirmacion. Revisa Hoy");
  else if((fase==CORRECTA||fase==FALLO||fase==CANCELADA)&&(dt>=5500||a)){
    pasar(REPOSO);detalle=false;hastaMensaje=0;pintar=false;
  }
}
}

