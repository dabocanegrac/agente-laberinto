"""Pestaña «Entrenamiento» de pc.demo: juntar fotos con el carro, entrenar la red y subirla, sin terminal.

Para reentrenar en el sitio de la demo (otro piso u otra luz):
  1. Juntar: manda el mapa elegido al carro y un RECORRER por todas las celdas (como python -m pc.red.juntar,
     pero por la conexión que ya tiene la página); en cada "# QUIETO f c O" baja las fotos de la cámara y las
     etiqueta con el mapa. Se SUMAN a datos/camara/, así la red aprende el sitio nuevo sin olvidar el anterior.
  2. Entrenar: corre python -m pc.red.entrenar y va mostrando las épocas. Antes guarda el modelo que había
     (build/modelo_anterior.h) para poder volver a él.
  3. Subir: compila el firmware del carro con el modelo nuevo y lo sube por Wi-Fi (OTA).
Todo lo que pasa se manda a los navegadores como eventos {"tipo": "entreno", ...}.
"""

import csv
import glob
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

from pc import mapa as mapas

RAIZ = Path(__file__).resolve().parent.parent
DATOS = RAIZ / "datos" / "camara"
MODELO_H = RAIZ / "arduino" / "agente" / "src" / "vision" / "modelo.h"
RESPALDO = RAIZ / "build" / "modelo_anterior.h"
FQBN = "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=default,PartitionScheme=app3M_fat9M_16MB"
CLAVE_OTA = "laberinto2026"
IP_CAMARA = "192.168.4.50"


def contar_fotos():
    ruta = DATOS / "etiquetas.csv"
    if not ruta.is_file():
        return 0
    with open(ruta, newline="") as f:
        return sum(1 for _ in csv.DictReader(f))


def ultimas_fotos(n=12):
    """Las n últimas fotos de datos/camara con su etiqueta, en hex (como la línea IMG del carro)."""
    ruta = DATOS / "etiquetas.csv"
    if not ruta.is_file():
        return []
    with open(ruta, newline="") as f:
        filas = list(csv.DictReader(f))[-n:]
    out = []
    for r in reversed(filas):
        p = DATOS / r["archivo"]
        if p.is_file():
            out.append(_foto_json(r, p.read_bytes()))
    return out


def _foto_json(fila, datos):
    from pc.red.juntar import SALIDAS
    return {"archivo": fila["archivo"], "pose": [int(fila["fila"]), int(fila["col"]), fila["ori"]],
            "etiqueta": [int(fila[k]) for k in SALIDAS], "hex": datos[-64 * 48:].hex()}


def _espota():
    candidatos = []
    for base in (Path.home() / "Library" / "Arduino15", Path.home() / ".arduino15",
                 Path(os.environ.get("LOCALAPPDATA", "")) / "Arduino15"):
        candidatos += glob.glob(str(base / "packages" / "esp32" / "hardware" / "esp32" / "*" / "tools" / "espota.py"))
    return sorted(candidatos)[-1] if candidatos else None


def _ip_hacia(ip):
    """La IP de este PC en la red del carro (la que el ESP32 usa para bajar el firmware en el OTA)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((ip, 9))
        return s.getsockname()[0]
    finally:
        s.close()


class Entreno:
    def __init__(self, carro):
        self.carro = carro
        self.lock = threading.Lock()
        self.ocupado = None          # "juntar" | "entrenar" | "subir" | None
        self.sesion = None

    def evento(self, **datos):
        self.carro.publicar({"tipo": "entreno", **datos})

    def estado(self):
        return {"fotos": contar_fotos(), "ocupado": self.ocupado, "respaldo": RESPALDO.is_file(),
                "sesion": {k: v for k, v in (self.sesion or {}).items() if k in ("mapa", "fotos", "paradas", "total")}}

    def _tomar(self, nombre_ocupacion):
        with self.lock:
            if self.ocupado:
                raise ValueError(f"ya estoy en: {self.ocupado}")
            self.ocupado = nombre_ocupacion

    def _soltar(self):
        with self.lock:
            self.ocupado = None
        self.evento(fase="libre", estado=self.estado())

    # ---------- 1. juntar fotos ----------
    def juntar(self, ruta_mapa, tomas=2, pausa=1500):
        from pc.red.juntar import acciones
        if not self.carro.sock:
            raise ValueError("el carro no está conectado")
        m = mapas.leer(ruta_mapa)
        movs = acciones(m, m.inicio)
        self._tomar("juntar")
        self.sesion = {"mapa": m, "ruta": ruta_mapa, "tomas": max(1, min(4, int(tomas))), "pausa": int(pausa),
                       "fotos": 0, "paradas": 0, "total": len(movs) + 1}
        DATOS.mkdir(parents=True, exist_ok=True)
        self.carro.oyentes.append(self._oir)
        self.evento(fase="juntar", mensaje=f"Mando el mapa y {len(movs)} movimientos: el carro pasa por todas las celdas.",
                    estado=self.estado())
        threading.Thread(target=self._arrancar, args=(m, movs), daemon=True).start()

    def _arrancar(self, m, movs):
        try:
            for linea in ["MAPA", *mapas.a_texto(m).splitlines(), "FIN"]:
                self.carro.enviar(linea)
            time.sleep(1.5)
            self._fotos(m.inicio.fila, m.inicio.col, m.inicio.ori)
            self.carro.enviar(f"RECORRER {self.sesion['pausa']} {' '.join(movs)}")
        except Exception as e:   # noqa: BLE001 - cualquier falla termina la sesión con un mensaje
            self._terminar(f"No pude empezar: {e}", ok=False)

    def _oir(self, texto):
        if not self.sesion:
            return
        if texto.startswith("# QUIETO"):
            _, _, f, c, o = texto.split()
            threading.Thread(target=self._fotos, args=(int(f), int(c), o), daemon=True).start()
        elif texto.startswith("ERR"):
            self.carro.enviar("STOP")
            self._terminar(f"El carro paró: {texto}", ok=False)
        elif texto.startswith("OK META") and "explorando" not in texto:
            threading.Timer(2.5, self._terminar, args=("Recorrido completo.", True)).start()   # que bajen las últimas fotos

    def _fotos(self, f, c, o):
        from pc.red.juntar import CAMPOS, etiqueta, foto
        s = self.sesion
        if not s:
            return
        lab = etiqueta(s["mapa"], f, c, o)
        ruta_csv = DATOS / "etiquetas.csv"
        nuevo = not ruta_csv.exists()
        ultima = None
        try:
            for t in range(s["tomas"]):
                nombre = f"f{f}c{c}{o}_{int(time.time() * 1000) % 10**8}_{t}.pgm"
                datos = foto(IP_CAMARA)
                (DATOS / nombre).write_bytes(datos)
                fila = dict(zip(CAMPOS, [nombre, f, c, o, *lab, t]))
                with open(ruta_csv, "a", newline="") as fh:
                    w = csv.DictWriter(fh, CAMPOS)
                    if nuevo:
                        w.writeheader()
                        nuevo = False
                    w.writerow(fila)
                s["fotos"] += 1
                ultima = _foto_json({k: str(v) for k, v in fila.items()}, datos)
                time.sleep(0.15)
        except OSError as e:
            self.evento(fase="aviso", mensaje=f"No pude bajar la foto de ({f},{c},{o}) de la cámara: {e}")
        s["paradas"] += 1
        self.evento(fase="foto", foto=ultima, estado=self.estado())

    def _terminar(self, mensaje, ok):
        if self.sesion is None:
            return
        n = self.sesion["fotos"]
        self.sesion = None
        if self._oir in self.carro.oyentes:
            self.carro.oyentes.remove(self._oir)
        self.evento(fase="fin_juntar", ok=ok, mensaje=f"{mensaje} {n} fotos nuevas; en total {contar_fotos()}.")
        self._soltar()

    def parar(self):
        if self.sesion:
            self.carro.enviar("STOP")
            self._terminar("Detenido.", ok=False)

    # ---------- 2. entrenar ----------
    def entrenar(self, epocas=40, fuerte=False):
        self._tomar("entrenar")
        RESPALDO.parent.mkdir(parents=True, exist_ok=True)
        if MODELO_H.is_file():
            shutil.copy(MODELO_H, RESPALDO)
        cmd = [sys.executable, "-m", "pc.red.entrenar", "--epocas", str(int(epocas))] + (["--aumento-fuerte"] if fuerte else [])
        self.evento(fase="entrenar", mensaje=f"Entrenando con {contar_fotos()} fotos ({int(epocas)} épocas)…", epocas=int(epocas))
        threading.Thread(target=self._proceso, args=(cmd, "entrenar"), daemon=True).start()

    def restaurar(self):
        if not RESPALDO.is_file():
            raise ValueError("no hay un modelo anterior guardado")
        shutil.copy(RESPALDO, MODELO_H)
        self.evento(fase="aviso", mensaje="Volví al modelo anterior (falta subirlo al carro).")

    # ---------- 3. subir al carro ----------
    def subir(self, ip_carro):
        espota = _espota()
        if not shutil.which("arduino-cli"):
            raise ValueError("no encuentro arduino-cli en el PATH")
        if not espota:
            raise ValueError("no encuentro espota.py (core esp32 de Arduino)")
        self._tomar("subir")
        self.evento(fase="subir", mensaje="Compilando el firmware del carro con el modelo nuevo (~1 min)…")

        def correr():
            salida = RAIZ / "build" / "agente"
            ok = self._proceso(["arduino-cli", "compile", "--fqbn", FQBN, "--output-dir", str(salida),
                                str(RAIZ / "arduino" / "agente")], "compilar", soltar=False)
            if ok:
                self.evento(fase="subir", mensaje="Subiendo por Wi-Fi (OTA); el carro se reinicia y la página se reconecta sola.")
                ok = self._proceso([sys.executable, espota, "-i", ip_carro, "-I", _ip_hacia(ip_carro), "-p", "3232",
                                    "-a", CLAVE_OTA, "-f", str(salida / "agente.ino.bin"), "-r"], "subir", soltar=False)
            self.evento(fase="fin_subir", ok=ok, mensaje="Listo: el carro tiene el modelo nuevo." if ok else "No se pudo subir.")
            self._soltar()

        threading.Thread(target=correr, daemon=True).start()

    # ---------- procesos ----------
    def _proceso(self, cmd, nombre, soltar=True):
        env = {**os.environ, "PYTHONUNBUFFERED": "1", "TF_CPP_MIN_LOG_LEVEL": "2"}
        ok = False
        try:
            p = subprocess.Popen(cmd, cwd=RAIZ, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)
            for linea in p.stdout:
                linea = linea.rstrip()
                if not linea or "WARNING" in linea or linea.startswith("W0000") or "oneDNN" in linea:
                    continue
                datos = {"fase": nombre, "linea": linea[-300:]}
                m = re.match(r"Epoch (\d+)/(\d+)", linea)
                if m:
                    datos["epoca"] = [int(m[1]), int(m[2])]
                m = re.search(r"val_acierto: ([\d.]+)", linea)
                if m:
                    datos["val"] = float(m[1])
                m = re.search(r"acierto int8 en validación (.*?);", linea)
                if m:
                    datos["resultado"] = dict(kv.split("=") for kv in m[1].split())
                self.evento(**datos)
            ok = p.wait() == 0
        except OSError as e:
            self.evento(fase=nombre, linea=f"No pude correr {cmd[0]}: {e}")
        if nombre == "entrenar":
            self.evento(fase="fin_entrenar", ok=ok,
                        mensaje="Modelo nuevo listo en modelo.h: falta subirlo al carro." if ok else "El entrenamiento falló (ver el log).")
        if soltar:
            self._soltar()
        return ok
