"""Mide uno o varios modelos (modelo.h) con una carpeta de fotos etiquetadas.

    python -m pc.red.evaluar datos/camara                                   # el modelo del carro
    python -m pc.red.evaluar datos/otras_fotos arduino/agente/src/vision/modelo.h otro_modelo.h

Sirve para comparar modelos con fotos que la red no vio al entrenar (por ejemplo, con el carro corrido en la
celda). Da el acierto de cada una de las 6 salidas, sin contar las etiquetas -1 (celda fuera del laberinto).
"""

import argparse
import re
from pathlib import Path

from pc.red.entrenar import SALIDA_C, SALIDAS, cargar, evaluar_tflite


def bytes_de_header(ruta):
    """Los bytes del modelo TFLite guardados en un modelo.h (el arreglo MODELO[])."""
    texto = Path(ruta).read_text(encoding="utf-8")
    cuerpo = texto[texto.index("MODELO[]"):]
    cuerpo = cuerpo[cuerpo.index("{") + 1:cuerpo.index("}")]
    return bytes(int(b) for b in cuerpo.split(",") if b.strip())


def main(argv=None):
    p = argparse.ArgumentParser(description="Acierto de uno o varios modelos con una carpeta de fotos.")
    p.add_argument("datos", help="carpeta con .pgm y etiquetas.csv (como datos/camara)")
    p.add_argument("modelos", nargs="*", default=[str(SALIDA_C)], help="archivos modelo.h")
    args = p.parse_args(argv)
    x, y = cargar(args.datos)
    print(f"{len(x)} fotos en {args.datos}")
    for ruta in args.modelos:
        acierto, _ = evaluar_tflite(bytes_de_header(ruta), x, y)
        print(f"{Path(ruta).name}: " + " ".join(f"{k}={a:.2f}" for k, a in zip(SALIDAS, acierto)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
