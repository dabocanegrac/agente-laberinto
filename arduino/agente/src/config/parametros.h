#pragma once

// Parámetros del ejecutor. Se recalibran en el sitio sin recompilar: SET <nombre> <valor>, GET, SAVE
// (SAVE los guarda en Preferences; al reiniciar se cargan los guardados).
// Valores por defecto: calibrados el 13/12/2026 con el DRV8833 y el pack 2S de 18650 (7,3 V, compensado a
// v_ref), en el impreso de prueba (celda de 22 cm, cinta aislante sobre las líneas). Ruta A en 17,5 s y ruta B
// en ~22 s, sin pulsos. Con otra celda u otro piso hay que recalibrar t_celda y pwm_aprox (docs/HANDOFF.md).

struct Parametros {
  int t_celda   = 301;  // ms por celda (a pwm); 373 sin la cámara (13/12)
  // ms que se suman UNA vez por avance: un avance de n celdas dura n * t_celda + t_arranque (mínimo 50 ms).
  // Negativo = descuenta lo que sigue deslizando al frenar. Con la cámara encima (14/12, t_freno 250): 1 celda
  // = 21 cm y 2 = 44 cm con t_celda 301 y t_arranque 65 (antes, sin cámara: 373 y 0).
  int t_arranque = 65;
  int giro_comp = 0;    // % que se le baja a la rueda derecha al girar en el sitio (es más fuerte: el carro se corría)
  int t_centrar = 0;    // EXPLORAR, experimental (0 = apagado): ms que retrocede antes de tantear la línea de
                        // enfrente con los laterales (centrar antes de girar y tantear antes de avanzar). Con 250
                        // centra bien contra una pared, pero con el carro torcido los laterales dan falsos positivos.
  int t_volver  = 150;  // ms que retrocede despacio después de centrar (se pasa ~3 cm al frenar)
  int t_giro    = 900;  // ms para girar 90° sin giroscopio; con giroscopio, 3 x t_giro es el límite de un giro
  int pwm       = 168;  // PWM de avance (0-255)
  int pwm_giro  = 154;  // PWM con que arranca el giro y de los pulsos de corrección
  int comp      = 0;    // se suma a la rueda derecha y se resta a la izquierda (si se desvía sin líneas)
  int kp        = 50;   // PWM que se le quita a una rueda cuando un sensor lateral pisa una línea (solo si
                        // lat_grados = 0 o no hay giroscopio)
  // Corrección lateral con memoria (13/12/2026). Los laterales van a 8 cm del centro y 11 cm adelante del eje:
  // solo ven la línea con el carro corrido 2-4 cm; más allá la cruzan y vuelven a ver blanco. Cuando uno ve
  // negro, el rumbo objetivo se desvía lat_grados hacia el otro lado y se mantiene t_lat ms después de la última
  // vez que lo vio, aunque el sensor ya esté en blanco; en la última celda antes de una pared no se usa (llegaría
  // en diagonal). 0 = como antes (kp mientras pisa la línea).
  int lat_grados = 6;
  int t_lat      = 300;
  int umbral    = 100;  // escala 0-1000: > umbral = negro (blanco ~35-76, cinta aislante ~750-960)
  int t_alinear = 0;    // ms que sigue avanzando después de que el frontal ve la línea de enfrente
  int t_freno   = 250;  // ms de freno en corto al final de cada movimiento (80 sin la cámara; con el peso seguía rodando)
  int pausa     = 300;  // ms quieto entre movimientos (y antes de medir el giro para los pulsos); >= t_freno
  int pwm_freno = 0;    // contramarcha durante t_freno; 0 = freno en corto (firme con el DRV8833, débil con el L298N)
  int pwm_aprox = 140;  // PWM en la última celda antes de una pared: el eje para a ~11 cm de la cinta, así al girar
                        // el lateral queda adentro de esa línea (115 queda corto y se tuerce; 150 → 10 cm; 168 → 8 cm)
  int pwm_min   = 112;  // PWM mínimo de una rueda al avanzar: debajo, los N20 se paran (zona muerta)
  int t_buscar  = 1200; // ms que sigue buscando la pared si no la vio en el tiempo del tramo
  int perdido   = 1;    // si no ve una pared que el mapa dice que está: 1 = parar con ERR, 0 = seguir la ruta
  // Giroscopio (si no responde, los giros vuelven a ser por tiempo con t_giro)
  // grados antes de los 90° en que corta el giro: compensa la inercia (con el control de velocidad es pareja)
  int giro_antic_r = 2;
  int giro_antic_l = 1;
  // Al mismo PWM la velocidad de giro cambia con el pack y el piso (105-300 °/s) y con ella la inercia al cortar.
  // Por eso el giro se controla por velocidad: giro_vel °/s, que bajan a giro_vel_min en los últimos giro_lento
  // grados; el PWM lo pone un PI (arranca en pwm_giro y puede ir en reversa para frenar).
  // Giros lentos (~1,5 s): ±0,7° sin pulsos. Con 120/50/60 tardan ~0,9 s pero quedan a ±2,5°.
  int giro_vel     = 70;
  int giro_vel_min = 30;
  int giro_lento   = 70;
  int kp_giro      = 6;   // PWM por cada 10 °/s de error de velocidad
  int ki_giro      = 10;  // PWM por segundo por cada °/s de error
  int giro_tol  = 3;    // si al terminar el giro el error es mayor, corrige con pulsos cortos (con 1-2 oscilan)
  int t_pulso   = 40;   // ms de cada pulso de corrección (a pwm_giro)
  int kr        = 8;    // PWM por grado de desvío del rumbo al avanzar (0 = no corregir con el giroscopio)
  int imu_signo = 1;    // 1 = chip hacia arriba; -1 si quedó boca abajo (el rumbo crece al revés)
  int bat_k     = 3435; // V_bat = V_pin * bat_k / 1000 (divisor 24k/10k); lo ajusta BAT CAL <voltios>
  // Compensación por batería: todo PWM se escala por (v_ref - v_caida) / (V_bat - v_caida), así el motor recibe
  // en promedio lo mismo que con el pack en v_ref y t_celda no depende de la carga. En centésimas de voltio.
  int v_ref     = 735;  // pack con que se calibró (7.35 V); 0 = sin compensación
  int v_caida   = 30;   // lo que se come el driver: ~2 V el L298N (200), ~0.3 V el DRV8833 o TB6612 (30)
  // Voltaje máximo en promedio para los motores (N20 de 6 V), en centésimas. Con el DRV8833 el motor recibe casi
  // todo el pack (8.4 V lleno): el PWM se limita a v_motor / (V_bat - v_caida). 0 = sin límite.
  int v_motor   = 600;
};

struct DefParametro {
  const char* nombre;
  int Parametros::*campo;
};

const DefParametro DEF_PARAMETROS[] = {
  {"t_celda", &Parametros::t_celda},     {"t_arranque", &Parametros::t_arranque},
  {"t_giro", &Parametros::t_giro},       {"giro_comp", &Parametros::giro_comp},
  {"t_centrar", &Parametros::t_centrar}, {"t_volver", &Parametros::t_volver},
  {"pwm", &Parametros::pwm},             {"pwm_giro", &Parametros::pwm_giro},
  {"comp", &Parametros::comp},           {"kp", &Parametros::kp},
  {"umbral", &Parametros::umbral},       {"t_alinear", &Parametros::t_alinear},
  {"t_freno", &Parametros::t_freno},     {"pausa", &Parametros::pausa},
  {"pwm_freno", &Parametros::pwm_freno}, {"pwm_aprox", &Parametros::pwm_aprox},
  {"t_buscar", &Parametros::t_buscar},   {"perdido", &Parametros::perdido},
  {"pwm_min", &Parametros::pwm_min},
  {"giro_antic_r", &Parametros::giro_antic_r},
  {"giro_antic_l", &Parametros::giro_antic_l}, {"giro_tol", &Parametros::giro_tol},
  {"giro_vel", &Parametros::giro_vel},         {"giro_vel_min", &Parametros::giro_vel_min},
  {"giro_lento", &Parametros::giro_lento},
  {"kp_giro", &Parametros::kp_giro},           {"ki_giro", &Parametros::ki_giro},
  {"t_pulso", &Parametros::t_pulso},
  {"lat_grados", &Parametros::lat_grados}, {"t_lat", &Parametros::t_lat},
  {"kr", &Parametros::kr},               {"imu_signo", &Parametros::imu_signo},
  {"bat_k", &Parametros::bat_k},           {"v_ref", &Parametros::v_ref},
  {"v_caida", &Parametros::v_caida},       {"v_motor", &Parametros::v_motor},
};
