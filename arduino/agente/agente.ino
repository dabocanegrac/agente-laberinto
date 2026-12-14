// Firmware del agente (ESP32-S3): recibe el mapa, calcula la ruta a bordo (BFS o A*) y la recorre.
//
// Comandos, una línea cada uno, por Serial (115200) o por TCP en 192.168.4.1:23 (red agente-laberinto):
//   MAPA              empieza a recibir un mapa (formato de grilla, ver src/planner/mapa.h)
//   ...líneas...      inicio, meta y filas de la grilla
//   FIN               termina el mapa: lo valida, lo guarda y calcula la ruta
//   PLAN              vuelve a calcular la ruta con el mapa guardado
//   RUTA              imprime la última ruta
//   COSTO_GIRO <v>    costo de L/R relativo a F (por defecto 0.5) y vuelve a planear
//   ALGO [bfs|astar]  algoritmo con el que planea (por defecto bfs); lo guarda y vuelve a planear
//   GO                recorre la ruta. El carro arranca con el eje en el centro de la celda de inicio
//   VOLVER            después de llegar a la meta, planea (con el algoritmo de ALGO) y recorre el camino a la salida y queda
//                     mirando como arrancó, listo para otro GO
//   PASO F [n]        avanza n celdas (por tiempo); PASO L / PASO R gira 90°;
//   PASO A            avanza hasta ver una línea con el frontal y se alinea (para calibrar t_alinear)
//   SET <p> <v>       cambia un parámetro (ver src/config/parametros.h); GET los muestra; SAVE los guarda
//   SENS              lectura de los 3 sensores (0-1000, > umbral = negro); SENS ON / SENS OFF continuo
//   IMU               rumbo del giroscopio; IMU ON / IMU OFF continuo; IMU CAL lo calibra (carro quieto)
//   RED_SSID <nombre> / RED_CLAVE <clave>   hotspot al que se conecta además de su red propia
//   RED               estado del hotspot e IP; RED CONECTAR (re)conecta; RED BORRAR lo olvida
//   INFO              estado
//   STOP              para los motores (también corta un GO)
//   MOTOR DER|IZQ <pwm> [ms]   mueve UNA rueda (pwm -255..255, + = adelante) por ms (300 por defecto, máx 3000)
// Fase 2, con la cámara (aparte del GO: el GO sigue usando el mapa completo):
//   CAM               pide la foto a la cámara y la red neuronal (en el S3) dice qué paredes ve: izquierda,
//                     derecha y fondo de la celda siguiente y de la de 2 adelante. MODELO: estado de la red
//   EXPLORAR [filas cols fila col ori meta_fila meta_col]   llega a la meta SIN conocer las paredes: las va
//                     viendo con la cámara. Sin argumentos usa el tamaño, la salida y la meta del mapa
//                     guardado e ignora sus paredes.
//   CREENCIA          el mapa que el carro armó explorando ('?' = lado que todavía no vio)
// Respuestas: "OK ...", "ERR ...", "RUTA F F L ..."; el log empieza con '#'.
// Lo más fácil es mandarlo desde el PC: python -m pc.enviar <mapa.txt>, y la consola: python -m pc.consola
//
// Cómo recorre la ruta: junta las F seguidas y avanza n * t_celda, corrigiendo con los sensores laterales
// (si uno pisa una línea, le quita kp a la rueda del otro lado). Si el mapa dice que al final hay pared,
// avanza hasta que el frontal ve esa línea y sigue t_alinear ms: eso borra el error acumulado.
// Con giroscopio (MPU6050): los giros van a velocidad controlada (giro_vel, que baja a giro_vel_min al final) y
// cortan a 90° - giro_antic_r / giro_antic_l del rumbo objetivo (múltiplos de 90° desde el inicio del GO, así el
// error no se acumula) y al avanzar se corrige el rumbo con kr. Sin giroscopio, los
// giros son por tiempo (t_giro). Durante los giros se ignoran los sensores de línea.
//
// OTA: espota / Arduino IDE, hostname "agente-laberinto".
// LED RGB: azul = sin mapa, verde = ruta lista, blanco = moviéndose, rojo = último reinicio por brownout.

#include <WiFi.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <esp_system.h>
#include <lwip/sockets.h>

#include "src/config/pines.h"
#include "src/config/parametros.h"
#include "src/planner/astar.h"
#include "src/planner/bfs.h"
#include "src/imu/mpu6050.h"
#include "src/vision/red.h"

// Red propia del carro (siempre prendida, de respaldo). Además se conecta al hotspot guardado con
// RED_SSID / RED_CLAVE (en Preferences, no en el código: el repo es público); así el PC queda en la misma
// red que el carro sin perder internet. El hotspot del celular filtra mDNS y broadcast: pc/enviar.py
// encuentra el carro barriendo la subred (y recuerda la última IP).
const char* WIFI_SSID = "agente-laberinto";
const char* WIFI_PASS = "laberinto2026";
const char* OTA_PASS  = "laberinto2026";
const char* HOSTNAME  = "agente-laberinto";

WiFiServer servidorTcp(23);
WiFiClient cliente;
Preferences prefs;
esp_reset_reason_t razonReset;
char redSsid[33] = "";
char redClave[65] = "";

planner::LectorMapa lector;
planner::Mapa mapa;
planner::Ruta ruta;
planner::Ruta rutaVuelta;   // de la meta a la salida (VOLVER)
planner::Ruta rutaFija;     // RECORRER: movimientos dados a mano (para juntar las fotos de la red)
unsigned long pausaFoto = 0;   // RECORRER: ms quieto después de cada movimiento, avisando "# QUIETO f c O"
bool enMeta = false;        // el último GO llegó a la meta: el carro sabe dónde está
bool hayMapa = false;
bool hayRuta = false;
double costoGiro = 0.5;   // double, como en Python: así A* desempata igual (ver src/planner/astar.h)
bool usarAstar = false;   // ALGO astar; si no, BFS
Parametros par;

// Va antes de la primera función: el IDE de Arduino declara las funciones arriba de todo.
struct Lectura {
  int izq, cen, der;   // 0-1000, > umbral = negro
};

void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(PIN_LED, r, g, b); }

void ledEstado() {
  if (razonReset == ESP_RST_BROWNOUT) led(40, 0, 0);
  else if (hayRuta) led(0, 40, 0);
  else led(0, 0, 40);
}

// Manda al cliente TCP solo si el socket lo acepta sin esperar; si no, la línea se pierde.
// cliente.println puede bloquear el loop hasta 10 s (NetworkClient::write reintenta 10 x 1 s) si el PC
// se fue de la red, y eso con los motores andando saca al carro del laberinto.
void enviarSinBloquear(const char* s, size_t n) {
  int fd = cliente.fd();
  if (fd < 0) return;
  fd_set set;
  FD_ZERO(&set);
  FD_SET(fd, &set);
  timeval cero = {0, 0};
  if (select(fd + 1, nullptr, &set, nullptr, &cero) > 0) send(fd, s, n, MSG_DONTWAIT);
}

// Log que va a la vez por Serial y al cliente TCP (lo que pasa durante un GO).
void logf(const char* fmt, ...) {
  char buf[128];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
  va_end(ap);
  n = constrain(n, 0, (int)sizeof(buf) - 3);
  Serial.println(buf);
  buf[n++] = '\r';
  buf[n++] = '\n';
  if (cliente && cliente.connected()) enviarSinBloquear(buf, n);
}

// ---------- motores ----------

// Voltaje del pack filtrado (~1 s): la compensación sigue la carga, no las caídas de cada arranque (si siguiera
// esas, subir el PWM haría caer más el pack). Lo actualiza atenderBateria().
float vBat = 0;

float factorBat() {
  float caida = par.v_caida / 100.0f;
  if (par.v_ref <= 0 || vBat < 5.0f || vBat <= caida) return 1.0f;   // divisor suelto: sin compensar
  return (par.v_ref / 100.0f - caida) / (vBat - caida);
}

// PWM máximo para que el motor no reciba en promedio más de v_motor (N20 de 6 V). Con el DRV8833 le llega casi
// todo el pack; sin lectura de batería supone el pack lleno (8.4 V), que es el caso más exigente.
int pwmMax() {
  if (par.v_motor <= 0) return 255;
  float disponible = (vBat >= 5.0f ? vBat : 8.4f) - par.v_caida / 100.0f;
  if (disponible <= 0) return 255;
  return constrain((int)(255.0f * par.v_motor / 100.0f / disponible), 0, 255);
}

int ajustarPwm(int pwm) { return constrain((int)lroundf(abs(pwm) * factorBat()), 0, pwmMax()); }

#if DRIVER_DRV8833
// DRV8833 en "slow decay": una entrada fija en alto y PWM invertido en la otra. Así la velocidad queda
// proporcional al PWM y en la parte apagada de cada ciclo el motor frena en vez de rodar libre.
// Siempre analogWrite en estos pines: en el ESP32, después de un analogWrite el digitalWrite puede no tomar.
void salida(uint8_t inAd, uint8_t inAt, int pwm) {
  int d = ajustarPwm(pwm);
  if (pwm > 0) {
    analogWrite(inAd, 255);
    analogWrite(inAt, 255 - d);
  } else if (pwm < 0) {
    analogWrite(inAd, 255 - d);
    analogWrite(inAt, 255);
  } else {
    analogWrite(inAd, 0);   // las dos en bajo: rueda libre
    analogWrite(inAt, 0);
  }
}

void motorDer(int pwm) { salida(PIN_DER_AD, PIN_DER_AT, pwm); }
void motorIzq(int pwm) { salida(PIN_IZQ_AD, PIN_IZQ_AT, pwm); }

void parar() {
  motorDer(0);
  motorIzq(0);
}

// Las dos entradas en alto: freno en corto. Con el DRV8833 (MOSFET) sí frena firme, no como el L298N.
void frenoCorto() {
  analogWrite(PIN_DER_AD, 255);
  analogWrite(PIN_DER_AT, 255);
  analogWrite(PIN_IZQ_AD, 255);
  analogWrite(PIN_IZQ_AT, 255);
}
#else
void motor(uint8_t en, uint8_t inAd, uint8_t inAt, int pwm) {
  digitalWrite(inAd, pwm > 0);
  digitalWrite(inAt, pwm < 0);
  analogWrite(en, ajustarPwm(pwm));
}

void motorDer(int pwm) { motor(PIN_DER_EN, PIN_DER_AD, PIN_DER_AT, pwm); }
void motorIzq(int pwm) { motor(PIN_IZQ_EN, PIN_IZQ_AD, PIN_IZQ_AT, pwm); }

void parar() {
  analogWrite(PIN_DER_EN, 0);
  analogWrite(PIN_IZQ_EN, 0);
  digitalWrite(PIN_DER_AD, LOW);
  digitalWrite(PIN_DER_AT, LOW);
  digitalWrite(PIN_IZQ_AD, LOW);
  digitalWrite(PIN_IZQ_AT, LOW);
}

// Freno activo del L298N: las dos entradas en HIGH cortocircuitan el motor (débil con transistores bipolares).
void frenoCorto() {
  digitalWrite(PIN_DER_AD, HIGH);
  digitalWrite(PIN_DER_AT, HIGH);
  digitalWrite(PIN_IZQ_AD, HIGH);
  digitalWrite(PIN_IZQ_AT, HIGH);
  analogWrite(PIN_DER_EN, 255);
  analogWrite(PIN_IZQ_EN, 255);
}
#endif

int ultDer = 0, ultIzq = 0;   // último PWM pedido, para saber hacia dónde frenar

// PWM con signo: positivo = adelante.
void ruedas(int der, int izq) {
  // Girando en el sitio (ruedas en sentidos opuestos), la derecha empuja más que la izquierda y el carro gira
  // sobre un punto corrido: se desplaza (14/12, 4 giros: R = 2 cm atrás, L = 2 cm adelante y 6 a la izquierda).
  // giro_comp le baja ese % a la rueda derecha solo en ese caso; el avance recto no cambia.
  if (par.giro_comp && ((der > 0 && izq < 0) || (der < 0 && izq > 0))) der = der * (100 - par.giro_comp) / 100;
  ultDer = der;
  ultIzq = izq;
  motorDer(der);
  motorIzq(izq);
}

int signo(int v) { return (v > 0) - (v < 0); }

// Con pwm_freno > 0: contramarcha (cada rueda al revés de como iba), que para casi en seco.
// Con pwm_freno = 0: freno en corto (firme con el DRV8833; débil con el L298N).
void frenar() {
  if (par.pwm_freno > 0) {
    motorDer(-signo(ultDer) * par.pwm_freno);
    motorIzq(-signo(ultIzq) * par.pwm_freno);
    return;
  }
  frenoCorto();
}

// ---------- sensores ----------

int normalizar(int crudo) { return (long)crudo * 1000 / ADC_MAX; }

Lectura leerSensores() {
  return {normalizar(analogRead(PIN_SENSOR_IZQ)), normalizar(analogRead(PIN_SENSOR_CEN)),
          normalizar(analogRead(PIN_SENSOR_DER))};
}

bool negro(int v) { return v > par.umbral; }

// ---------- ejecutor: máquina de estados sin delay (STOP y OTA siguen funcionando) ----------

unsigned long motorHasta = 0;   // MOTOR de prueba en curso (millis de fin), 0 = ninguno
float rumboMotor = 0;

enum Fase { QUIETO, AVANZAR, BUSCAR_LINEA, ALINEAR, GIRAR, PULSO, PAUSA, RETROCEDER, CENTRAR_ATRAS, CENTRAR_ADELANTE,
            CENTRAR_VOLVER, SONDEAR_ATRAS, SONDEAR };
const char* NOMBRE_FASE[] = {"QUIETO", "AVANZAR", "BUSCAR_LINEA", "ALINEAR", "GIRAR", "PULSO", "PAUSA", "RETROCEDER",
                             "CENTRAR_ATRAS", "CENTRAR_ADELANTE", "CENTRAR_VOLVER",
                             "SONDEAR_ATRAS", "SONDEAR"};
// EXPLORAR, antes de cada avance: tantear la línea de enfrente (la cámara no la ve). Retrocede t_centrar y avanza
// despacio hasta T_SONDEO: si los laterales la pisan hay pared (y queda centrado); si no, avanza. Como empieza
// siempre desde atrás de la línea, no depende de cuánto lo corrió el giro anterior.
const unsigned long T_SONDEO = 650;   // centrando, los laterales pisaron la línea a los 270-490 ms
bool sondeoOk = false;
// Re-centrar contra la pared de enfrente: centrado, los laterales (11 cm adelante del eje) quedan sobre la línea
// de enfrente (10-12 cm). Retrocede t_centrar ms (queda detrás, sobre el blanco de la celda) y avanza despacio hasta
// que los DOS laterales pisan la línea: centrado ±1 cm. No mira más allá de la línea (en el borde es el piso negro).
// Borra lo que se corrió en ese eje (los giros en el sitio lo corren 1-2 cm cada uno). EXPLORAR lo hace antes de
// girar con una pared conocida enfrente; CENTRAR, a mano.
const unsigned long T_CENTRAR_MAX = 1500;  // avanzando más que esto sin ver la línea: no estaba, parar
// EXPLORAR: la línea de enfrente de la celda queda debajo del carro (la cámara no la ve), pero los laterales van
// 11 cm adelante del eje, justo donde está esa línea (10-12 cm). Si en el arranque del avance los DOS ven negro a
// la vez, es una línea atravesada = pared enfrente: frenar, volver al centro y anotarla. Las líneas de los
// lados nunca prenden los dos a la vez.
const unsigned long T_CHEQUEO_FRENTE = 400;   // ms desde que arranca (~6 cm a pwm_aprox)
int pwmRetroceso = 0;
bool latIzqVio = false, latDerVio = false;    // en el arranque del avance: si torcido, pisa uno y después el otro
const double COSTO_GIRO_EXPLORAR = 2.0;       // explorando, girar sale caro: cada giro en el sitio corre el carro
const int MAX_PULSOS = 8;

struct Ejecutor {
  Fase fase = QUIETO;
  unsigned long t0 = 0;        // inicio de la fase
  unsigned long dur = 0;       // duración de la fase (en BUSCAR_LINEA, tiempo máximo)
  bool enRuta = false;         // GO (sigue con la próxima acción) o PASO (para al terminar)
  bool volviendo = false;      // la ruta en curso es la vuelta a la salida
  bool explorando = false;     // EXPLORAR: la próxima acción sale de la cámara + planear, no de una ruta fija
  const planner::Ruta* recorrido = &ruta;   // ruta en curso: la del GO o la de VOLVER
  int idx = 0;                 // próxima acción de la ruta
  planner::Estado pose;        // dónde cree el mapa que está el carro
  int celdas = 0;              // F del grupo actual
  bool alinear = false;        // al final del grupo hay pared: buscar la línea con el frontal
  int dirGiro = 0;             // +1 derecha, -1 izquierda (giro en curso)
  bool ajustarGiro = false;    // el último movimiento fue un giro: corregir con pulsos si quedó mal
  int pulsos = 0;              // pulsos de corrección del giro actual
  int tPulso = 0;              // duración del próximo pulso: crece si el anterior no movió el carro
  float rumboAntes = 0;        // rumbo al empezar el giro o el último pulso
  bool forzado = false;        // el giro iba trabado y se subió a PWM 255
  float rumboObj = 0;          // rumbo que debería tener (giroscopio), en grados
  int ladoLat = 0;             // corrección lateral en curso: -1 = está corrido a la izquierda, +1 a la derecha
  unsigned long tLat = 0;      // última vez que un lateral vio la línea
  int latIzq = 0, latDer = 0;  // veces que empezó una corrección lateral en el tramo (para el log)
  int paredesEsperadas = 0;    // tramos del recorrido que terminan contra una pared
  int paredesVistas = 0;       // de esos, en cuántos el frontal vio la línea
  unsigned long tGo = 0;

  unsigned long transcurrido() const { return millis() - t0; }
  void entrar(Fase f, unsigned long d) {
    fase = f;
    t0 = millis();
    dur = d;
  }
  bool moviendo() const { return fase != QUIETO; }
} ej;

// ---------- batería ----------
// analogReadMilliVolts usa la calibración de fábrica del ADC; bat_k corrige la tolerancia de las resistencias
// contra el multímetro (BAT CAL). Mientras se mueve se lee cada 5 ms y se guarda el mínimo: las caídas del
// pack en los arranques y giros, que con las YNDZ son grandes.
float leerPinBat(int muestras) {
  uint32_t suma = 0;
  for (int i = 0; i < muestras; i++) suma += analogReadMilliVolts(PIN_BAT);
  return (float)suma / muestras;
}

float voltiosBat(float mvPin) { return mvPin * par.bat_k / 1e6f; }

float batMin = 0;              // mínimo del movimiento en curso o del último
unsigned long ultimaBat = 0;

void atenderBateria() {
  static bool moviendoAntes = false;
  bool moviendo = ej.moviendo();
  if (moviendo && !moviendoAntes) batMin = 99;
  if (!moviendo && moviendoAntes) logf("# bateria: min=%.2f V durante el movimiento, ahora %.2f V", batMin,
                                        voltiosBat(leerPinBat(32)));
  moviendoAntes = moviendo;
  unsigned long dt = millis() - ultimaBat;
  if (dt >= (moviendo ? 5 : 100)) {
    ultimaBat = millis();
    float v = voltiosBat(leerPinBat(4));
    if (moviendo) batMin = min(batMin, v);
    vBat += min(dt / 1000.0f, 1.0f) * (v - vBat);
  }
}

bool avisoQuieto = false;
void terminarMovimiento() {
  frenar();
  bool foto = ej.enRuta && ej.recorrido == &rutaFija && pausaFoto > 0;
  avisoQuieto = foto;
  ej.entrar(PAUSA, par.pausa + (foto ? pausaFoto : 0));
}

// n * t_celda + t_arranque (t_arranque puede ser negativo: lo que sigue deslizando al frenar), mínimo 50 ms.
unsigned long tAvance(int n) { return (unsigned long)max(50L, (long)n * par.t_celda + par.t_arranque); }

void empezarAvance(int n, bool alinear) {
  latIzqVio = latDerVio = false;
  ej.celdas = n;
  ej.alinear = alinear;
  ej.ajustarGiro = false;
  ej.pulsos = 0;
  ej.ladoLat = 0;
  ej.latIzq = ej.latDer = 0;
  if (!ej.enRuta) ej.rumboObj = imu::rumbo();   // PASO: mantener el rumbo con el que arranca
  ej.entrar(AVANZAR, tAvance(n));
  led(20, 20, 20);
}

// d = +1 derecha (horario), -1 izquierda.
// Control de velocidad del giro (con giroscopio): integral del PI, último PWM y cuándo se actualizó.
float giroI = 0;
int giroPwm = 0;
unsigned long giroTCtrl = 0;

void controlarVelocidadGiro() {
  unsigned long ahora = millis();
  if (ahora - giroTCtrl < 10) return;
  float dt = (ahora - giroTCtrl) * 1e-3f;
  giroTCtrl = ahora;
  float falta = (ej.rumboObj - imu::rumbo()) * ej.dirGiro;
  float vObj = falta >= par.giro_lento
                   ? par.giro_vel
                   : par.giro_vel_min + (par.giro_vel - par.giro_vel_min) * max(falta, 0.0f) / par.giro_lento;
  float err = vObj - imu::velocidad() * ej.dirGiro;
  giroI = constrain(giroI + par.ki_giro * err * dt, 0.0f, 255.0f);
  giroPwm = constrain((int)(giroI + par.kp_giro * err / 10), -255, 255);   // negativo: frena en reversa
  ruedas(-ej.dirGiro * giroPwm, ej.dirGiro * giroPwm);
}

void empezarGiro(int d) {
  giroI = giroPwm = par.pwm_giro;
  giroTCtrl = millis();
  ej.dirGiro = d;
  ej.ajustarGiro = true;
  ej.pulsos = 0;
  ej.tPulso = par.t_pulso;
  ej.forzado = false;
  ej.rumboAntes = imu::rumbo();
  // En el GO el objetivo es absoluto (múltiplos de 90° desde el inicio); en un PASO, 90° desde donde está.
  ej.rumboObj = (ej.enRuta ? ej.rumboObj : imu::rumbo()) + d * 90;
  ruedas(-d * par.pwm_giro, d * par.pwm_giro);
  ej.entrar(GIRAR, par.t_giro);
  led(20, 20, 20);
}

void detener(const char* motivo) {
  parar();
  ej.fase = QUIETO;
  ej.enRuta = false;
  ledEstado();
  if (motivo) logf("%s", motivo);
}

void siguienteExploracion();
void imprimirCreencia(Stream& s);
const uint8_t SEGURO = 100;   // peso de un voto visto de cerca (laterales, o el carro cruzó ese lado)
void anotar(int fila, int col, uint8_t ori, bool pared, uint8_t peso = 1);

// Arranca la próxima acción de la ruta: las F seguidas van juntas.
void siguienteAccion() {
  if (!ej.enRuta) {
    detener("OK fin paso");
    return;
  }
  if (ej.explorando) {
    siguienteExploracion();
    return;
  }
  const planner::Ruta& r = *ej.recorrido;
  if (ej.idx >= r.n) {
    bool volvio = ej.volviendo;
    detener(nullptr);
    enMeta = !volvio;
    logf(volvio ? "OK SALIDA en %.1f s (paredes %d/%d)" : "OK META en %.1f s (paredes %d/%d)",
         (millis() - ej.tGo) / 1000.0f, ej.paredesVistas, ej.paredesEsperadas);
    return;
  }
  static const int8_t DF[] = {-1, 0, 1, 0}, DC[] = {0, 1, 0, -1};
  char a = r.movimientos[ej.idx];
  if (a == 'F') {
    int n = 0;
    while (ej.idx < r.n && r.movimientos[ej.idx] == 'F') {
      ej.idx++;
      n++;
    }
    ej.pose.fila += DF[ej.pose.ori] * n;
    ej.pose.col += DC[ej.pose.ori] * n;
    bool pared = mapa.hay_pared(ej.pose.fila, ej.pose.col, ej.pose.ori);
    logf("# F x%d -> (%d,%d,%c)%s", n, ej.pose.fila, ej.pose.col, planner::LETRA_ORI[ej.pose.ori],
         pared ? " alinear con la pared" : "");
    if (pared) ej.paredesEsperadas++;
    empezarAvance(n, pared);
  } else {
    ej.idx++;
    int d = a == 'R' ? 1 : -1;
    ej.pose.ori = (ej.pose.ori + 4 + d) % 4;
    logf("# %c -> %c", a, planner::LETRA_ORI[ej.pose.ori]);
    empezarGiro(d);
  }
}

// Ya está en la última celda antes de una pared (o buscándola): ir a pwm_aprox para frenar más cerca.
bool aproximando() {
  return ej.fase == BUSCAR_LINEA || ej.fase == ALINEAR ||
         (ej.alinear && ej.transcurrido() >= (ej.celdas > 1 ? tAvance(ej.celdas - 1) : 0));
}

// Avanza derecho corrigiendo el rumbo con el giroscopio y la posición con los laterales.
void avanzarCorrigiendo() {
  Lectura l = leerSensores();
  int base = aproximando() ? par.pwm_aprox : par.pwm;
  int der = base + par.comp, izq = base - par.comp;
  // Llegando a una pared, sin memoria: si no, llega en diagonal y corrido de lado (pasó en la ruta A, 13/12).
  bool conMemoria = imu::ok() && par.kr > 0 && par.lat_grados > 0 && !aproximando();
  if (!conMemoria) ej.ladoLat = 0;
  int lado = negro(l.izq) && !negro(l.der) ? -1 : (negro(l.der) && !negro(l.izq) ? 1 : 0);
  if (conMemoria) {
    unsigned long ahora = millis();
    if (lado != 0) {
      if (lado != ej.ladoLat) (lado < 0 ? ej.latIzq : ej.latDer)++;
      ej.ladoLat = lado;
      ej.tLat = ahora;
    } else if (ej.ladoLat != 0 && ahora - ej.tLat > (unsigned long)par.t_lat) {
      ej.ladoLat = 0;
    }
  }
  if (imu::ok() && par.kr > 0) {
    // Corrido a la izquierda (ladoLat = -1): apuntar lat_grados a la derecha (rumbo +), y al revés.
    float obj = ej.rumboObj - (conMemoria ? ej.ladoLat * par.lat_grados : 0);
    // desvio > 0: se torció a la derecha, así que la rueda derecha va más rápido para volver.
    int c = constrain((int)(par.kr * (imu::rumbo() - obj)), -60, 60);
    der += c;
    izq -= c;
  }
  if (!conMemoria) {
    if (lado < 0) der -= par.kp;        // se fue a la izquierda: girar a la derecha
    else if (lado > 0) izq -= par.kp;   // se fue a la derecha: girar a la izquierda
  }
  // Con pwm_aprox y las dos correcciones, una rueda puede quedar bajo la zona muerta de los N20 y pararse
  // (el carro se arrastra y no llega a la pared): subir las dos lo mismo, sin cambiar la diferencia.
  int falta = par.pwm_min - min(der, izq);
  if (falta > 0) {
    der += falta;
    izq += falta;
  }
  ruedas(der, izq);
}

// Recto despacio (pwm_min) manteniendo el rumbo con el giroscopio; sentido = +1 adelante, -1 atrás.
void rectoLento(int sentido) {
  int der = par.pwm_min, izq = par.pwm_min;
  if (imu::ok() && par.kr > 0) {
    int c = constrain((int)(par.kr * (imu::rumbo() - ej.rumboObj)), -40, 40);
    if (sentido > 0) { der += c; izq -= c; }
    else { der -= c; izq += c; }
    int falta = par.pwm_min - min(der, izq);
    if (falta > 0) { der += falta; izq += falta; }
  }
  ruedas(sentido * der, sentido * izq);
}

const unsigned long T_MAX_GO = 90000;   // si en 90 s no llegó, algo salió mal: parar
const unsigned long T_MAX_EXPLORAR = 300000;   // explorando va celda por celda y consulta la cámara: más tiempo

void atenderEjecutor() {
  if (ej.enRuta && ej.recorrido != &rutaFija && millis() - ej.tGo > (ej.explorando ? T_MAX_EXPLORAR : T_MAX_GO)) {
    detener(ej.explorando ? "ERR EXPLORAR: pasaron 300 s sin llegar a la meta" : "ERR GO: pasaron 90 s sin llegar a la meta");
    return;
  }
  switch (ej.fase) {
    case QUIETO:
      return;
    case AVANZAR:
      if (ej.explorando && ej.transcurrido() < T_CHEQUEO_FRENTE) {
        Lectura l = leerSensores();
        latIzqVio |= negro(l.izq);
        latDerVio |= negro(l.der);
        if (latIzqVio && latDerVio) {
          static const int8_t DF[] = {-1, 0, 1, 0}, DC[] = {0, 1, 0, -1};
          unsigned long t = ej.transcurrido();
          pwmRetroceso = aproximando() ? par.pwm_aprox : par.pwm;
          ej.pose.fila -= DF[ej.pose.ori];   // no llegó a la celda siguiente
          ej.pose.col -= DC[ej.pose.ori];
          anotar(ej.pose.fila, ej.pose.col, ej.pose.ori, true, SEGURO);   // vista de cerca: no se borra
          frenoCorto();
          logf("# los laterales pisaron una línea atravesada (izq=%d der=%d): pared enfrente de (%d,%d,%c), vuelvo",
               l.izq, l.der, ej.pose.fila, ej.pose.col, planner::LETRA_ORI[ej.pose.ori]);
          ej.entrar(RETROCEDER, t);
          return;
        }
      }
      if (ej.alinear) {
        // A partir de la última celda, el frontal puede ver la línea de enfrente.
        if (ej.transcurrido() >= (ej.celdas > 1 ? tAvance(ej.celdas - 1) : 0) &&
            negro(leerSensores().cen)) {
          ej.paredesVistas++;
          ej.entrar(ALINEAR, par.t_alinear);
        } else if (ej.transcurrido() >= ej.dur) {
          // se quedó corto (va a pwm_aprox): un poco más. Explorando, la pared la dijo la red y puede no estar:
          // buscar solo un tramo corto para no pasarse de la celda.
          ej.entrar(BUSCAR_LINEA, ej.explorando ? par.t_buscar / 4 : par.t_buscar);
        }
      } else if (ej.transcurrido() >= ej.dur) {
        terminarMovimiento();
        return;
      }
      avanzarCorrigiendo();
      return;
    case BUSCAR_LINEA:
      if (negro(leerSensores().cen)) {
        ej.paredesVistas++;
        ej.entrar(ALINEAR, par.t_alinear);
      } else if (ej.transcurrido() >= ej.dur) {
        // El mapa dice que hay pared y no la vio: o la cinta falla o el carro no está donde cree.
        if (ej.explorando) {
          logf("# la red dijo pared en (%d,%d,%c) y el frontal no la vio: la quito del mapa", ej.pose.fila, ej.pose.col,
               planner::LETRA_ORI[ej.pose.ori]);
          anotar(ej.pose.fila, ej.pose.col, ej.pose.ori, false);
          terminarMovimiento();
          return;
        }
        if (ej.enRuta && par.perdido) {
          char msg[96];
          snprintf(msg, sizeof(msg), "ERR no vi la pared al llegar a (%d,%d,%c): el carro puede estar perdido",
                   ej.pose.fila, ej.pose.col, planner::LETRA_ORI[ej.pose.ori]);
          detener(msg);
          return;
        }
        logf("# no vio la línea de enfrente: sigue por tiempo");
        terminarMovimiento();
        return;
      }
      avanzarCorrigiendo();
      return;
    case ALINEAR:
      if (ej.transcurrido() >= ej.dur) {
        terminarMovimiento();
        return;
      }
      avanzarCorrigiendo();
      return;
    case GIRAR:
      if (!imu::ok()) {
        if (ej.transcurrido() >= ej.dur) terminarMovimiento();
      } else if ((ej.rumboObj - imu::rumbo()) * ej.dirGiro <=
                 (ej.dirGiro > 0 ? par.giro_antic_r : par.giro_antic_l)) {
        float falta = (ej.rumboObj - imu::rumbo()) * ej.dirGiro;
        unsigned long dur = ej.transcurrido();
        terminarMovimiento();   // primero frenar: el log puede demorar
        logf("# corte giro: falta=%.1f vel=%.0f pwm=%d dur=%lums", falta, imu::velocidad() * ej.dirGiro, giroPwm, dur);
      } else if ((imu::rumbo() - ej.rumboAntes) * ej.dirGiro < -15) {
        // gira, pero para el otro lado: el giroscopio cuenta al revés
        detener("ERR el rumbo va al revés del giro: SET imu_signo -1 (o 1) y SAVE");
      } else if (ej.transcurrido() >= 3 * ej.dur) {
        if ((imu::rumbo() - ej.rumboAntes) * ej.dirGiro < 20) {
          detener("ERR no logra girar (¿algo lo traba?)");   // ni a PWM 255: no tiene sentido seguir
        } else {
          logf("# el giro no llegó a los 90° en 3 x t_giro: lo terminan los pulsos");
          terminarMovimiento();
        }
      } else if (!ej.forzado && ej.transcurrido() >= ej.dur && (imu::rumbo() - ej.rumboAntes) * ej.dirGiro < 20) {
        ej.forzado = true;   // casi no se ha movido: una rueda roza o le falta fuerza
        ruedas(-ej.dirGiro * 255, ej.dirGiro * 255);
        logf("# giro trabado: sube a PWM 255");
      } else if (!ej.forzado) {
        controlarVelocidadGiro();
      }
      return;
    case RETROCEDER:
      if (ej.transcurrido() < 60) return;   // que termine de frenar antes de ir para atrás
      if (ej.transcurrido() >= ej.dur + 60) {
        terminarMovimiento();
        return;
      }
      ruedas(-pwmRetroceso, -pwmRetroceso);   // salida() ya compensa la batería
      return;
    case CENTRAR_ATRAS:
      if (ej.transcurrido() >= ej.dur) {
        frenoCorto();
        latIzqVio = latDerVio = false;
        ej.entrar(CENTRAR_ADELANTE, T_CENTRAR_MAX);
        return;
      }
      rectoLento(-1);
      return;
    case CENTRAR_ADELANTE: {
      if (ej.transcurrido() < 80) return;   // que frene antes de cambiar de sentido
      Lectura l = leerSensores();
      latIzqVio |= negro(l.izq);
      latDerVio |= negro(l.der);
      if (latIzqVio && latDerVio) {
        frenoCorto();
        logf("# centrar: los laterales pisaron la línea de enfrente a los %lu ms; vuelvo %d ms", ej.transcurrido() - 80,
             par.t_volver);
        ej.entrar(CENTRAR_VOLVER, par.t_volver);   // se pasa ~3 cm (reacción + deslizamiento): devolverlos
        return;
      }
      if (ej.transcurrido() >= ej.dur) {
        logf("# centrar: no encontré la línea de enfrente en %lu ms", ej.dur);
        terminarMovimiento();
        return;
      }
      rectoLento(1);
      return;
    }
    case SONDEAR_ATRAS:
      if (ej.transcurrido() >= ej.dur) {
        frenoCorto();
        latIzqVio = latDerVio = false;
        ej.entrar(SONDEAR, T_SONDEO);
        return;
      }
      rectoLento(-1);
      return;
    case SONDEAR: {
      if (ej.transcurrido() < 80) return;
      Lectura l = leerSensores();
      latIzqVio |= negro(l.izq);
      latDerVio |= negro(l.der);
      if (latIzqVio && latDerVio) {
        frenoCorto();
        anotar(ej.pose.fila, ej.pose.col, ej.pose.ori, true, SEGURO);
        logf("# tanteo: hay pared enfrente de (%d,%d,%c) (laterales a los %lu ms); me centro y replaneo",
             ej.pose.fila, ej.pose.col, planner::LETRA_ORI[ej.pose.ori], ej.transcurrido() - 80);
        ej.entrar(CENTRAR_VOLVER, par.t_volver);
        return;
      }
      if (ej.transcurrido() >= ej.dur) {
        sondeoOk = true;   // no hay línea: volver lo que se adelantó y avanzar (siguienteExploracion lo arranca)
        frenoCorto();
        ej.entrar(CENTRAR_VOLVER, max(0L, (long)T_SONDEO - 80 - par.t_centrar));
        return;
      }
      rectoLento(1);
      return;
    }
    case CENTRAR_VOLVER:
      if (ej.transcurrido() < 80) return;
      if (ej.transcurrido() >= ej.dur + 80) {
        terminarMovimiento();
        return;
      }
      rectoLento(-1);
      return;
    case PULSO:
      // Sin contramarcha: con un pulso tan corto, la reversa deshace lo que giró.
      if (ej.transcurrido() >= ej.dur) {
        ruedas(0, 0);
        ej.entrar(PAUSA, par.pausa);
      }
      return;
    case PAUSA:
      if (ej.transcurrido() >= (unsigned long)par.t_freno) parar();
      if (avisoQuieto && ej.transcurrido() >= (unsigned long)par.pausa) {
        avisoQuieto = false;   // ya frenó y se asentó: que el PC saque la foto
        logf("# QUIETO %d %d %c", ej.pose.fila, ej.pose.col, planner::LETRA_ORI[ej.pose.ori]);
      }
      if (ej.transcurrido() >= ej.dur) {
        if (imu::ok() && ej.ajustarGiro) {
          float falta = ej.rumboObj - imu::rumbo();   // > 0: falta girar a la derecha
          if (fabsf(falta) > par.giro_tol && ej.pulsos < MAX_PULSOS) {
            // si el pulso anterior casi no lo movió (roce, una rueda más floja), el siguiente es más largo
            if (ej.pulsos > 0 && fabsf(imu::rumbo() - ej.rumboAntes) < 1.0f) ej.tPulso = min(ej.tPulso + 40, 250);
            int d = falta > 0 ? 1 : -1;
            ej.pulsos++;
            ej.rumboAntes = imu::rumbo();
            ruedas(-d * par.pwm_giro, d * par.pwm_giro);
            ej.entrar(PULSO, ej.tPulso);
            return;
          }
        }
        if (imu::ok()) {
          if (ej.ajustarGiro) logf("# rumbo=%.1f objetivo=%.0f pulsos=%d", imu::rumbo(), ej.rumboObj, ej.pulsos);
          else logf("# rumbo=%.1f objetivo=%.0f lateral izq=%d der=%d", imu::rumbo(), ej.rumboObj, ej.latIzq, ej.latDer);
        }
        siguienteAccion();
      }
      return;
  }
}

// ---------- parámetros ----------

void cargarParametros() {
  for (const DefParametro& d : DEF_PARAMETROS) par.*d.campo = prefs.getInt(d.nombre, par.*d.campo);
}

void guardarParametros() {
  for (const DefParametro& d : DEF_PARAMETROS) prefs.putInt(d.nombre, par.*d.campo);
}

void imprimirParametros(Stream& s) {
  s.print("OK");
  for (const DefParametro& d : DEF_PARAMETROS) s.printf(" %s=%d", d.nombre, par.*d.campo);
  s.println();
}

bool cambiarParametro(const char* nombre, int valor) {
  for (const DefParametro& d : DEF_PARAMETROS) {
    if (strcasecmp(d.nombre, nombre) == 0) {
      par.*d.campo = valor;
      return true;
    }
  }
  return false;
}

bool sensContinuo = false;
bool imuContinuo = false;
unsigned long ultimoSens = 0;

const char* nombreRazon(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "POWERON";
    case ESP_RST_EXT:      return "EXT";
    case ESP_RST_SW:       return "SW (OTA o restart)";
    case ESP_RST_PANIC:    return "PANIC";
    case ESP_RST_INT_WDT:  return "INT_WDT";
    case ESP_RST_TASK_WDT: return "TASK_WDT";
    case ESP_RST_WDT:      return "WDT";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    default:               return "OTRO";
  }
}

// ---------- planear ----------

void imprimirRuta(Stream& s) {
  if (!hayRuta) {
    s.println("ERR no hay ruta");
    return;
  }
  s.print("RUTA");
  for (int i = 0; i < ruta.n; i++) {
    s.print(' ');
    s.print(ruta.movimientos[i]);
  }
  s.println();
}

bool calcularRuta() {
  return usarAstar ? planner::astar(mapa, costoGiro, ruta) : planner::bfs(mapa, costoGiro, ruta);
}

void planear(Stream& s) {
  if (!hayMapa) {
    s.println("ERR no hay mapa");
    return;
  }
  unsigned long t0 = micros();
  hayRuta = calcularRuta();
  unsigned long us = micros() - t0;
  ledEstado();
  if (!hayRuta) {
    s.println("ERR el mapa no tiene ruta de inicio a meta");
    return;
  }
  imprimirRuta(s);
  s.printf("# algo=%s acciones=%d costo=%g expandidos=%d tiempo=%lu us\n", usarAstar ? "astar" : "bfs", ruta.n,
           ruta.costo, ruta.expandidos, us);
}

void guardarMapa() {
  prefs.putBytes("mapa", &mapa, sizeof(mapa));
}

void cargarMapa() {
  if (prefs.getBytesLength("mapa") == sizeof(mapa)) {
    prefs.getBytes("mapa", &mapa, sizeof(mapa));
    hayMapa = true;
  }
  costoGiro = prefs.getFloat("costo_giro", costoGiro);   // clave vieja (float), si no hay la nueva
  if (prefs.getBytesLength("costo_giro_d") == sizeof(costoGiro)) prefs.getBytes("costo_giro_d", &costoGiro, sizeof(costoGiro));
  usarAstar = prefs.getBool("astar", false);
}

// ---------- hotspot ----------

// Mientras busca el hotspot, el ESP32 salta de canal y la red propia se vuelve inestable: si no lo
// encuentra en T_BUSCAR_RED, deja de buscar y queda solo la red propia (RED CONECTAR reintenta).
const unsigned long T_BUSCAR_RED = 20000;
bool buscandoRed = false;
unsigned long tBuscarRed = 0;

void conectarRed() {
  WiFi.disconnect(false, false);   // solo la conexión al hotspot: la red propia sigue
  buscandoRed = redSsid[0] != '\0';
  tBuscarRed = millis();
  if (buscandoRed) WiFi.begin(redSsid, redClave);
}

void atenderRed() {
  static bool enHotspot = false;
  if ((WiFi.status() == WL_CONNECTED) != enHotspot) {
    enHotspot = !enHotspot;
    if (enHotspot) {
      buscandoRed = false;
      logf("# conectado a %s: %s", redSsid, WiFi.localIP().toString().c_str());
    } else {
      buscandoRed = true;   // autoReconnect lo busca; si no vuelve, se deja de buscar
      tBuscarRed = millis();
      logf("# se perdió el hotspot %s: sigue la red propia", redSsid);
    }
  }
  if (buscandoRed && millis() - tBuscarRed > T_BUSCAR_RED) {
    buscandoRed = false;
    WiFi.disconnect(false, false);
    logf("# no encontré el hotspot %s: solo la red propia (RED CONECTAR para reintentar)", redSsid);
  }
}

void imprimirRed(Stream& s) {
  s.printf("OK red=%s", redSsid[0] ? redSsid : "(ninguna)");
  if (WiFi.status() == WL_CONNECTED) s.printf(" ip=%s", WiFi.localIP().toString().c_str());
  else s.print(redSsid[0] ? " desconectado" : "");
  s.printf(" propia=%s\n", WiFi.softAPIP().toString().c_str());
}

// El resto de la línea después del comando (el nombre del hotspot puede tener espacios).
const char* resto(const char* linea) {
  while (*linea == ' ') linea++;
  while (*linea && *linea != ' ') linea++;
  while (*linea == ' ') linea++;
  return linea;
}

// Calibra el giroscopio; si el carro se movió (alguien lo estaba acomodando), espera y lo intenta otra vez.
bool calibrarQuieto() {
  if (imu::calibrar()) return true;
  delay(300);
  return imu::calibrar();
}

// La vuelta: con el mismo algoritmo del GO (ALGO), desde donde quedó el carro (la meta, con la orientación con que llegó) hasta la celda de
// salida, y al final los giros que falten para quedar mirando como arrancó el GO.
bool planearVuelta() {
  planner::Mapa m = mapa;
  m.inicio = ej.pose;
  m.meta_fila = mapa.inicio.fila;
  m.meta_col = mapa.inicio.col;
  bool ok = usarAstar ? planner::astar(m, costoGiro, rutaVuelta) : planner::bfs(m, costoGiro, rutaVuelta);
  if (!ok) return false;
  uint8_t ori = ej.pose.ori;
  for (int i = 0; i < rutaVuelta.n; i++) {
    if (rutaVuelta.movimientos[i] == 'R') ori = (ori + 1) % 4;
    if (rutaVuelta.movimientos[i] == 'L') ori = (ori + 3) % 4;
  }
  int falta = (mapa.inicio.ori - ori + 4) % 4;   // 1 = R, 2 = R R, 3 = L
  const char* giros = falta == 1 ? "R" : falta == 2 ? "RR" : falta == 3 ? "L" : "";
  for (const char* g = giros; *g && rutaVuelta.n < planner::MAX_MOVIMIENTOS; g++) rutaVuelta.movimientos[rutaVuelta.n++] = *g;
  return true;
}

// Arranca el GO o la vuelta. Calibra el giroscopio: rumbo 0 = orientación actual del carro.
void recorrer(Stream& s, const char* nombre, const planner::Ruta& r, planner::Estado desde, bool volviendo) {
  if (imu::ok() && !calibrarQuieto()) {
    // si alguien lo estaba tocando, el sesgo sale mal y el carro se tuerce todo el recorrido
    s.printf("ERR el carro se movió al calibrar el giroscopio (ruido=%.0f): dejarlo quieto y %s otra vez\n",
             imu::ruidoCal(), nombre);
    return;
  }
  s.printf("OK %s %d acciones%s\n", nombre, r.n, imu::ok() ? "" : " (sin giroscopio: giros por tiempo)");
  if (volviendo) {
    s.print("RUTA");
    for (int i = 0; i < r.n; i++) s.printf(" %c", r.movimientos[i]);
    s.println();
  }
  enMeta = false;
  ej.explorando = false;
  ej.recorrido = &r;
  ej.volviendo = volviendo;
  ej.rumboObj = 0;
  ej.paredesEsperadas = ej.paredesVistas = 0;
  ej.enRuta = true;
  ej.idx = 0;
  ej.pose = desde;
  ej.tGo = millis();
  siguienteAccion();
}

// ---------- explorar: llegar a la meta sin conocer el mapa (fase 2, con la cámara) ----------
// El carro sabe el tamaño, la salida y la meta, y cree que no hay paredes (salvo el borde). En cada celda,
// antes de avanzar, le pregunta a la cámara si hay pared enfrente (y a los lados, si los ve), lo anota en
// `creencia`, vuelve a planear con BFS/A* desde donde está y da UN paso. Si aparece una pared donde pasaba la
// ruta, el plan nuevo la rodea (como un micromouse). Los movimientos son los mismos del GO.

HardwareSerial& cam = Serial1;
const unsigned long T_CAM = 1500;   // la foto son 3072 bytes a 115200 (~0.3 s); más que esto = no contestó
planner::Mapa creencia;
uint8_t conocido[planner::MAX_FILAS][planner::MAX_COLS];   // bits N E S O: lados ya vistos
uint8_t cercano[planner::MAX_FILAS][planner::MAX_COLS];    // bits N E S O: vistos desde la celda de al lado
uint8_t mirado[planner::MAX_FILAS][planner::MAX_COLS];     // bits N E S O: ya sacó foto en esa pose
// Votos por lado: la red puede equivocarse desde una pose corrida, así que gana la mayoría (empate: lo último).
// Lo que se sabe de cerca (los laterales pisaron la línea, o el carro cruzó ese lado) vale SEGURO.
uint8_t votosPared[planner::MAX_FILAS][planner::MAX_COLS][4];
uint8_t votosLibre[planner::MAX_FILAS][planner::MAX_COLS][4];
int ultFilaExp = -1, ultColExp = -1;   // celda de la pose anterior explorando (para marcar el lado cruzado)
uint8_t centrado[planner::MAX_FILAS][planner::MAX_COLS];   // bits N E S O: ya se re-centró mirando esa pared
const float ACIERTO_MIN = 0.85f;   // una salida de la red con menos acierto en validación no se usa
planner::Ruta rutaExp;
int consultasCam = 0, paredesNuevas = 0;

uint8_t imgCam[red::ANCHO * red::ALTO];
uint32_t usRed = 0, msImg = 0;

// Pide la foto 64x48 a la cámara ("IMG?" -> "IMG 64 48\n" + 3072 bytes).
bool pedirImagen(char* crudo, size_t n) {
  while (cam.available()) cam.read();
  cam.print("IMG?\n");
  unsigned long t = millis();
  size_t k = 0;
  crudo[0] = '\0';
  // cabecera
  while (millis() - t < T_CAM) {
    if (!cam.available()) {
      delay(1);
      continue;
    }
    char c = cam.read();
    if (c == '\n') {
      crudo[k] = '\0';
      int w, h;
      if (sscanf(crudo, "IMG %d %d", &w, &h) == 2 && w == red::ANCHO && h == red::ALTO) break;
      k = 0;
    } else if (c != '\r' && k < n - 1) {
      crudo[k++] = c;
    }
  }
  size_t got = 0;
  while (got < sizeof(imgCam) && millis() - t < T_CAM) {
    int a = cam.available();
    if (a <= 0) {
      delay(1);
      continue;
    }
    got += cam.readBytes(imgCam + got, min((size_t)a, sizeof(imgCam) - got));
  }
  msImg = millis() - t;
  if (got < sizeof(imgCam)) {
    snprintf(crudo, n, "imagen incompleta: %u de %u bytes en %lu ms", (unsigned)got, (unsigned)sizeof(imgCam), msImg);
    return false;
  }
  return true;
}

// Foto -> red neuronal en el S3. prob[k] > 0.5 = pared (ver red::IZQ1 ...). false si no hubo foto o red.
float probRed[red::SALIDAS];
bool consultarCamara(char* crudo, size_t n) {
  if (!red::ok()) {
    snprintf(crudo, n, "red no cargada: %s", red::error());
    return false;
  }
  if (!pedirImagen(crudo, n)) return false;
  if (!red::inferir(imgCam, probRed, usRed)) {
    snprintf(crudo, n, "la inferencia falló");
    return false;
  }
  snprintf(crudo, n, "sig izq=%.2f der=%.2f fondo=%.2f | 2adel izq=%.2f der=%.2f fondo=%.2f | foto %lu ms, red %lu us",
           probRed[0], probRed[1], probRed[2], probRed[3], probRed[4], probRed[5], msImg, (unsigned long)usRed);
  return true;
}

// Para la interfaz web (pc.demo): la foto que vio la red, en hex, en una línea "IMG 64 48 <hex>". Solo con el
// carro quieto (escribe bloqueando ~6 KB).
void mandarImagen(Stream& s) {
  static const char H[] = "0123456789abcdef";
  char buf[2 * 64 + 1];
  s.printf("IMG %d %d ", red::ANCHO, red::ALTO);
  for (size_t i = 0; i < sizeof(imgCam); i += 64) {
    size_t n = min((size_t)64, sizeof(imgCam) - i);
    for (size_t k = 0; k < n; k++) {
      buf[2 * k] = H[imgCam[i + k] >> 4];
      buf[2 * k + 1] = H[imgCam[i + k] & 15];
    }
    s.write((const uint8_t*)buf, 2 * n);
  }
  s.println();
}

// Anota un voto para el lado `ori` de la celda (y el mismo lado visto desde la vecina).
void anotar(int fila, int col, uint8_t ori, bool pared, uint8_t peso) {
  static const int8_t DF[] = {-1, 0, 1, 0}, DC[] = {0, 1, 0, -1};
  int f2 = fila + DF[ori], c2 = col + DC[ori];
  bool hayVecina = f2 >= 0 && f2 < creencia.filas && c2 >= 0 && c2 < creencia.cols;
  if (!hayVecina) pared = true;   // el borde siempre es pared
  if (pared && !creencia.hay_pared(fila, col, ori)) paredesNuevas++;
  uint8_t op = (ori + 2) % 4;
  uint8_t& vp = votosPared[fila][col][ori];
  uint8_t& vl = votosLibre[fila][col][ori];
  if (pared) vp = min(255, vp + peso);
  else vl = min(255, vl + peso);
  if (hayVecina && vp != vl) pared = vp > vl;   // mayoría; empate: lo último que vio
  if (hayVecina) {
    votosPared[f2][c2][op] = vp;
    votosLibre[f2][c2][op] = vl;
  }
  conocido[fila][col] |= 1 << ori;
  if (pared) creencia.paredes[fila][col] |= 1 << ori;
  else creencia.paredes[fila][col] &= ~(1 << ori);
  if (hayVecina) {
    conocido[f2][c2] |= 1 << op;
    if (pared) creencia.paredes[f2][c2] |= 1 << op;
    else creencia.paredes[f2][c2] &= ~(1 << op);
  }
}

// Lo que vio la red desde la pose p: paredes de la celda siguiente (k=1) y de la de 2 adelante (k=2).
// Lo de 2 adelante se ve más chico: no pisa lo que ya se vio desde más cerca.
void anotarVista(const planner::Estado& p) {
  static const int8_t DF[] = {-1, 0, 1, 0}, DC[] = {0, 1, 0, -1};
  for (int k = 1; k <= 2; k++) {
    int f = p.fila + k * DF[p.ori], c = p.col + k * DC[p.ori];
    if (f < 0 || f >= creencia.filas || c < 0 || c >= creencia.cols) break;
    const uint8_t lados[3] = {(uint8_t)((p.ori + 3) % 4), (uint8_t)((p.ori + 1) % 4), p.ori};
    for (int j = 0; j < 3; j++) {
      int salida = (k - 1) * 3 + j;
      if (red::acierto(salida) < ACIERTO_MIN) continue;
      uint8_t ori = lados[j];
      if (k == 2 && (cercano[f][c] & (1 << ori))) continue;
      anotar(f, c, ori, probRed[salida] > 0.5f);
      if (k == 1) cercano[f][c] |= 1 << ori;
    }
  }
}

void iniciarCreencia(int filas, int cols, planner::Estado inicio, int metaF, int metaC) {
  creencia.filas = filas;
  creencia.cols = cols;
  creencia.inicio = inicio;
  creencia.meta_fila = metaF;
  creencia.meta_col = metaC;
  for (int f = 0; f < filas; f++)
    for (int c = 0; c < cols; c++) {
      uint8_t p = 0, k = 0;
      if (f == 0) p |= 1;
      if (c == cols - 1) p |= 2;
      if (f == filas - 1) p |= 4;
      if (c == 0) p |= 8;
      creencia.paredes[f][c] = p;
      conocido[f][c] = p;   // el borde se sabe
      cercano[f][c] = p;
      mirado[f][c] = 0;
      centrado[f][c] = 0;
      for (int o = 0; o < 4; o++) votosPared[f][c][o] = votosLibre[f][c][o] = 0;
      (void)k;
    }
  consultasCam = paredesNuevas = 0;
  ultFilaExp = ultColExp = -1;
}

void siguienteExploracion() {
  planner::Estado& p = ej.pose;
  if (p.fila == creencia.meta_fila && p.col == creencia.meta_col) {
    detener(nullptr);
    logf("OK META explorando en %.1f s (cámara %d veces, %d paredes vistas; CREENCIA muestra el mapa)",
         (millis() - ej.tGo) / 1000.0f, consultasCam, paredesNuevas);
    return;
  }
  if (ultFilaExp >= 0 && (ultFilaExp != p.fila || ultColExp != p.col)) {
    // Llegó desde la celda vecina: ese lado está abierto seguro (el carro lo cruzó).
    for (uint8_t o = 0; o < 4; o++)
      if (p.fila + (o == 2) - (o == 0) == ultFilaExp && p.col + (o == 1) - (o == 3) == ultColExp)
        anotar(p.fila, p.col, o, false, SEGURO);
  }
  ultFilaExp = p.fila;
  ultColExp = p.col;
  if (!(mirado[p.fila][p.col] & (1 << p.ori))) {
    char crudo[160];
    if (!consultarCamara(crudo, sizeof(crudo))) {
      detener("ERR EXPLORAR: no hubo foto o red (¿cables 11/12, 5V?)");
      return;
    }
    mirado[p.fila][p.col] |= 1 << p.ori;
    consultasCam++;
    logf("# cámara en (%d,%d,%c): %s", p.fila, p.col, planner::LETRA_ORI[p.ori], crudo);
    if (cliente && cliente.connected()) mandarImagen(cliente);
    anotarVista(p);
  }
  creencia.inicio = p;
  const double cg = COSTO_GIRO_EXPLORAR;
  bool ok = planner::astar(creencia, cg, rutaExp);   // A*: BFS cuenta acciones y no mira el costo del giro
  if (!ok) {
    // Sin camino: alguna pared vista está mal. Desconfiar de las dudosas (vistas una vez, o con votos en contra;
    // no las seguras ni el borde) y volver a planear: si de verdad están, las va a ver otra vez al acercarse, y
    // si no las ve, los laterales la pisan al arrancar.
    int borradas = 0;
    for (int f = 0; f < creencia.filas; f++)
      for (int c = 0; c < creencia.cols; c++)
        for (uint8_t o = 0; o < 4; o++) {
          int f2 = f + (o == 2) - (o == 0), c2 = c + (o == 1) - (o == 3);
          bool borde = f2 < 0 || f2 >= creencia.filas || c2 < 0 || c2 >= creencia.cols;
          uint8_t vp = votosPared[f][c][o], vl = votosLibre[f][c][o];
          if (!borde && creencia.hay_pared(f, c, o) && vp < SEGURO && (vp == 1 || vl > 0)) {
            creencia.paredes[f][c] &= ~(1 << o);
            creencia.paredes[f2][c2] &= ~(1 << ((o + 2) % 4));
            borradas++;
          }
        }
    if (borradas) {
      logf("# sin camino: desconfío de %d paredes dudosas y vuelvo a planear", borradas / 2);
      ok = planner::astar(creencia, cg, rutaExp);
    }
  }
  if (!ok || rutaExp.n == 0) {
    detener("ERR EXPLORAR: con las paredes vistas no hay camino a la meta");
    return;
  }
  char plan[80];
  int k = 0;
  for (int i = 0; i < rutaExp.n && k < (int)sizeof(plan) - 3; i++) {
    plan[k++] = rutaExp.movimientos[i];
    plan[k++] = ' ';
  }
  plan[k] = '\0';
  logf("# plan (astar) desde (%d,%d,%c): %s", p.fila, p.col, planner::LETRA_ORI[p.ori], plan);
  static const int8_t DF[] = {-1, 0, 1, 0}, DC[] = {0, 1, 0, -1};
  char a = rutaExp.movimientos[0];
  bool paredEnfrente = (conocido[p.fila][p.col] & (1 << p.ori)) && creencia.hay_pared(p.fila, p.col, p.ori);
  if (a != 'F' && paredEnfrente && par.t_centrar > 0 && !(centrado[p.fila][p.col] & (1 << p.ori))) {
    centrado[p.fila][p.col] |= 1 << p.ori;   // una vez por celda y pared: después sigue el plan
    logf("# centrar contra la pared de enfrente antes de girar");
    ej.entrar(CENTRAR_ATRAS, par.t_centrar);
    return;
  }
  if (a == 'F' && !sondeoOk && par.t_centrar > 0) {
    ej.entrar(SONDEAR_ATRAS, par.t_centrar);
    return;
  }
  sondeoOk = false;
  if (cliente && cliente.connected()) imprimirCreencia(cliente);   // para la interfaz: el mapa que va armando
  if (a == 'F') {
    p.fila += DF[p.ori];
    p.col += DC[p.ori];
    logf("# paso F -> (%d,%d,%c)", p.fila, p.col, planner::LETRA_ORI[p.ori]);
    // alinear con el frontal solo si ya sabe que la celda nueva tiene pared enfrente
    bool pared = (conocido[p.fila][p.col] & (1 << p.ori)) && creencia.hay_pared(p.fila, p.col, p.ori);
    if (pared) ej.paredesEsperadas++;
    empezarAvance(1, pared);
  } else {
    int d = a == 'R' ? 1 : -1;
    p.ori = (p.ori + 4 + d) % 4;
    logf("# paso %c -> (%d,%d,%c)", a, p.fila, p.col, planner::LETRA_ORI[p.ori]);
    empezarGiro(d);
  }
}

void explorar(Stream& s, int filas, int cols, planner::Estado inicio, int metaF, int metaC) {
  if (imu::ok() && !calibrarQuieto()) {
    s.printf("ERR el carro se movió al calibrar el giroscopio (ruido=%.0f): dejarlo quieto y EXPLORAR otra vez\n",
             imu::ruidoCal());
    return;
  }
  iniciarCreencia(filas, cols, inicio, metaF, metaC);
  s.printf("OK EXPLORAR %dx%d desde (%d,%d,%c) a (%d,%d) sin conocer las paredes\n", filas, cols, inicio.fila, inicio.col,
           planner::LETRA_ORI[inicio.ori], metaF, metaC);
  enMeta = false;
  ej.explorando = true;
  ej.volviendo = false;
  ej.rumboObj = 0;
  ej.paredesEsperadas = ej.paredesVistas = 0;
  ej.enRuta = true;
  ej.pose = inicio;
  ej.tGo = millis();
  siguienteAccion();
}

// La grilla (2f+1)x(2c+1) como la de los mapas, con '?' en los lados que no vio.
void imprimirCreencia(Stream& s) {
  if (!creencia.filas) {
    s.println("ERR todavía no ha explorado");
    return;
  }
  s.printf("OK creencia %dx%d meta %d %d\n", creencia.filas, creencia.cols, creencia.meta_fila, creencia.meta_col);
  for (int r = 0; r <= 2 * creencia.filas; r++) {
    char fila[2 * planner::MAX_COLS + 2];
    int k = 0;
    for (int q = 0; q <= 2 * creencia.cols; q++) {
      char ch = '1';
      bool rImpar = r % 2, qImpar = q % 2;
      if (rImpar && qImpar) ch = '0';   // celda
      else if (rImpar || qImpar) {
        int f = (r - 1) / 2, c = (q - 1) / 2;
        uint8_t ori;
        if (rImpar) {   // lado vertical: O de la celda (r, q/2) o E de la última
          c = q / 2;
          ori = 3;
          if (c == creencia.cols) { c--; ori = 1; }
        } else {        // lado horizontal: N de la celda (r/2, c) o S de la última
          f = r / 2;
          ori = 0;
          if (f == creencia.filas) { f--; ori = 2; }
        }
        if (!(conocido[f][c] & (1 << ori))) ch = '?';
        else ch = creencia.hay_pared(f, c, ori) ? '1' : '0';
      }
      fila[k++] = ch;
    }
    fila[k] = '\0';
    s.printf("CREENCIA %s\n", fila);
  }
}

// ---------- consola: el mismo protocolo por Serial y por TCP ----------

struct Consola {
  Stream* s = nullptr;
  char linea[600];   // RECORRER trae la lista entera de movimientos
  int n = 0;
  bool recibiendoMapa = false;
  bool errorMapa = false;

  void procesar(char* l);
  void leer() {
    while (s && s->available()) {
      char c = s->read();
      if (c == '\n') {
        linea[n] = '\0';
        procesar(linea);
        n = 0;
      } else if (c != '\r' && n < (int)sizeof(linea) - 1) {
        linea[n++] = c;
      }
    }
  }
};

void Consola::procesar(char* l) {
  if (recibiendoMapa) {
    if (strcmp(l, "FIN") == 0) {
      recibiendoMapa = false;
      if (errorMapa) return;   // el error ya se informó
      planner::Mapa nuevo;
      if (!lector.terminar(nuevo)) {
        s->printf("ERR mapa: %s\n", lector.error());
        return;
      }
      mapa = nuevo;
      hayMapa = true;
      guardarMapa();
      s->printf("OK MAPA %dx%d inicio=%d,%d,%c meta=%d,%d\n", mapa.filas, mapa.cols, mapa.inicio.fila,
                mapa.inicio.col, planner::LETRA_ORI[mapa.inicio.ori], mapa.meta_fila, mapa.meta_col);
      planear(*s);
    } else if (!errorMapa && !lector.linea(l)) {
      errorMapa = true;   // se siguen leyendo líneas hasta FIN para no tomarlas como comandos
      s->printf("ERR mapa: %s\n", lector.error());
    }
    return;
  }

  char original[sizeof(linea)];
  strlcpy(original, l, sizeof(original));
  char* cmd = strtok(l, " ");
  if (!cmd) return;
  char* arg = strtok(nullptr, " ");
  for (char* p = cmd; *p; p++) *p = toupper(*p);

  if (strcmp(cmd, "RED_SSID") == 0 || strcmp(cmd, "RED_CLAVE") == 0) {
    bool esSsid = cmd[4] == 'S';
    strlcpy(esSsid ? redSsid : redClave, resto(original), esSsid ? sizeof(redSsid) : sizeof(redClave));
    prefs.putString(esSsid ? "red_ssid" : "red_clave", esSsid ? redSsid : redClave);
    s->printf("OK %s guardado (RED CONECTAR para conectarse)\n", esSsid ? "nombre" : "clave");
  } else if (strcmp(cmd, "RED") == 0) {
    if (arg && strcasecmp(arg, "CONECTAR") == 0) {
      conectarRed();
      s->println(redSsid[0] ? "OK conectando (RED para ver la IP)" : "ERR falta RED_SSID");
    } else if (arg && strcasecmp(arg, "BORRAR") == 0) {
      redSsid[0] = redClave[0] = '\0';
      prefs.remove("red_ssid");
      prefs.remove("red_clave");
      conectarRed();
      s->println("OK hotspot borrado: solo la red propia");
    } else {
      imprimirRed(*s);
    }
  } else if (strcmp(cmd, "MAPA") == 0) {
    if (ej.moviendo()) detener("# mapa nuevo: parado");
    enMeta = false;
    lector.empezar();
    recibiendoMapa = true;
    errorMapa = false;
  } else if (strcmp(cmd, "PLAN") == 0) {
    planear(*s);
  } else if (strcmp(cmd, "RUTA") == 0) {
    imprimirRuta(*s);
  } else if (strcmp(cmd, "COSTO_GIRO") == 0 && arg) {
    costoGiro = atof(arg);
    prefs.putBytes("costo_giro_d", &costoGiro, sizeof(costoGiro));
    s->printf("OK costo_giro=%g\n", costoGiro);
    if (hayMapa) planear(*s);
  } else if (strcmp(cmd, "ALGO") == 0) {
    if (arg && strcasecmp(arg, "bfs") != 0 && strcasecmp(arg, "astar") != 0) {
      s->printf("ERR algoritmo desconocido: %s (bfs o astar)\n", arg);
    } else {
      if (arg) {
        usarAstar = strcasecmp(arg, "astar") == 0;
        prefs.putBool("astar", usarAstar);
      }
      s->printf("OK algo=%s\n", usarAstar ? "astar" : "bfs");
      if (arg && hayMapa) planear(*s);
    }
  } else if (strcmp(cmd, "MOTOR") == 0 && arg) {
    char* v = strtok(nullptr, " ");
    char* t = strtok(nullptr, " ");
    bool der = toupper(arg[0]) == 'D';
    if (ej.moviendo() || motorHasta) {
      s->println("ERR ya se está moviendo (STOP primero)");
    } else if (!v || (!der && toupper(arg[0]) != 'I')) {
      s->println("ERR uso: MOTOR DER|IZQ <pwm -255..255> [ms]");
    } else {
      int pwm = constrain(atoi(v), -255, 255);
      unsigned long ms = t ? constrain(atol(t), 10, 3000) : 300;
      rumboMotor = imu::rumbo();
      if (der) motorDer(pwm); else motorIzq(pwm);
      motorHasta = millis() + ms;
      s->printf("OK MOTOR %s pwm=%d (real %d) %lums\n", der ? "DER" : "IZQ", pwm, ajustarPwm(pwm), ms);
    }
  } else if (strcmp(cmd, "STOP") == 0) {
    motorHasta = 0;
    detener(nullptr);
    s->println("OK stop");
  } else if (strcmp(cmd, "GO") == 0) {
    if (!hayRuta) {
      s->println("ERR no hay ruta (mandar el mapa primero)");
    } else if (ej.moviendo()) {
      s->println("ERR ya se está moviendo (STOP primero)");
    } else {
      recorrer(*s, "GO", ruta, mapa.inicio, false);
    }
  } else if (strcmp(cmd, "VOLVER") == 0) {
    if (ej.moviendo()) {
      s->println("ERR ya se está moviendo (STOP primero)");
    } else if (!hayMapa || !enMeta) {
      s->println("ERR VOLVER es después de un GO que llegó a la meta (si no, poner el carro en la salida a mano)");
    } else if (!planearVuelta()) {
      s->println("ERR no hay camino de la meta a la salida");
    } else {
      recorrer(*s, "VOLVER", rutaVuelta, ej.pose, true);
    }
  } else if (strcmp(cmd, "CAM") == 0) {
    char crudo[160];
    if (ej.moviendo()) s->println("ERR se está moviendo");
    else if (consultarCamara(crudo, sizeof(crudo))) {
      s->printf("OK cam %s\n", crudo);
      mandarImagen(*s);
    }
    else s->printf("ERR %s\n", crudo);
  } else if (strcmp(cmd, "EXPLORAR") == 0) {
    char* v[7] = {arg};
    int nv = arg ? 1 : 0;
    while (nv > 0 && nv < 7 && (v[nv] = strtok(nullptr, " "))) nv++;
    const char* ORI = "NESO";
    if (ej.moviendo()) {
      s->println("ERR ya se está moviendo (STOP primero)");
    } else if (nv == 7) {
      const char* o = strchr(ORI, toupper(v[4][0]));
      int fl = atoi(v[0]), cl = atoi(v[1]);
      if (!o || fl < 2 || cl < 2 || fl > planner::MAX_FILAS || cl > planner::MAX_COLS) {
        s->println("ERR uso: EXPLORAR filas cols fila col N|E|S|O meta_fila meta_col");
      } else {
        planner::Estado ini = {(int8_t)atoi(v[2]), (int8_t)atoi(v[3]), (uint8_t)(o - ORI)};
        explorar(*s, fl, cl, ini, atoi(v[5]), atoi(v[6]));
      }
    } else if (nv == 0 && hayMapa) {
      explorar(*s, mapa.filas, mapa.cols, mapa.inicio, mapa.meta_fila, mapa.meta_col);
    } else {
      s->println("ERR uso: EXPLORAR (con un mapa guardado) o EXPLORAR filas cols fila col N|E|S|O meta_fila meta_col");
    }
  } else if (strcmp(cmd, "MODELO") == 0) {
    s->printf("OK modelo %s (%s). %s\n", red::ok() ? "cargado" : "NO cargado", red::ok() ? "" : red::error(), red::notaModelo());
  } else if (strcmp(cmd, "IMG") == 0) {
    char crudo[120];
    if (ej.moviendo()) s->println("ERR se está moviendo");
    else if (!pedirImagen(crudo, sizeof(crudo))) s->printf("ERR %s\n", crudo);
    else {
      s->printf("IMG %d %d ", red::ANCHO, red::ALTO);
      for (size_t i = 0; i < sizeof(imgCam); i++) s->printf("%02x", imgCam[i]);
      s->println();
    }
  } else if (strcmp(cmd, "RECORRER") == 0) {
    // RECORRER <pausa_ms> F R L ...: como el GO (giros absolutos, se alinea con las paredes del mapa) pero con
    // los movimientos dados; después de cada uno queda quieto pausa_ms avisando "# QUIETO f c O".
    rutaFija.n = 0;
    bool malo = false;
    unsigned long p = arg ? strtoul(arg, nullptr, 10) : 0;
    for (char* t = strtok(nullptr, " "); t && rutaFija.n < planner::MAX_MOVIMIENTOS; t = strtok(nullptr, " ")) {
      char a = toupper(t[0]);
      if (a != 'F' && a != 'L' && a != 'R') malo = true;
      rutaFija.movimientos[rutaFija.n++] = a;
    }
    if (ej.moviendo()) s->println("ERR ya se está moviendo (STOP primero)");
    else if (!hayMapa) s->println("ERR falta el mapa (para saber dónde alinear)");
    else if (malo || rutaFija.n == 0) s->println("ERR uso: RECORRER <pausa_ms> F R L ...");
    else {
      pausaFoto = p;
      recorrer(*s, "RECORRER", rutaFija, mapa.inicio, false);
    }
  } else if (strcmp(cmd, "CENTRAR") == 0) {
    if (ej.moviendo()) s->println("ERR ya se está moviendo (STOP primero)");
    else {
      s->printf("OK CENTRAR (t_centrar=%d)\n", par.t_centrar);
      ej.enRuta = false;
      ej.rumboObj = imu::rumbo();   // mantener el rumbo con el que está
      ej.entrar(CENTRAR_ATRAS, par.t_centrar);
    }
  } else if (strcmp(cmd, "CREENCIA") == 0) {
    imprimirCreencia(*s);
  } else if (strcmp(cmd, "PASO") == 0 && arg) {
    enMeta = false;   // movido a mano: ya no sabe con certeza dónde está
    char a = toupper(arg[0]);
    char* n = strtok(nullptr, " ");
    if (ej.moviendo()) {
      s->println("ERR ya se está moviendo (STOP primero)");
    } else if (a == 'F' || a == 'A') {
      int celdas = a == 'A' ? 1 : (n ? max(1, atoi(n)) : 1);
      s->printf("OK PASO %c %d\n", a, celdas);
      empezarAvance(celdas, a == 'A');
    } else if (a == 'L' || a == 'R') {
      s->printf("OK PASO %c\n", a);
      empezarGiro(a == 'R' ? 1 : -1);
    } else {
      s->println("ERR uso: PASO F [n] | PASO L | PASO R | PASO A");
    }
  } else if (strcmp(cmd, "SET") == 0 && arg) {
    char* v = strtok(nullptr, " ");
    if (!v || !cambiarParametro(arg, atoi(v))) {
      s->println("ERR uso: SET <parametro> <valor>. Parámetros: GET");
    } else {
      imprimirParametros(*s);
    }
  } else if (strcmp(cmd, "GET") == 0) {
    imprimirParametros(*s);
  } else if (strcmp(cmd, "SAVE") == 0) {
    guardarParametros();
    s->println("OK parámetros guardados");
  } else if (strcmp(cmd, "SENS") == 0) {
    if (arg) {
      sensContinuo = strcasecmp(arg, "ON") == 0;
      s->printf("OK sens %s\n", sensContinuo ? "on" : "off");
    } else {
      Lectura l = leerSensores();
      s->printf("OK izq=%d cen=%d der=%d  (umbral=%d)%s%s%s\n", l.izq, l.cen, l.der, par.umbral,
                negro(l.izq) ? " IZQ" : "", negro(l.cen) ? " CEN" : "", negro(l.der) ? " DER" : "");
    }
  } else if (strcmp(cmd, "IMU") == 0) {
    if (!imu::ok()) {
      s->printf("ERR el giroscopio no responde (SDA=%d SCL=%d, VCC, GND); los giros van por tiempo\n",
                PIN_IMU_SDA, PIN_IMU_SCL);
    } else if (arg && strcasecmp(arg, "CAL") == 0) {
      if (ej.moviendo()) {
        s->println("ERR se está moviendo (STOP primero)");
      } else {
        if (imu::calibrar()) s->printf("OK imu calibrado: sesgo=%.1f ruido=%.1f rumbo=0\n", imu::sesgo(), imu::ruidoCal());
        else s->printf("ERR el carro se movió al calibrar (ruido=%.0f): sigue el sesgo anterior\n", imu::ruidoCal());
      }
    } else if (arg && strcasecmp(arg, "DIAG") == 0) {
      imu::diagnostico(*s);
    } else if (arg) {
      imuContinuo = strcasecmp(arg, "ON") == 0;
      s->printf("OK imu %s\n", imuContinuo ? "on" : "off");
    } else {
      s->printf("OK rumbo=%.1f sesgo=%.1f whoami=0x%02X imu_signo=%d\n", imu::rumbo(), imu::sesgo(),
                imu::quienSoy(), par.imu_signo);
    }
  } else if (strcmp(cmd, "BAT") == 0) {
    float mv = leerPinBat(64);
    if (arg && strcasecmp(arg, "CAL") == 0) {
      // BAT CAL <voltios medidos con el multímetro en el plug DC, con el carro quieto>
      char* v = strtok(nullptr, " ");
      int k = v && mv > 100 ? (int)lroundf(atof(v) * 1e6f / mv) : 0;
      if (k < 3000 || k > 5000) {
        s->printf("ERR uso: BAT CAL <voltios del multímetro> (el pin da %.0f mV; ¿divisor bien conectado?)\n", mv);
      } else {
        par.bat_k = k;
        s->printf("OK bat=%.2fV bat_k=%d (SAVE para guardarlo)\n", voltiosBat(mv), k);
      }
    } else {
      s->printf("OK bat=%.2fV pin=%.0fmV min_mov=%.2fV bat_k=%d factor_pwm=%.3f\n", voltiosBat(mv), mv, batMin, par.bat_k,
                factorBat());
    }
  } else if (strcmp(cmd, "INFO") == 0) {
    if (hayMapa) s->printf("OK mapa=%dx%d", mapa.filas, mapa.cols);
    else s->print("OK mapa=ninguno");
    s->printf(" algo=%s ruta=%d costo_giro=%g fase=%s imu=%s bat=%.2fV reset=%s uptime=%lus clientes_wifi=%d hotspot=%s\n",
              usarAstar ? "astar" : "bfs", hayRuta ? ruta.n : 0, costoGiro, NOMBRE_FASE[ej.fase], imu::ok() ? "ok" : "no",
              voltiosBat(leerPinBat(64)),
              nombreRazon(razonReset), millis() / 1000, WiFi.softAPgetStationNum(),
              WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "no");
  } else {
    s->printf("ERR comando desconocido: %s\n", cmd);
  }
}

Consola consolaSerial, consolaTcp;

// Una conexión nueva reemplaza a la anterior: si el PC se fue de la red sin cerrar, el carro no se entera
// (la conexión muerta puede durar minutos) y sin esto no se podría volver a conectar.
void atenderTcp() {
  if (cliente && !cliente.connected()) cliente.stop();
  WiFiClient nuevo = servidorTcp.accept();
  if (nuevo) {
    if (cliente) cliente.stop();
    cliente = nuevo;
    consolaTcp = Consola();
    consolaTcp.s = &cliente;
    cliente.printf("# agente-laberinto. reset=%s. Comandos: MAPA ... FIN, PLAN, RUTA, COSTO_GIRO <v>, ALGO [bfs|astar], GO, "
                   "VOLVER, PASO F|L|R|A, SET <p> <v>, GET, SAVE, SENS [ON|OFF], IMU [ON|OFF|CAL|DIAG], BAT [CAL <v>], "
                   "RED [CONECTAR|BORRAR], RED_SSID <nombre>, RED_CLAVE <clave>, INFO, MOTOR DER|IZQ <pwm> [ms], STOP\n",
                   nombreRazon(razonReset));
  }
  if (cliente && cliente.connected()) consolaTcp.leer();
}

// ---------- setup / loop ----------

void setup() {
#if DRIVER_DRV8833
  uint8_t pines[] = {PIN_DER_AD, PIN_DER_AT, PIN_IZQ_AD, PIN_IZQ_AT};
#else
  uint8_t pines[] = {PIN_DER_EN, PIN_IZQ_EN, PIN_DER_AD, PIN_DER_AT, PIN_IZQ_AD, PIN_IZQ_AT};
#endif
  for (uint8_t p : pines) pinMode(p, OUTPUT);
  parar();
  Serial.begin(115200);
  cam.setRxBufferSize(4096);   // la foto entera cabe en el buffer
  cam.begin(115200, SERIAL_8N1, PIN_CAM_RX, PIN_CAM_TX);
  red::iniciar();
  razonReset = esp_reset_reason();

  analogReadResolution(12);
  prefs.begin("agente", false);
  cargarParametros();
  vBat = voltiosBat(leerPinBat(64));
  // Al prender, el giroscopio tarda en estabilizarse y la primera calibración suele salir ruidosa:
  // reintentar. Si igual no queda, el GO vuelve a calibrar.
  if (imu::iniciar(PIN_IMU_SDA, PIN_IMU_SCL, &par.imu_signo)) {
    for (int i = 0; i < 3 && !imu::calibrar(); i++) delay(500);
  }
  cargarMapa();
  if (hayMapa) hayRuta = calcularRuta();
  ledEstado();

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(WIFI_SSID, WIFI_PASS);
  WiFi.setAutoReconnect(true);
  strlcpy(redSsid, prefs.getString("red_ssid", "").c_str(), sizeof(redSsid));
  strlcpy(redClave, prefs.getString("red_clave", "").c_str(), sizeof(redClave));
  conectarRed();
  // Menos potencia = picos de corriente más bajos (evita brownouts con la batería de 9V).
  WiFi.setTxPower(WIFI_POWER_8_5dBm);

  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.onStart([]() { detener(nullptr); led(40, 0, 40); });
  ArduinoOTA.begin();  // también inicia mDNS con el hostname
  servidorTcp.begin();

  consolaSerial.s = &Serial;
  Serial.printf("# agente listo en %s:23  reset=%s  mapa=%s  imu=%s\n", WiFi.softAPIP().toString().c_str(),
                nombreRazon(razonReset), hayMapa ? "guardado" : "ninguno", imu::ok() ? "ok" : "no");
}

void loop() {
  if (motorHasta && (long)(millis() - motorHasta) >= 0) {   // fin de un MOTOR de prueba
    parar();
    motorHasta = 0;
    logf("# fin MOTOR: rumbo %.1f -> %.1f (+ = giró a la derecha)", rumboMotor, imu::rumbo());
  }
  ArduinoOTA.handle();
  atenderTcp();
  consolaSerial.leer();
  atenderEjecutor();
  atenderBateria();
  if (imu::seCayo()) logf("# ERR el giroscopio dejó de responder (¿cable suelto?): giros por tiempo");
  uint8_t pwr;
  if (imu::seReinicio(pwr))
    logf("# ERR el giroscopio se reinició (PWR_MGMT_1=0x%02X, ¿caída de voltaje?) en fase=%s der=%d izq=%d: reconfigurado",
         pwr, NOMBRE_FASE[ej.fase], ultDer, ultIzq);
  atenderRed();

  if ((sensContinuo || imuContinuo) && millis() - ultimoSens >= 200) {
    ultimoSens = millis();
    if (sensContinuo) {
      Lectura l = leerSensores();
      logf("izq=%d cen=%d der=%d", l.izq, l.cen, l.der);
    }
    if (imuContinuo) logf("rumbo=%.1f", imu::rumbo());
  }
}
