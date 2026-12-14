#pragma once

// ESP32-S3 N16R8 de 44 pines sobre el shield de expansión (jack DC de 6.5-9V).
// No usar: GPIO 35-37 (PSRAM), 0/3/45/46 (arranque), 19/20 (USB nativo), 43/44 (UART).

// Driver de los motores: 1 = DRV8833 (módulo rojo con el orden de pines del TB6612), 0 = L298N.
// Motor A = llanta derecha, motor B = llanta izquierda. Adelante: IN1/AIN1=H, IN2/AIN2=L (der) e
// IN3/BIN1=H, IN4/BIN2=L (izq), sin invertir motores (verificado con el L298N el 23/10/2026).
#define DRIVER_DRV8833 1

#if DRIVER_DRV8833
// DRV8833: no tiene enable; el PWM va en las entradas. STBY a 3.3V; VM al interruptor de motores;
// AO1/AO2 = llanta izquierda, BO1/BO2 = llanta derecha (ver abajo). GPIO 7 y 8 (los ENA/ENB del L298N) quedan libres.
// Con los motores soldados al adaptador (13/12/2026, probado con MOTOR DER/IZQ): la salida A del DRV mueve la
// llanta IZQUIERDA y la B la DERECHA, y adelante es AIN2/BIN2 en alto. Se corrige aquí en vez de recablear.
const uint8_t PIN_DER_AD  = 18;  // BIN2
const uint8_t PIN_DER_AT  = 17;  // BIN1
const uint8_t PIN_IZQ_AD  = 16;  // AIN2
const uint8_t PIN_IZQ_AT  = 15;  // AIN1
#else
const uint8_t PIN_DER_EN  = 7;   // ENA, PWM
const uint8_t PIN_DER_AD  = 15;  // IN1, HIGH = adelante
const uint8_t PIN_DER_AT  = 16;  // IN2, HIGH = atrás
const uint8_t PIN_IZQ_EN  = 8;   // ENB, PWM
const uint8_t PIN_IZQ_AD  = 17;  // IN3, HIGH = adelante
const uint8_t PIN_IZQ_AT  = 18;  // IN4, HIGH = atrás
#endif

// Sensores TCRT5000 (salida AO) en ADC1, alimentados a 3.3V (filas G/V/S del shield).
// Referencia 23/10/2026 (normalizado 0-1000): blanco ~35-57, cinta aislante ~250-860, aire 1000.
const uint8_t PIN_SENSOR_IZQ = 4;
const uint8_t PIN_SENSOR_CEN = 5;
const uint8_t PIN_SENSOR_DER = 6;
const int ADC_MAX = 4095;

const uint8_t PIN_LED = 48;  // RGB (WS2812)

// UART con la ESP32-CAM (115200): GPIO14 (TX) de la cámara -> RX del S3; GPIO13 (RX) de la cámara <- TX del S3.
const uint8_t PIN_CAM_RX = 11;
const uint8_t PIN_CAM_TX = 12;

// Voltaje del pack (después del interruptor general): divisor 24k al + / 10k a GND, 100 nF en el pin.
// V_pin = V_bat / 3.4: 8.4 V -> 2.47 V (ADC1, se puede leer con el Wi-Fi prendido).
const uint8_t PIN_BAT = 1;

// Giroscopio MPU6050 (GY-521) por I2C, alimentado a 3.3V. AD0, XDA, XCL e INT sin conectar.
const uint8_t PIN_IMU_SDA = 9;
const uint8_t PIN_IMU_SCL = 10;
