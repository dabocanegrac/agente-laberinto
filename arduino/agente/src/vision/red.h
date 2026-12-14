#pragma once
// Red neuronal que ve las paredes en la foto de la cámara. Corre en el S3 con TFLite Micro; las
// convoluciones y la capa densa usan ESP-NN (las instrucciones vectoriales del S3).
// El modelo (modelo.h) lo genera python -m pc.red.entrenar.

#include <stdint.h>

namespace red {

const int ANCHO = 64, ALTO = 48;
// Salidas: paredes izq, der, fondo de la celda siguiente y de la de 2 adelante (la cámara no alcanza a ver la
// línea de enfrente de su propia celda). Ver pc/red/juntar.py.
const int SALIDAS = 6;
enum { IZQ1, DER1, FONDO1, IZQ2, DER2, FONDO2 };
float acierto(int k);   // acierto de la salida k en validación (para no creerle a una salida mala)

bool iniciar();          // carga el modelo; false si no cabe o tiene ops que no están
bool ok();
const char* error();
// img: 64x48 grises tal como la manda la cámara. prob[SALIDAS]: 0..1, > 0.5 = pared.
bool inferir(const uint8_t* img, float prob[SALIDAS], uint32_t& us);
const char* notaModelo();   // de dónde salió el modelo (fotos, acierto)

}  // namespace red
