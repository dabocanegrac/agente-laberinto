// Cámara del agente (ESP32-CAM AI-Thinker + OV2640). Va en un mástil, inclinada hacia adelante, y mira la
// celda SIGUIENTE: su pared izquierda, su pared derecha y la línea del fondo. Así el carro conoce las
// paredes de una celda antes de entrar a ella.
// Solo mide con el carro quieto en el centro de una celda: las líneas caen siempre en los mismos píxeles
// (aunque la imagen esté en perspectiva), así que bastan rectángulos fijos.
//
// UART con el ESP32-S3 (115200). El S3 manda "PAREDES?" y la cámara responde:
//   PAREDES <izq> <der> <fondo>  # izq=<%> der=<%> fondo=<%> umbral=<%>     (1 = pared)
// El mismo comando funciona por el USB del MB, para probar.
//
// Calibración por Wi-Fi: se conecta a la red agente-laberinto con IP fija 192.168.4.50.
//   http://192.168.4.50/                             visor en vivo: video, ROI arrastrables, umbral, flash
//   http://192.168.4.50:81/stream                    video MJPEG (un visor a la vez)
//   http://192.168.4.50/estado                       JSON con ROI, % oscuro, pared/libre, fps
//   http://192.168.4.50/foto                         foto en grises con las 4 ROI dibujadas
//   http://192.168.4.50/medir                        lo mismo que PAREDES?
//   http://192.168.4.50/roi?i=0&x=20&y=40&w=60&h=120 mueve la ROI i (0 izq, 1 der, 2 fondo); se guarda
// Sin el carro: si en 10 s no encuentra agente-laberinto, crea su propia red "agente-cam" (clave
// laberinto2026) y el visor queda en http://192.168.4.1/. Para volver a buscar el carro, reiniciarla.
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
             ",\"rssi\":" + (WiFi.getMode() == WIFI_AP ? 0 : WiFi.RSSI()) + ",\"flash\":" + (digitalRead(PIN_FLASH) ? "true" : "false") + ",\"rois\":[";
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

// Lee líneas de un puerto y contesta PAREDES? por el mismo.
void atender(Stream& s, String& linea) {
  while (s.available()) {
    char c = s.read();
    if (c == '\n') {
      linea.trim();
      if (linea.equalsIgnoreCase("PAREDES?")) s.println(respuesta());
      else if (linea.length()) s.println("ERR comando desconocido (solo PAREDES?)");
      linea = "";
    } else if (linea.length() < 32) {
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

  WiFi.mode(WIFI_STA);
  WiFi.config(IP_CAM, GATEWAY, MASCARA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // picos de corriente más bajos

  web.on("/", []() { web.send_P(200, "text/html", PAGINA_VISOR); });
  web.on("/estado", webEstado);
  web.on("/flash", []() {
    digitalWrite(PIN_FLASH, web.arg("v").toInt() ? HIGH : LOW);
    web.send(200, "text/plain", digitalRead(PIN_FLASH) ? "OK flash on" : "OK flash off");
  });
  web.on("/foto", webFoto);
  web.on("/medir", []() { web.send(200, "text/plain", respuesta()); });
  web.on("/roi", webRoi);
  web.on("/umbral", webUmbral);
  web.begin();
  if (hayCamara) iniciarVideo();

  ArduinoOTA.setHostname("agente-cam");
  ArduinoOTA.setPassword("laberinto2026");   // begin() en el loop, cuando ya hay Wi-Fi
  Serial.println("# lista. Visor en http://192.168.4.50/ (conectado a agente-laberinto)");
}

String lineaS3, lineaUsb;

bool otaListo = false;

void loop() {
  if (!otaListo && WiFi.status() == WL_CONNECTED) {
    ArduinoOTA.begin();
    otaListo = true;
    Serial.println("# Wi-Fi conectado: OTA listo (agente-cam / 192.168.4.50)");
  }
  if (!otaListo && millis() > 10000) {   // no está la red del carro: red propia
    WiFi.disconnect(true);
    WiFi.mode(WIFI_AP);
    WiFi.softAP("agente-cam", WIFI_PASS);
    WiFi.setTxPower(WIFI_POWER_8_5dBm);
    ArduinoOTA.begin();
    otaListo = true;
    Serial.printf("# no encontré %s: red propia agente-cam (clave %s), visor en http://%s/\n", WIFI_SSID, WIFI_PASS,
                  WiFi.softAPIP().toString().c_str());
  }
  if (otaListo) ArduinoOTA.handle();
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
