"""Junta las fotos para entrenar la red: python -m pc.red.juntar maps/simulados/prueba_4x4.txt

El carro recorre TODAS las celdas del laberinto (que acá sí conocemos) en profundidad, volviendo por donde vino
(sin vueltas en el sitio: cada giro lo corre 1-2 cm); en cada parada se baja la foto 64x48 de la cámara (http://192.168.4.50/mini, la misma que recibe el S3) y la
etiqueta sale del mapa (la cámara no alcanza a ver la línea de enfrente de su celda: ve desde ~5 cm después):
  izq1, der1, fondo1   paredes de la celda siguiente
  izq2, der2, fondo2   paredes de la de 2 adelante
  frente               la línea de enfrente de su celda (no se ve; se guarda para comparar)
  -1 = esa celda está fuera del laberinto
Se guarda en datos/camara/ (archivos .pgm + etiquetas.csv).
Los movimientos los ejecuta el carro con RECORRER, igual que el GO (giros a ángulos absolutos y se alinea con
las paredes del mapa): con PASO el error de cada giro se sumaba y el carro se torcía y salía de la celda.
En cada parada el carro avisa "# QUIETO f c O" y ahí se sacan las fotos. Antes: pc.enviar del mismo mapa.
"""

import argparse
import csv
import socket
import sys
import time
import urllib.request
from pathlib import Path

from pc import mapa as mapas
from pc.modelo import DELTA, ORIENTACIONES

RAIZ = Path(__file__).resolve().parents[2]
SALIDAS = ["izq1", "der1", "fondo1", "izq2", "der2", "fondo2"]
CAMPOS = ["archivo", "fila", "col", "ori", "frente", *SALIDAS, "toma"]


def foto(ip_cam):
    with urllib.request.urlopen(f"http://{ip_cam}/mini", timeout=5) as r:
        return r.read()


def etiqueta(m, f, c, o):
    """frente y, para la celda siguiente y la de 2 adelante: izq, der, fondo (-1 si está fuera)."""
    izq = ORIENTACIONES[(ORIENTACIONES.index(o) + 3) % 4]
    der = ORIENTACIONES[(ORIENTACIONES.index(o) + 1) % 4]
    df, dc = DELTA[o]
    out = [int(m.hay_pared(f, c, o))]
    for k in (1, 2):
        nf, nc = f + k * df, c + k * dc
        if m.dentro(nf, nc):
            out += [int(m.hay_pared(nf, nc, izq)), int(m.hay_pared(nf, nc, der)), int(m.hay_pared(nf, nc, o))]
        else:
            out += [-1, -1, -1]
    return tuple(out)


def recorrido(m, inicio):
    """Celdas en orden DFS (con la vuelta atrás): lista de celdas a visitar, cada una vecina de la anterior."""
    orden, vistos = [inicio], {inicio}

    def dfs(celda):
        f, c = celda
        for o in "NESO":
            if m.hay_pared(f, c, o):
                continue
            df, dc = DELTA[o]
            sig = (f + df, c + dc)
            if sig not in vistos:
                vistos.add(sig)
                orden.append(sig)
                dfs(sig)
                orden.append(celda)

    dfs(inicio)
    return orden


def acciones(m, inicio):
    """Los movimientos para pasar por todas las celdas (DFS con vuelta atrás). Sin girar 4 veces en cada celda:
    girando en el sitio el carro se corre de a poco (el centro de giro no está justo en el eje) y terminaba
    perdido; así gira solo lo necesario, como cuando explora. La foto se saca en cada parada."""
    (f, c), o = (inicio.fila, inicio.col), inicio.ori
    out = []
    for destino in recorrido(m, (f, c))[1:]:
        nueva = next(k for k, v in DELTA.items() if v == (destino[0] - f, destino[1] - c))
        giro = (ORIENTACIONES.index(nueva) - ORIENTACIONES.index(o)) % 4
        out += {1: ["R"], 2: ["R", "R"], 3: ["L"]}.get(giro, []) + ["F"]
        o, (f, c) = nueva, destino
    return out


def main(argv=None):
    p = argparse.ArgumentParser(description="Junta fotos etiquetadas para entrenar la red de paredes.")
    p.add_argument("mapa", help="el mismo mapa que tiene cargado el carro (pc.enviar antes)")
    p.add_argument("--ip", default="192.168.4.1")
    p.add_argument("--ip-cam", default="192.168.4.50")
    p.add_argument("--tomas", type=int, default=2, help="fotos por parada")
    p.add_argument("--pausa", type=int, default=1500, help="ms quieto en cada parada para las fotos")
    p.add_argument("--salida", default=str(RAIZ / "datos" / "camara"))
    p.add_argument("--simular", action="store_true", help="solo muestra los movimientos")
    args = p.parse_args(argv)

    m = mapas.leer(args.mapa)
    movs = acciones(m, m.inicio)
    print(f"{len(movs)} movimientos desde ({m.inicio.fila},{m.inicio.col},{m.inicio.ori}): {' '.join(movs)}")
    if args.simular:
        return 0
    salida = Path(args.salida)
    salida.mkdir(parents=True, exist_ok=True)
    csv_ruta = salida / "etiquetas.csv"
    nuevo = not csv_ruta.exists()
    fh = open(csv_ruta, "a", newline="")
    w = csv.DictWriter(fh, CAMPOS)
    if nuevo:
        w.writeheader()
    n = 0

    def fotos(f, c, o):
        nonlocal n
        lab = etiqueta(m, f, c, o)
        for t in range(args.tomas):
            nombre = f"f{f}c{c}{o}_{int(time.time() * 1000) % 10**8}_{t}.pgm"
            (salida / nombre).write_bytes(foto(args.ip_cam))
            w.writerow(dict(zip(CAMPOS, [nombre, f, c, o, *lab, t])))
            n += 1
            time.sleep(0.2)
        fh.flush()
        print(f"({f},{c},{o}) frente={lab[0]} sig={lab[1:4]} 2adelante={lab[4:]}  [{n} fotos]", flush=True)

    s = socket.create_connection((args.ip, 23), timeout=5)
    s.settimeout(0.3)
    time.sleep(0.5)
    try:
        s.recv(4096)
    except socket.timeout:
        pass
    try:
        fotos(m.inicio.fila, m.inicio.col, m.inicio.ori)
        s.sendall(f"RECORRER {args.pausa} {' '.join(movs)}\n".encode())
        buf = ""
        while True:
            try:
                d = s.recv(4096).decode(errors="replace")
            except socket.timeout:
                continue
            if not d:
                raise RuntimeError("el carro cerró la conexión")
            buf += d
            while "\n" in buf:
                linea, buf = buf.split("\n", 1)
                linea = linea.strip()
                if linea.startswith("# QUIETO"):
                    _, _, f, c, o = linea.split()
                    fotos(int(f), int(c), o)
                elif linea.startswith("ERR"):
                    raise RuntimeError(linea)
                elif linea.startswith("OK META") or linea.startswith("OK SALIDA"):
                    print(f"listo: {n} fotos nuevas en {salida}")
                    return 0
                elif linea.startswith("OK"):
                    print(linea, flush=True)
    except (RuntimeError, OSError) as e:
        print(f"\nPARÉ: {e}", file=sys.stderr)
        try:
            s.sendall(b"STOP\n")
        except OSError:
            pass
        return 1
    finally:
        fh.close()


if __name__ == "__main__":
    sys.exit(main())
