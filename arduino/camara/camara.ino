// Cámara del agente (ESP32-CAM AI-Thinker + OV2640). Va en un mástil, inclinada hacia adelante lo más que da, y
// mira las 2 celdas de adelante (la línea de enfrente de su propia celda queda bajo la nariz del carro: no la ve).
// Lo que usa el carro es IMG? (la foto de 64x48 para la red neuronal del S3, ver docs/FASE2_CAMARA.md).
// PAREDES? es el método anterior, sin red: rectángulos fijos (ROI) con el carro quieto en el centro de la celda.
//
// UART con el ESP32-S3 (115200). El S3 manda "PAREDES?" y la cámara responde:
//   PAREDES <izq> <der> <fondo>  # izq=<%> der=<%> fondo=<%> umbral=<%>     (1 = pared)
// El mismo comando funciona por el USB del MB, para probar.
// Para la red neuronal (corre en el S3, con ESP-NN): el S3 manda "IMG?" y la cámara responde
//   IMG 64 48\n + 3072 bytes (grises, 64x48: promedio de bloques de 5x5 de la foto QVGA) + \n
// http://<ip>/mini devuelve la misma imagen como PGM (para juntar las fotos de entrenamiento).
//
// Wi-Fi: se une a la red del carro agente-laberinto con IP fija 192.168.4.50 (ver atenderRed). Si no la
// encuentra, prende su red propia agente-cam (clave laberinto2026) en 192.168.5.1. Comandos por el USB o el UART:
//   RED               estado e IP; RED CONECTAR vuelve a buscar el carro; RED BORRAR olvida el hotspot
//   RED_SSID <nombre> / RED_CLAVE <clave>   hotspot de respaldo (en Preferences, no en el código: el repo es público)
// Con la red del carro las direcciones son:
//   http://192.168.4.50/                             visor en vivo: video, ROI arrastrables, umbral, flash
//   http://192.168.4.50:81/stream                    video MJPEG (un visor a la vez)
//   http://192.168.4.50/estado                       JSON con ROI, % oscuro, pared/libre, fps
//   http://192.168.4.50/foto                         foto en grises con las 4 ROI dibujadas
//   http://192.168.4.50/medir                        lo mismo que PAREDES?
//   http://192.168.4.50/roi?i=0&x=20&y=40&w=60&h=120 mueve la ROI i (0 izq, 1 der, 2 fondo); se guarda
// En agente-cam, lo mismo en 192.168.5.1.
// OTA: después de la primera subida por el MB, se sube por Wi-Fi (puerto de red "agente-cam", clave laberinto2026).
//   http://192.168.4.50/umbral?v=25                  % de píxeles oscuros para decir "pared"; se guarda
//
// Placa en el IDE: "AI Thinker ESP32-CAM" (PSRAM enabled). Se programa montada en el MB.
// En el carro va SIN el MB, con 4 cables:
//   5V y GND del MP1584 (OUT+ y OUT−); GPIO14 (TX) -> GPIO11 del S3; GPIO13 (RX) <- GPIO12 del S3.
// La foto: arriba = lejos (adelante), lado ancho = izquierda-derecha del carro.

#include "esp_camera.h"
#include "img_converters.h"
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <ArduinoOTA.h>
#include "esp_http_server.h"
#include "visor.h"

const char* WIFI_SSID = "agente-laberinto";
const char* WIFI_PASS = "laberinto2026";
const IPAddress IP_CAM(192, 168, 4, 50), GATEWAY(192, 168, 4, 1), MASCARA(255, 255, 255, 0);
const int PIN_RX_S3 = 13, PIN_TX_S3 = 14;   // no usar 16/17: son de la PSRAM en esta placa
const int PIN_FLASH = 4;                    // LED blanco grande
char redSsid[33] = "";
char redClave[65] = "";

struct Roi {
  int x, y, w, h;
};
// QVGA = 320x240. Valores de arranque: se calibran con /foto y /roi sobre la imagen real.
const int N_ROI = 3;
Roi rois[N_ROI] = {{20, 40, 60, 120}, {240, 40, 60, 120}, {110, 10, 100, 40}};
const char* NOMBRE_ROI[] = {"izq", "der", "fondo"};
int umbral = 25;   // % de píxeles oscuros dentro de la ROI para decir que hay pared

WebServer web(80);
Preferences prefs;
HardwareSerial s3(2);
bool hayCamara = false;
volatile uint32_t framesVideo = 0;   // frames enviados por /stream (para los fps)
float fps = 0;

bool iniciarCamara() {
  camera_config_t c = {};
  c.pin_pwdn = 32;
  c.pin_reset = -1;
  c.pin_xclk = 0;
  c.pin_sccb_sda = 26;
  c.pin_sccb_scl = 27;
  c.pin_d7 = 35;
  c.pin_d6 = 34;
  c.pin_d5 = 39;
  c.pin_d4 = 36;
  c.pin_d3 = 21;
  c.pin_d2 = 19;
  c.pin_d1 = 18;
  c.pin_d0 = 5;
  c.pin_vsync = 25;
  c.pin_href = 23;
  c.pin_pclk = 22;
  c.xclk_freq_hz = 20000000;
  c.ledc_timer = LEDC_TIMER_0;
  c.ledc_channel = LEDC_CHANNEL_0;
  c.pixel_format = PIXFORMAT_GRAYSCALE;
  c.frame_size = FRAMESIZE_QVGA;
  c.fb_count = 2;   // dos buffers: el video y las mediciones pueden tener uno cada uno
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;
  return esp_camera_init(&c) == ESP_OK;
}

// Por si el frame que hay es de hace rato: se bota y se toma el siguiente.
camera_fb_t* foto() {
  camera_fb_t* fb = esp_camera_fb_get();
  if (fb) esp_camera_fb_return(fb);
  return esp_camera_fb_get();
}

// % de píxeles oscuros en cada ROI. "Oscuro" = menos del 60% del brillo promedio de la foto,
// así aguanta cambios de luz sin recalibrar.
void medir(camera_fb_t* fb, int pct[N_ROI]) {
  const uint8_t* p = fb->buf;
  int w = fb->width, h = fb->height;
  long suma = 0;
  for (int i = 0; i < w * h; i++) suma += p[i];
  int corte = suma / (w * h) * 6 / 10;
  for (int r = 0; r < N_ROI; r++) {
    const Roi& q = rois[r];
    int oscuros = 0, total = 0;
    for (int y = max(0, q.y); y < min(h, q.y + q.h); y++) {
      for (int x = max(0, q.x); x < min(w, q.x + q.w); x++) {
        total++;
        if (p[y * w + x] < corte) oscuros++;
      }
    }
    pct[r] = total ? oscuros * 100 / total : 0;
  }
}

// La foto QVGA (320x240) reducida a 64x48 promediando bloques de 5x5: la entrada de la red neuronal.
const int MINI_W = 64, MINI_H = 48;
bool mini(uint8_t* out) {
  camera_fb_t* fb = hayCamara ? foto() : nullptr;
  if (!fb) return false;
  int w = fb->width;
  for (int y = 0; y < MINI_H; y++)
    for (int x = 0; x < MINI_W; x++) {
      int suma = 0;
      for (int dy = 0; dy < 5; dy++)
        for (int dx = 0; dx < 5; dx++) suma += fb->buf[(y * 5 + dy) * w + x * 5 + dx];
      out[y * MINI_W + x] = suma / 25;
    }
  esp_camera_fb_return(fb);
  return true;
}

void webMini() {
  static uint8_t img[MINI_W * MINI_H];
  if (!mini(img)) {
    web.send(500, "text/plain", "ERR camara");
    return;
  }
  char cab[24];
  int n = snprintf(cab, sizeof(cab), "P5\n%d %d\n255\n", MINI_W, MINI_H);
  web.sendHeader("Cache-Control", "no-store");
  web.setContentLength(n + sizeof(img));
  web.send(200, "image/x-portable-graymap", "");
  web.sendContent(cab, n);
  web.sendContent((const char*)img, sizeof(img));
}

String respuesta() {
  if (!hayCamara) return "ERR camara no inicio";
  camera_fb_t* fb = foto();
  if (!fb) return "ERR camara sin foto";
  int pct[N_ROI];
  medir(fb, pct);
  esp_camera_fb_return(fb);
  char buf[112];
  snprintf(buf, sizeof(buf), "PAREDES %d %d %d  # izq=%d%% der=%d%% fondo=%d%% umbral=%d%%",
           pct[0] >= umbral, pct[1] >= umbral, pct[2] >= umbral, pct[0], pct[1], pct[2], umbral);
  return buf;
}

// Bordes punteados blanco/negro para que se vean sobre papel blanco y sobre la línea.
void dibujarRois(camera_fb_t* fb) {
  int w = fb->width, h = fb->height;
  auto px = [&](int x, int y) {
    if (x >= 0 && x < w && y >= 0 && y < h) fb->buf[y * w + x] = ((x + y) / 3) % 2 ? 255 : 0;
  };
  for (const Roi& q : rois) {
    for (int x = q.x; x < q.x + q.w; x++) {
      px(x, q.y);
      px(x, q.y + q.h - 1);
    }
    for (int y = q.y; y < q.y + q.h; y++) {
      px(q.x, y);
      px(q.x + q.w - 1, y);
    }
  }
}

void webFoto() {
  camera_fb_t* fb = hayCamara ? foto() : nullptr;
  if (!fb) {
    web.send(500, "text/plain", "ERR camara");
    return;
  }
  dibujarRois(fb);
  uint8_t* jpg = nullptr;
  size_t len = 0;
  bool ok = frame2jpg(fb, 85, &jpg, &len);
  esp_camera_fb_return(fb);
  if (!ok) {
    web.send(500, "text/plain", "ERR jpg");
    return;
  }
  web.sendHeader("Cache-Control", "no-store");
  web.send_P(200, "image/jpeg", (const char*)jpg, len);
  free(jpg);
}

void webRoi() {
  int i = web.hasArg("i") ? web.arg("i").toInt() : -1;
  if (i < 0 || i >= N_ROI) {
    web.send(400, "text/plain", "uso: /roi?i=0..2&x=&y=&w=&h=  (0 izq, 1 der, 2 fondo)");
    return;
  }
  Roi& q = rois[i];
  if (web.hasArg("x")) q.x = web.arg("x").toInt();
  if (web.hasArg("y")) q.y = web.arg("y").toInt();
  if (web.hasArg("w")) q.w = web.arg("w").toInt();
  if (web.hasArg("h")) q.h = web.arg("h").toInt();
  prefs.putBytes("rois", rois, sizeof(rois));
  web.send(200, "text/plain",
           String("OK roi ") + NOMBRE_ROI[i] + " x=" + q.x + " y=" + q.y + " w=" + q.w + " h=" + q.h);
}

void webUmbral() {
  if (web.hasArg("v")) {
    umbral = web.arg("v").toInt();
    prefs.putInt("umbral", umbral);
  }
  web.send(200, "text/plain", String("OK umbral=") + umbral + "%");
}

void webEstado() {
  int pct[N_ROI] = {0};
  bool ok = false;
  if (hayCamara) {
    camera_fb_t* fb = foto();
    if (fb) {
      medir(fb, pct);
      esp_camera_fb_return(fb);
      ok = true;
    }
  }
  String j = String("{\"camara\":") + (ok ? "true" : "false") + ",\"umbral\":" + umbral + ",\"fps\":" + String(fps, 1) +
             ",\"rssi\":" + (WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0) + ",\"red\":\"" + nombreRed() +
             "\",\"ip\":\"" + ipActual() + "\",\"flash\":" + (digitalRead(PIN_FLASH) ? "true" : "false") + ",\"rois\":[";
  for (int r = 0; r < N_ROI; r++) {
    const Roi& q = rois[r];
    j += String(r ? "," : "") + "{\"n\":\"" + NOMBRE_ROI[r] + "\",\"x\":" + q.x + ",\"y\":" + q.y + ",\"w\":" + q.w +
         ",\"h\":" + q.h + ",\"pct\":" + pct[r] + ",\"pared\":" + (pct[r] >= umbral ? 1 : 0) + "}";
  }
  j += "]}";
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", j);
}

// Video MJPEG en el puerto 81, con su propia tarea (esp_http_server): mientras alguien lo ve, el
// WebServer del puerto 80 y el UART con el S3 siguen atendiendo. Un solo visor a la vez.
#define LIMITE "frameagentecam"

esp_err_t videoHandler(httpd_req_t* req) {
  if (!hayCamara) return httpd_resp_send_500(req);
  httpd_resp_set_type(req, "multipart/x-mixed-replace;boundary=" LIMITE);
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  char cab[96];
  while (true) {
    camera_fb_t* fb = esp_camera_fb_get();
    if (!fb) return ESP_FAIL;
    uint8_t* jpg = nullptr;
    size_t len = 0;
    bool ok = frame2jpg(fb, 60, &jpg, &len);
    esp_camera_fb_return(fb);
    if (!ok) return ESP_FAIL;
    int n = snprintf(cab, sizeof(cab), "\r\n--" LIMITE "\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
                     (unsigned)len);
    esp_err_t r = httpd_resp_send_chunk(req, cab, n);
    if (r == ESP_OK) r = httpd_resp_send_chunk(req, (const char*)jpg, len);
    free(jpg);
    if (r != ESP_OK) return ESP_OK;   // el visor se fue
    framesVideo++;
  }
}

void iniciarVideo() {
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.server_port = 81;
  cfg.ctrl_port = 32769;
  cfg.stack_size = 8192;
  cfg.max_open_sockets = 3;
  cfg.lru_purge_enable = true;
  httpd_handle_t h = nullptr;
  if (httpd_start(&h, &cfg) != ESP_OK) {
    Serial.println("# ERR no inicio el servidor de video");
    return;
  }
  httpd_uri_t u = {};
  u.uri = "/stream";
  u.method = HTTP_GET;
  u.handler = videoHandler;
  httpd_register_uri_handler(h, &u);
}

// ---------- Wi-Fi: la red del carro; la propia solo si no la hay ----------
// 1. agente-laberinto (la red del carro) con IP fija 192.168.4.50. Es la normal.
// 2. Si no está y hay un hotspot guardado (RED_SSID / RED_CLAVE), el hotspot por DHCP.
// 3. Si tampoco, prende su red propia agente-cam en 192.168.5.1 (OTRO rango: si fuera 192.168.4.x como la del
//    carro, la cámara no sabría por cuál contestar) y cada minuto vuelve a buscar el carro.
// La red propia se apaga apenas se conecta a otra, para no tener dos redes a la vez.
const unsigned long T_BUSCAR_RED = 20000, T_REINTENTO = 60000;
const IPAddress IP_PROPIA(192, 168, 5, 1), MASCARA_PROPIA(255, 255, 255, 0);
enum { SIN_RED, BUSCA_CARRO, BUSCA_HOTSPOT, EN_CARRO, EN_HOTSPOT } estadoRed = SIN_RED;
unsigned long tBuscarRed = 0;
bool redPropia = false;

void prenderPropia(bool si) {
  if (si == redPropia) return;
  redPropia = si;
  if (si) {
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAPConfig(IP_PROPIA, IP_PROPIA, MASCARA_PROPIA);
    WiFi.softAP("agente-cam", WIFI_PASS);
  } else {
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
  }
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
}

void buscarCarro() {
  WiFi.disconnect(false, false);
  WiFi.config(IP_CAM, GATEWAY, MASCARA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  estadoRed = BUSCA_CARRO;
  tBuscarRed = millis();
}

void buscarHotspot() {
  WiFi.disconnect(false, false);
  WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);   // DHCP en el hotspot
  WiFi.begin(redSsid, redClave);
  estadoRed = BUSCA_HOTSPOT;
  tBuscarRed = millis();
}

void conectarRed() { buscarCarro(); }

const char* nombreRed() {
  return estadoRed == EN_HOTSPOT ? redSsid : estadoRed == EN_CARRO ? WIFI_SSID : redPropia ? "agente-cam" : "(buscando)";
}

String ipActual() {
  return WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : redPropia ? WiFi.softAPIP().toString() : String("-");
}

void atenderRed() {
  bool conectada = WiFi.status() == WL_CONNECTED;
  bool buscando = estadoRed == BUSCA_CARRO || estadoRed == BUSCA_HOTSPOT;
  if (conectada && buscando) {
    estadoRed = estadoRed == BUSCA_HOTSPOT ? EN_HOTSPOT : EN_CARRO;
    prenderPropia(false);
    Serial.printf("# conectada a %s: visor en http://%s/\n", nombreRed(), WiFi.localIP().toString().c_str());
  } else if (!conectada && (estadoRed == EN_CARRO || estadoRed == EN_HOTSPOT)) {
    Serial.printf("# se perdió %s: la busco de nuevo\n", nombreRed());
    estadoRed = estadoRed == EN_HOTSPOT ? BUSCA_HOTSPOT : BUSCA_CARRO;   // autoReconnect la busca
    tBuscarRed = millis();
  } else if (buscando && millis() - tBuscarRed > T_BUSCAR_RED) {
    if (estadoRed == BUSCA_CARRO && redSsid[0]) {
      Serial.printf("# no encontré %s: pruebo el hotspot %s\n", WIFI_SSID, redSsid);
      buscarHotspot();
    } else {
      WiFi.disconnect(false, false);
      estadoRed = SIN_RED;
      tBuscarRed = millis();
      prenderPropia(true);
      Serial.printf("# no encontré %s: red propia agente-cam, visor en http://%s/ (reintenta cada minuto)\n", WIFI_SSID,
                    WiFi.softAPIP().toString().c_str());
    }
  } else if (estadoRed == SIN_RED && millis() - tBuscarRed > T_REINTENTO && WiFi.softAPgetStationNum() == 0) {
    buscarCarro();   // nadie usa la red propia: ver si ya prendieron el carro
  }
}

void imprimirRed(Stream& s) {
  s.printf("OK red=%s ip=%s hotspot_guardado=%s propia=%s\n", nombreRed(), ipActual().c_str(),
           redSsid[0] ? redSsid : "(ninguno)", redPropia ? "prendida 192.168.5.1" : "apagada");
}

// El resto de la línea después del comando (el nombre del hotspot puede tener espacios).
String resto(const String& linea) {
  int i = linea.indexOf(' ');
  if (i < 0) return "";
  String r = linea.substring(i + 1);
  r.trim();
  return r;
}

void comando(Stream& s, const String& linea) {
  String cmd = linea;
  int esp = cmd.indexOf(' ');
  if (esp >= 0) cmd = cmd.substring(0, esp);
  cmd.toUpperCase();
  String arg = resto(linea);
  if (cmd == "PAREDES?") {
    s.println(respuesta());
  } else if (cmd == "IMG?") {
    static uint8_t img[MINI_W * MINI_H];
    if (!mini(img)) {
      s.println("ERR camara sin foto");
    } else {
      s.printf("IMG %d %d\n", MINI_W, MINI_H);
      s.write(img, sizeof(img));
      s.print("\n");
    }
  } else if (cmd == "RED_SSID" || cmd == "RED_CLAVE") {
    bool esSsid = cmd == "RED_SSID";
    strlcpy(esSsid ? redSsid : redClave, arg.c_str(), esSsid ? sizeof(redSsid) : sizeof(redClave));
    prefs.putString(esSsid ? "red_ssid" : "red_clave", esSsid ? redSsid : redClave);
    s.printf("OK %s guardado (RED CONECTAR para conectarse)\n", esSsid ? "nombre" : "clave");
  } else if (cmd == "RED") {
    if (arg.equalsIgnoreCase("CONECTAR")) {
      conectarRed();
      s.println("OK busco la red del carro (RED para ver la IP)");
    } else if (arg.equalsIgnoreCase("BORRAR")) {
      redSsid[0] = redClave[0] = '\0';
      prefs.remove("red_ssid");
      prefs.remove("red_clave");
      conectarRed();
      s.println("OK hotspot borrado");
    } else {
      imprimirRed(s);
    }
  } else if (linea.length()) {
    s.println("ERR comando desconocido (PAREDES?, IMG?, RED, RED_SSID, RED_CLAVE)");
  }
}

// Lee líneas de un puerto y contesta por el mismo.
void atender(Stream& s, String& linea) {
  while (s.available()) {
    char c = s.read();
    if (c == '\n') {
      linea.trim();
      comando(s, linea);
      linea = "";
    } else if (linea.length() < 120) {
      linea += c;
    }
  }
}

void setup() {
  pinMode(PIN_FLASH, OUTPUT);
  digitalWrite(PIN_FLASH, LOW);
  Serial.begin(115200);
  s3.begin(115200, SERIAL_8N1, PIN_RX_S3, PIN_TX_S3);

  prefs.begin("camara3", false);   // "camara3": ROI de la versión que mira al frente
  if (prefs.getBytesLength("rois") == sizeof(rois)) prefs.getBytes("rois", rois, sizeof(rois));
  umbral = prefs.getInt("umbral", umbral);

  hayCamara = iniciarCamara();
  Serial.printf("# camara %s\n", hayCamara ? "OK" : "NO INICIO (revisar el flex de la OV2640)");
  if (hayCamara) {
    sensor_t* sen = esp_camera_sensor_get();
    Serial.printf("# sensor PID=0x%02X (0x26 = OV2640)\n", sen->id.PID);
  }

  strlcpy(redSsid, prefs.getString("red_ssid", "").c_str(), sizeof(redSsid));
  strlcpy(redClave, prefs.getString("red_clave", "").c_str(), sizeof(redClave));
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);   // sin ahorro de energía: con él responde con 0.5 s de retraso y se pierde ARP en el hotspot
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // picos de corriente más bajos
  conectarRed();

  web.on("/", []() { web.send_P(200, "text/html", PAGINA_VISOR); });
  web.on("/estado", webEstado);
  web.on("/flash", []() {
    digitalWrite(PIN_FLASH, web.arg("v").toInt() ? HIGH : LOW);
    web.send(200, "text/plain", digitalRead(PIN_FLASH) ? "OK flash on" : "OK flash off");
  });
  web.on("/foto", webFoto);
  web.on("/mini", webMini);
  web.on("/medir", []() { web.send(200, "text/plain", respuesta()); });
  web.on("/roi", webRoi);
  web.on("/umbral", webUmbral);
  web.begin();
  if (hayCamara) iniciarVideo();

  ArduinoOTA.setHostname("agente-cam");
  ArduinoOTA.setPassword("laberinto2026");
  ArduinoOTA.begin();
  Serial.printf("# lista. Buscando %s (192.168.4.50); si no está, red propia agente-cam en 192.168.5.1\n", WIFI_SSID);
}

String lineaS3, lineaUsb;

void loop() {
  atenderRed();
  ArduinoOTA.handle();
  static uint32_t tFps = 0, framesAntes = 0;
  if (millis() - tFps >= 1000) {
    uint32_t f = framesVideo;
    fps = (f - framesAntes) * 1000.0f / (millis() - tFps);
    framesAntes = f;
    tFps = millis();
  }
  web.handleClient();
  atender(s3, lineaS3);
  atender(Serial, lineaUsb);
}
