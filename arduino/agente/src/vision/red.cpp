#include "red.h"

#include <Arduino.h>
#include <esp_heap_caps.h>

#include "modelo.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"

namespace red {

namespace {
const int ARENA = 96 * 1024;
uint8_t* arena = nullptr;
tflite::MicroInterpreter* interprete = nullptr;
const char* err = "sin iniciar";
}  // namespace

bool iniciar() {
  const tflite::Model* m = tflite::GetModel(MODELO);
  if (m->version() != TFLITE_SCHEMA_VERSION) {
    err = "versión del modelo distinta a la de TFLite Micro";
    return false;
  }
  static tflite::MicroMutableOpResolver<10> ops;
  ops.AddConv2D();
  ops.AddDepthwiseConv2D();
  ops.AddMaxPool2D();
  ops.AddFullyConnected();
  ops.AddReshape();
  ops.AddShape();
  ops.AddStridedSlice();
  ops.AddPack();
  ops.AddLogistic();
  arena = (uint8_t*)heap_caps_aligned_alloc(16, ARENA, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!arena) {
    err = "no hay RAM para la arena";
    return false;
  }
  static tflite::MicroInterpreter it(m, ops, arena, ARENA);
  if (it.AllocateTensors() != kTfLiteOk) {
    err = "AllocateTensors falló (arena chica u op que falta)";
    return false;
  }
  TfLiteTensor* in = it.input(0);
  if (in->type != kTfLiteInt8 || in->bytes != (size_t)(ANCHO * ALTO)) {
    err = "la entrada del modelo no es int8 64x48";
    return false;
  }
  if (MODELO_SALIDAS != SALIDAS || it.output(0)->bytes != (size_t)SALIDAS) {
    err = "el modelo no tiene las 6 salidas que espera el carro";
    return false;
  }
  interprete = &it;
  err = "";
  return true;
}

bool ok() { return interprete != nullptr; }
const char* error() { return err; }

const char* notaModelo() {
  // la segunda línea de modelo.h, guardada como texto
  return MODELO_NOTA;
}

float acierto(int k) { return k >= 0 && k < SALIDAS ? MODELO_ACIERTO[k] : 0; }

bool inferir(const uint8_t* img, float prob[SALIDAS], uint32_t& us) {
  if (!interprete) return false;
  uint32_t t = micros();
  TfLiteTensor* in = interprete->input(0);
  // mismo preprocesado que pc/red/entrenar.py: min-max a 0..1, después cuantizar
  uint8_t lo = 255, hi = 0;
  for (int i = 0; i < ANCHO * ALTO; i++) {
    lo = min(lo, img[i]);
    hi = max(hi, img[i]);
  }
  float esc = in->params.scale;
  int zp = in->params.zero_point;
  int8_t* q = in->data.int8;
  for (int i = 0; i < ANCHO * ALTO; i++) {
    float x = hi - lo < 8 ? 0.0f : (img[i] - lo) / float(hi - lo);
    q[i] = (int8_t)constrain((int)lroundf(x / esc) + zp, -128, 127);
  }
  if (interprete->Invoke() != kTfLiteOk) return false;
  TfLiteTensor* out = interprete->output(0);
  for (int k = 0; k < SALIDAS; k++) prob[k] = (out->data.int8[k] - out->params.zero_point) * out->params.scale;
  us = micros() - t;
  return true;
}

}  // namespace red
