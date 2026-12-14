"""Entrena la red que ve las paredes y la exporta para el S3: python -m pc.red.entrenar [datos/camara]

Entrada: las fotos 64x48 en grises que juntó pc.red.juntar (archivos .pgm + etiquetas.csv con izq, frente, der:
1 = pared). Salida: arduino/agente/src/vision/modelo.h, un modelo TFLite int8 que el S3 corre con TFLite Micro
y los núcleos de ESP-NN (las instrucciones vectoriales del S3).

El preprocesado tiene que ser IGUAL al del carro (src/vision/red.cpp): estirar cada foto a 0..255 (min-max).
"""

import argparse
import csv
import sys
from pathlib import Path

import numpy as np

RAIZ = Path(__file__).resolve().parents[2]
ANCHO, ALTO = 64, 48
SALIDA_C = RAIZ / "arduino" / "agente" / "src" / "vision" / "modelo.h"
SALIDAS = ("izq1", "der1", "fondo1", "izq2", "der2", "fondo2")   # ver pc/red/juntar.py


def leer_pgm(ruta):
    datos = Path(ruta).read_bytes()
    partes = datos.split(b"\n", 3)   # P5, "w h", 255, píxeles
    w, h = map(int, partes[1].split())
    return np.frombuffer(partes[3][: w * h], dtype=np.uint8).reshape(h, w)


def estirar(img):
    """Igual que red.cpp: min-max a 0..255 (aguanta cambios de luz)."""
    img = img.astype(np.float32)
    lo, hi = img.min(), img.max()
    if hi - lo < 8:
        return np.zeros_like(img)
    return (img - lo) * 255.0 / (hi - lo)


def cargar(carpeta):
    carpeta = Path(carpeta)
    xs, ys = [], []
    with open(carpeta / "etiquetas.csv") as f:
        for fila in csv.DictReader(f):
            xs.append(estirar(leer_pgm(carpeta / fila["archivo"])))
            ys.append([int(fila[k]) for k in SALIDAS])
    return np.array(xs)[..., None] / 255.0, np.array(ys, dtype=np.float32)


def sinteticos(n=600, semilla=0):
    """Fotos falsas (franjas oscuras donde hay pared) para probar la cadena sin el carro."""
    rng = np.random.default_rng(semilla)
    xs, ys = [], []
    for _ in range(n):
        y = rng.integers(0, 2, len(SALIDAS))
        img = np.full((ALTO, ANCHO), 200.0) + rng.normal(0, 10, (ALTO, ANCHO))
        if y[0]: img[24:, 4:12] = 40
        if y[1]: img[24:, 52:60] = 40
        if y[2]: img[22:25, 10:54] = 40
        if y[3]: img[8:22, 14:20] = 40
        if y[4]: img[8:22, 44:50] = 40
        if y[5]: img[6:8, 18:46] = 40
        xs.append(estirar(np.clip(img, 0, 255)))
        ys.append(y)
    return np.array(xs)[..., None] / 255.0, np.array(ys, dtype=np.float32)


def mover(img, rng):
    """Corre y gira un poco una foto (0..1, ALTO x ANCHO): imita el carro corrido o torcido en la celda."""
    from PIL import Image
    im = Image.fromarray((img[..., 0] * 255).astype(np.uint8))
    borde = int(np.median(img[:4]) * 255)   # rellenar con algo parecido al fondo
    ang = rng.uniform(-7, 7)
    dx, dy = rng.integers(-4, 5), rng.integers(-5, 6)
    im = im.rotate(ang, resample=Image.BILINEAR, translate=(int(dx), int(dy)), fillcolor=borde)
    return np.asarray(im, dtype=np.float32)[..., None] / 255.0


def aumentar(x, y, rng, veces=4, fuerte=False):
    """Más ejemplos: brillo/contraste, ruido y corrimientos de 1-2 px (el carro no queda siempre igual).

    fuerte=True (--aumento-fuerte): además corre y gira cada foto (hasta 4-5 px y 7°) para imitar el carro corrido
    en la celda. Probado el 14/12: con las fotos del carro corrido subió el acierto de 66 % a 69 % pero bajó izq1
    en validación (100 % → 90 %), así que el modelo que quedó en el carro es el de la versión simple."""
    xs, ys = [x], [y]
    for _ in range(2 * veces if fuerte else veces):
        if fuerte:
            a = np.stack([mover(im, rng) for im in x])
        else:
            dx, dy = rng.integers(-2, 3), rng.integers(-2, 3)
            a = np.roll(x, (dy, dx), axis=(1, 2))
        a = a * rng.uniform(0.7, 1.3, (len(x), 1, 1, 1)) + rng.uniform(-0.15, 0.15, (len(x), 1, 1, 1))
        a = a + rng.normal(0, 0.03, a.shape)
        xs.append(np.clip(a, 0, 1))
        ys.append(y)
    return np.concatenate(xs), np.concatenate(ys)


def modelo():
    import tensorflow as tf
    L = tf.keras.layers
    return tf.keras.Sequential([
        L.Input((ALTO, ANCHO, 1)),
        L.Conv2D(8, 3, strides=2, padding="same", activation="relu"),
        L.Conv2D(16, 3, strides=2, padding="same", activation="relu"),
        L.Conv2D(32, 3, strides=2, padding="same", activation="relu"),
        L.Flatten(),
        L.Dropout(0.3),
        L.Dense(len(SALIDAS), activation="sigmoid"),
    ])


def a_tflite(m, x_rep):
    import tensorflow as tf
    conv = tf.lite.TFLiteConverter.from_keras_model(m)
    conv.optimizations = [tf.lite.Optimize.DEFAULT]
    conv.representative_dataset = lambda: ([x_rep[i:i + 1].astype(np.float32)] for i in range(min(200, len(x_rep))))
    conv.target_spec.supported_ops = [tf.lite.OpsSet.TFLITE_BUILTINS_INT8]
    conv.inference_input_type = tf.int8
    conv.inference_output_type = tf.int8
    return conv.convert()


def evaluar_tflite(tfl, x, y):
    import tensorflow as tf
    it = tf.lite.Interpreter(model_content=tfl)
    it.allocate_tensors()
    ent, sal = it.get_input_details()[0], it.get_output_details()[0]
    (s_in, z_in), (s_out, z_out) = ent["quantization"], sal["quantization"]
    aciertos, cuenta = np.zeros(len(SALIDAS)), np.zeros(len(SALIDAS))
    for xi, yi in zip(x, y):
        q = np.clip(np.round(xi / s_in + z_in), -128, 127).astype(np.int8)[None]
        it.set_tensor(ent["index"], q)
        it.invoke()
        p = (it.get_tensor(sal["index"])[0].astype(np.float32) - z_out) * s_out
        valida = yi >= 0
        aciertos += ((p > 0.5) == (yi > 0.5)) & valida
        cuenta += valida
    return aciertos / np.maximum(cuenta, 1), (s_in, z_in, s_out, z_out)


def exportar_c(tfl, cuant, ruta, nota, acierto):
    s_in, z_in, s_out, z_out = cuant
    bytes_c = ",".join(str(b) for b in tfl)
    ruta.parent.mkdir(parents=True, exist_ok=True)
    ruta.write_text(
        "// Generado por python -m pc.red.entrenar: no editar a mano.\n"
        f"// {nota}\n"
        "#pragma once\n#include <stdint.h>\n\n"
        f"const int MODELO_ANCHO = {ANCHO}, MODELO_ALTO = {ALTO};\n"
        f"const unsigned int MODELO_LEN = {len(tfl)};\n"
        f"const int MODELO_SALIDAS = {len(SALIDAS)};   // {', '.join(SALIDAS)}\n"
        f"const float MODELO_ACIERTO[] = {{{', '.join(f'{a:.3f}f' for a in acierto)}}};   // en validación\n"
        f"const char MODELO_NOTA[] = \"{nota}\";\n"
        f"alignas(16) const unsigned char MODELO[] = {{{bytes_c}}};\n"
    )


def main(argv=None):
    p = argparse.ArgumentParser(description="Entrena la red de paredes y la exporta para el S3.")
    p.add_argument("datos", nargs="?", default=str(RAIZ / "datos" / "camara"))
    p.add_argument("--sinteticos", action="store_true", help="probar la cadena con fotos falsas")
    p.add_argument("--epocas", type=int, default=40)
    p.add_argument("--salida", default=str(SALIDA_C))
    p.add_argument("--aumento-fuerte", action="store_true", help="corre y gira cada foto (imita el carro corrido)")
    args = p.parse_args(argv)

    import tensorflow as tf
    tf.keras.utils.set_random_seed(0)
    rng = np.random.default_rng(0)
    x, y = sinteticos() if args.sinteticos else cargar(args.datos)
    print(f"{len(x)} fotos; pared en izq/frente/der: {y.mean(0).round(2)}")
    orden = rng.permutation(len(x))
    corte = int(len(x) * 0.8)
    xe, ye = aumentar(x[orden[:corte]], y[orden[:corte]], rng, fuerte=args.aumento_fuerte)
    xv, yv = x[orden[corte:]], y[orden[corte:]]

    def perdida(yv_, yp):   # -1 = celda fuera del laberinto: no cuenta
        mascara = tf.cast(yv_ >= 0, tf.float32)
        bce = tf.keras.backend.binary_crossentropy(tf.maximum(yv_, 0.0), yp)
        return tf.reduce_sum(bce * mascara) / tf.maximum(tf.reduce_sum(mascara), 1.0)

    def acierto(yv_, yp):
        mascara = tf.cast(yv_ >= 0, tf.float32)
        ok = tf.cast(tf.equal(yv_ > 0.5, yp > 0.5), tf.float32)
        return tf.reduce_sum(ok * mascara) / tf.maximum(tf.reduce_sum(mascara), 1.0)

    m = modelo()
    m.compile(optimizer=tf.keras.optimizers.Adam(2e-3), loss=perdida, metrics=[acierto])
    m.fit(xe, ye, epochs=args.epocas, batch_size=32, validation_data=(xv, yv), verbose=2)
    m.summary()

    tfl = a_tflite(m, xe)
    acierto, cuant = evaluar_tflite(tfl, xv, yv)
    detalle = " ".join(f"{k}={a:.2f}" for k, a in zip(SALIDAS, acierto))
    nota = (f"{len(x)} fotos ({'sintéticas' if args.sinteticos else Path(args.datos).name}); acierto int8 en "
            f"validación {detalle}; {len(tfl)} bytes")
    print(nota)
    exportar_c(tfl, cuant, Path(args.salida), nota, acierto)
    print(f"-> {args.salida}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
