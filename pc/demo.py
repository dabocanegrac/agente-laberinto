"""Interfaz web para la demo: mapa conocido (algoritmos, GO, telemetría, control) y exploración con cámara
(lo que ve la red neuronal, el mapa que va armando, y repeticiones de corridas guardadas).

    python -m pc.demo                       # abre http://localhost:8000 en el navegador
    python -m pc.demo --ip 10.55.105.33     # sin buscar el carro
    python -m pc.demo --sin-carro           # solo mapas y algoritmos (sin conectarse)

Sirve pc/demo/index.html y hace de puente con el carro: mantiene la única conexión TCP (el carro atiende un
cliente a la vez, así que mientras corre no se puede usar pc.enviar ni nc) y reenvía cada línea que llega al
navegador por Server-Sent Events. Los comandos del navegador llegan por POST y se mandan tal cual.
Solo usa la librería estándar: la demo no depende de internet ni de pip.
"""

import argparse
import errno
import json
import os
import queue
import re
import socket
import sys
import threading
import time
import webbrowser
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

from pc import mapa as mapas
from pc.enviar import PUERTO_TCP, _ips_locales, conectar_tcp
from pc.modelo import COSTO_GIRO
from pc.demo_entreno import Entreno, ultimas_fotos
from pc.planners import REGISTRO, ejecutar

RAIZ = Path(__file__).resolve().parent.parent
CARPETA_MAPAS = RAIZ / "maps"
PAGINA = Path(__file__).resolve().parent / "demo" / "index.html"
CARPETA_PAGINA = Path(__file__).resolve().parent / "demo"
ESTATICOS = {"/explorar.js": "text/javascript", "/entreno.js": "text/javascript", "/presentacion": "text/html"}
CARPETA_REPETICIONES = RAIZ / "resultados" / "exploracion"   # logs de EXPLORAR que la página puede repetir
CARPETA_FOTOS = RAIZ / "datos" / "camara"                     # fotos de entrenamiento (etiquetas.csv)
MODELO_H = RAIZ / "arduino" / "agente" / "src" / "vision" / "modelo.h"
PUERTO_DEFECTO = 8000
MAX_INTENTOS_PUERTO = 100


class _ServidorHTTP(ThreadingHTTPServer):
    # En Windows SO_REUSEADDR permite enlazar dos servidores al mismo puerto; en POSIX evita fallos por TIME_WAIT.
    allow_reuse_address = os.name != "nt"
    daemon_threads = True


def _es_puerto_ocupado(err):
    return err.errno in (errno.EADDRINUSE, 10048) or getattr(err, "winerror", None) == 10048


def crear_servidor(host, puerto, handler_cls):
    """Crea el servidor HTTP. Si puerto es None, prueba desde PUERTO_DEFECTO hasta hallar uno libre."""
    if puerto is not None:
        return _ServidorHTTP((host, puerto), handler_cls)
    for candidato in range(PUERTO_DEFECTO, PUERTO_DEFECTO + MAX_INTENTOS_PUERTO):
        try:
            return _ServidorHTTP((host, candidato), handler_cls)
        except OSError as e:
            if not _es_puerto_ocupado(e):
                raise
    return _ServidorHTTP((host, 0), handler_cls)


class Carro:
    """Conexión con el carro en un hilo propio: se reconecta sola y publica cada línea a los navegadores."""

    def __init__(self, ip=None, puerto=PUERTO_TCP):
        self.ip = ip
        self.puerto = puerto
        self.sock = None
        self.ip_actual = None
        self.lock = threading.Lock()
        self.clientes: list[queue.Queue] = []
        self.historial = deque(maxlen=400)   # para el navegador que se conecta tarde
        self.grabacion = None                # líneas de la corrida de EXPLORAR en curso (se guardan para repetirla)
        self.fin_grabacion = 0.0
        self.archivo_grabacion = None
        self.oyentes = []                    # funciones que reciben cada línea del carro (pestaña Entrenamiento)

    def publicar(self, evento):
        if evento["tipo"] == "linea":
            self.historial.append(evento)
        for q in list(self.clientes):
            q.put(evento)

    def grabar(self, texto):
        """Guarda cada corrida de EXPLORAR (con las fotos) para repetirla en la página: las que llegan a la meta en
        resultados/exploracion/<fecha>_meta_<s>s.log, las demás en resultados/exploracion/fallidas/."""
        if texto.startswith("OK EXPLORAR"):
            self.grabacion, self.fin_grabacion, self.archivo_grabacion = [], 0.0, None
            self.fecha_grabacion = time.strftime("%Y-%m-%d_%H%M%S")
        if self.grabacion is None:
            return
        if self.fin_grabacion and time.time() - self.fin_grabacion > 5:
            self.grabacion = None   # después del final solo se agregan unos segundos (el CREENCIA)
            return
        self.grabacion.append(texto)
        if not self.fin_grabacion and (texto.startswith("OK META explorando") or texto.startswith("ERR") or texto == "OK stop"):
            self.fin_grabacion = time.time()
            m = re.match(r"OK META explorando en ([\d.]+) s", texto)
            if m:
                self.archivo_grabacion = CARPETA_REPETICIONES / f"{self.fecha_grabacion}_meta_{float(m[1]):.0f}s.log"
                self.nota_grabacion = f"Corrida en vivo de EXPLORAR ({time.strftime('%d/%m/%Y %H:%M')}): llegó a la meta en {m[1]} s."
            else:
                self.archivo_grabacion = CARPETA_REPETICIONES / "fallidas" / f"{self.fecha_grabacion}.log"
                self.nota_grabacion = f"Corrida en vivo de EXPLORAR ({time.strftime('%d/%m/%Y %H:%M')}): no llegó ({texto})."
        if self.archivo_grabacion:
            self.archivo_grabacion.parent.mkdir(parents=True, exist_ok=True)
            self.archivo_grabacion.write_text(f"## {self.nota_grabacion}\n" + "\n".join(self.grabacion) + "\n", encoding="utf-8")

    def estado(self):
        return {"tipo": "estado", "conectado": self.sock is not None, "ip": self.ip_actual}

    def enviar(self, linea, auto=False):
        with self.lock:
            if self.sock is None:
                return False
            try:
                self.sock.sendall(linea.encode() + b"\n")
            except OSError:
                return False
        self.publicar({"tipo": "enviado", "texto": linea, "auto": auto, "t": time.time()})
        return True

    def correr(self):
        while True:
            try:
                sock = conectar_tcp(self.ip, self.puerto)
            except (OSError, ConnectionError):
                time.sleep(8)   # cada intento sin IP barre la subred: no hacerlo seguido
                continue
            sock.settimeout(None)
            self.ip_actual = sock.getpeername()[0]
            with self.lock:
                self.sock = sock
            self.publicar(self.estado())
            try:
                for crudo in sock.makefile("rb"):
                    texto = crudo.decode(errors="replace").strip()
                    if texto:
                        self.publicar({"tipo": "linea", "texto": texto, "t": time.time()})
                        self.grabar(texto)
                        for oyente in list(self.oyentes):
                            oyente(texto)
            except OSError:
                pass
            with self.lock:
                self.sock = None
            sock.close()
            self.publicar(self.estado())
            time.sleep(1)


def listar_mapas():
    return [{"ruta": str(p.relative_to(RAIZ)), "nombre": str(p.relative_to(CARPETA_MAPAS).with_suffix(""))}
            for p in sorted(CARPETA_MAPAS.rglob("*.txt"))]


def ruta_mapa(relativa):
    p = (RAIZ / relativa).resolve()
    if CARPETA_MAPAS.resolve() not in p.parents or p.suffix != ".txt":
        raise ValueError("el mapa tiene que estar en maps/")
    return p


def describir_mapa(relativa, costo_giro):
    m = mapas.leer(ruta_mapa(relativa))
    algoritmos = []
    for nombre in sorted(REGISTRO):
        cls = REGISTRO[nombre]
        res = ejecutar(cls(costo_giro), m)
        if res is None:
            algoritmos.append({"nombre": nombre, "optimiza": cls.optimiza, "error": "sin ruta"})
            continue
        algoritmos.append({
            "nombre": nombre, "optimiza": cls.optimiza, "ruta": res.ruta, "acciones": len(res.movimientos),
            "costo": res.costo, "expandidos": res.nodos_expandidos, "tiempo_ms": res.tiempo_ms,
            "estados": [[e.fila, e.col, e.ori] for e in res.estados],
        })
    return {
        "ruta": relativa, "nombre": m.nombre, "filas": m.filas, "cols": m.cols, "paredes": m.paredes,
        "inicio": [m.inicio.fila, m.inicio.col, m.inicio.ori], "meta": list(m.meta),
        "texto": mapas.a_texto(m), "algoritmos": algoritmos,
    }


def _resumen_corrida(p, nombre, exitosa):
    lineas = p.read_text(encoding="utf-8").splitlines()
    meta = next((l for l in lineas if l.startswith("OK META explorando")), "")
    seg = re.search(r"en ([\d.]+) s", meta)
    inicio = next((l for l in lineas if l.startswith("OK EXPLORAR")), "")
    tam = re.search(r"(\d+x\d+)", inicio)
    return {"nombre": nombre, "exitosa": exitosa, "segundos": float(seg[1]) if seg else None,
            "consultas": sum(l.startswith("# cámara en") for l in lineas), "fotos": sum(l.startswith("IMG ") for l in lineas),
            "tamano": tam[1] if tam else "", "nota": " ".join(l[3:] for l in lineas if l.startswith("## "))}


def listar_repeticiones():
    """Corridas guardadas, las más nuevas primero: las que llegaron a la meta y después las fallidas."""
    if not CARPETA_REPETICIONES.is_dir():
        return []
    buenas = [_resumen_corrida(p, p.stem, True) for p in sorted(CARPETA_REPETICIONES.glob("*.log"), reverse=True)]
    malas = [_resumen_corrida(p, f"fallidas/{p.stem}", False)
             for p in sorted((CARPETA_REPETICIONES / "fallidas").glob("*.log"), reverse=True)]
    return buenas + malas


def leer_repeticion(nombre):
    base = CARPETA_REPETICIONES.resolve()
    p = (CARPETA_REPETICIONES / f"{nombre}.log").resolve()
    if p.parent not in (base, base / "fallidas") or not p.is_file():
        raise ValueError("no existe esa repetición")
    lineas = p.read_text(encoding="utf-8").splitlines()
    return {"nombre": nombre, "nota": " ".join(l[3:] for l in lineas if l.startswith("## ")),
            "lineas": [l for l in lineas if l.strip() and not l.startswith("## ")]}


def foto_de_pose(fila, col, ori):
    """Una foto de entrenamiento tomada en esa pose, en hex como la línea IMG del carro (o None)."""
    import csv
    etiquetas = CARPETA_FOTOS / "etiquetas.csv"
    if not etiquetas.is_file():
        return None
    with open(etiquetas, newline="") as f:
        for r in csv.DictReader(f):
            if (int(r["fila"]), int(r["col"]), r["ori"]) == (fila, col, ori):
                datos = (CARPETA_FOTOS / r["archivo"]).read_bytes()
                ancho, alto = 64, 48   # PGM P5 de pc.red.juntar: cabecera de texto y luego los píxeles
                return {"ancho": ancho, "alto": alto, "hex": datos[-ancho * alto:].hex(), "archivo": r["archivo"]}
    return None


def info_modelo():
    texto = MODELO_H.read_text(encoding="utf-8") if MODELO_H.is_file() else ""
    nota = re.search(r'MODELO_NOTA\[\] = "([^"]*)"', texto)
    acierto = re.search(r"MODELO_ACIERTO\[\] = \{([^}]*)\}", texto)
    largo = re.search(r"MODELO_LEN = (\d+)", texto)
    return {
        "nota": nota.group(1) if nota else "",
        "acierto": [float(x.strip().rstrip("f")) for x in acierto.group(1).split(",")] if acierto else [],
        "bytes": int(largo.group(1)) if largo else 0,
    }


def manejador(carro, entreno=None):
    entreno = entreno or Entreno(carro)

    class Manejador(BaseHTTPRequestHandler):
        def log_message(self, *args):   # sin una línea por cada petición en la terminal
            pass

        def responder(self, codigo, cuerpo, tipo="application/json; charset=utf-8"):
            datos = cuerpo if isinstance(cuerpo, bytes) else json.dumps(cuerpo).encode()
            self.send_response(codigo)
            self.send_header("Content-Type", tipo)
            self.send_header("Content-Length", str(len(datos)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(datos)

        def do_GET(self):
            url = urlparse(self.path)
            q = parse_qs(url.query)
            try:
                if url.path == "/":
                    self.responder(200, PAGINA.read_bytes(), "text/html; charset=utf-8")
                elif url.path in ESTATICOS:
                    archivo = CARPETA_PAGINA / (url.path.strip("/") + (".html" if ESTATICOS[url.path] == "text/html" else ""))
                    self.responder(200, archivo.read_bytes(), ESTATICOS[url.path] + "; charset=utf-8")
                elif url.path == "/api/entreno/estado":
                    self.responder(200, entreno.estado())
                elif url.path == "/api/entreno/fotos":
                    self.responder(200, ultimas_fotos(int(q.get("n", [12])[0])))
                elif url.path == "/api/repeticiones":
                    self.responder(200, listar_repeticiones())
                elif url.path == "/api/repeticion":
                    self.responder(200, leer_repeticion(q["nombre"][0]))
                elif url.path == "/api/foto":
                    foto = foto_de_pose(int(q["f"][0]), int(q["c"][0]), q["o"][0])
                    self.responder(200 if foto else 404, foto or {"error": "no hay foto de esa pose"})
                elif url.path == "/api/modelo":
                    self.responder(200, info_modelo())
                elif url.path == "/api/mapas":
                    self.responder(200, listar_mapas())
                elif url.path == "/api/mapa":
                    costo = float(q.get("costo_giro", [COSTO_GIRO])[0])
                    self.responder(200, describir_mapa(q["ruta"][0], costo))
                elif url.path == "/api/eventos":
                    self.eventos()
                else:
                    self.responder(404, {"error": "no existe"})
            except (KeyError, ValueError, mapas.ErrorMapa) as e:
                self.responder(400, {"error": str(e)})

        def do_POST(self):
            try:
                datos = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
                if self.path == "/api/cmd":
                    linea = str(datos["linea"]).strip()
                    if not linea or "\n" in linea or "\r" in linea:
                        raise ValueError("un comando por vez")
                    self.responder(200, {"ok": carro.enviar(linea, bool(datos.get("auto")))})
                elif self.path == "/api/entreno/juntar":
                    entreno.juntar(ruta_mapa(datos["ruta"]), datos.get("tomas", 2), datos.get("pausa", 1500))
                    self.responder(200, {"ok": True})
                elif self.path == "/api/entreno/parar":
                    entreno.parar()
                    self.responder(200, {"ok": True})
                elif self.path == "/api/entreno/entrenar":
                    entreno.entrenar(datos.get("epocas", 40), bool(datos.get("fuerte")))
                    self.responder(200, {"ok": True})
                elif self.path == "/api/entreno/restaurar":
                    entreno.restaurar()
                    self.responder(200, {"ok": True})
                elif self.path == "/api/entreno/subir":
                    ip = carro.ip_actual or carro.ip
                    if not ip:
                        raise ValueError("no sé la IP del carro (conéctalo primero)")
                    entreno.subir(ip)
                    self.responder(200, {"ok": True})
                elif self.path == "/api/mapa/enviar":
                    m = mapas.leer(ruta_mapa(datos["ruta"]))
                    costo = float(datos.get("costo_giro", COSTO_GIRO))
                    lineas = [f"COSTO_GIRO {costo:g}", "MAPA", *mapas.a_texto(m).splitlines(), "FIN"]
                    self.responder(200, {"ok": all(carro.enviar(l) for l in lineas)})
                else:
                    self.responder(404, {"error": "no existe"})
            except (KeyError, ValueError, mapas.ErrorMapa) as e:
                self.responder(400, {"error": str(e)})

        def eventos(self):
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            q = queue.Queue()
            q.put(carro.estado())
            for evento in list(carro.historial):
                q.put({**evento, "historial": True})   # el navegador lo muestra en el log sin reaccionar
            carro.clientes.append(q)
            try:
                while True:
                    try:
                        evento = q.get(timeout=15)
                        self.wfile.write(f"data: {json.dumps(evento)}\n\n".encode())
                    except queue.Empty:
                        self.wfile.write(b": sigo aqui\n\n")   # mantiene viva la conexión
                    self.wfile.flush()
            except OSError:
                pass   # el navegador cerró la pestaña
            finally:
                carro.clientes.remove(q)

    return Manejador


def _hay_entorno_grafico():
    return sys.platform in ("win32", "darwin") or bool(
        os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY") or os.environ.get("BROWSER")
    )


def _urls_red(host, puerto):
    if host not in ("0.0.0.0", "::", ""):
        return [f"http://{host}:{puerto}"]
    ips = sorted(_ips_locales())
    destinos = [f"http://{ip}:{puerto}" for ip in ips]
    destinos.append(f"http://{socket.gethostname()}:{puerto}")
    return destinos


def main(argv=None):
    p = argparse.ArgumentParser(description="Interfaz web de la demo del carro.")
    p.add_argument("--ip", help="dirección del carro (por defecto la busca como pc.enviar)")
    p.add_argument("--host", default="0.0.0.0", help="interfaz de escucha (por defecto 0.0.0.0)")
    p.add_argument("--puerto", type=int, default=None,
                   help=f"puerto de la página (por defecto {PUERTO_DEFECTO}, o el siguiente libre)")
    p.add_argument("--puerto-carro", type=int, default=PUERTO_TCP, help=argparse.SUPPRESS)   # para un carro simulado
    p.add_argument("--sin-carro", action="store_true", help="no conectarse al carro")
    p.add_argument("--no-abrir", action="store_true", help="no abrir el navegador")
    args = p.parse_args(argv)

    carro = Carro(args.ip, args.puerto_carro)
    try:
        servidor = crear_servidor(args.host, args.puerto, manejador(carro))
    except OSError as e:
        if _es_puerto_ocupado(e):
            print(f"Error: el puerto {args.puerto} ya está en uso (ejecuta sin --puerto o usa --puerto 0).",
                  file=sys.stderr)
            return 1
        raise

    if not args.sin_carro:
        threading.Thread(target=carro.correr, daemon=True).start()

    puerto = servidor.server_port
    if args.puerto is None and puerto != PUERTO_DEFECTO:
        print(f"Puerto {PUERTO_DEFECTO} ocupado; usando el puerto {puerto}.")
    host_local = "localhost" if args.host in ("0.0.0.0", "::", "") else args.host
    url = f"http://{host_local}:{puerto}"
    destinos = ", ".join(_urls_red(args.host, puerto))
    print(f"Interfaz en {url} (desde otro equipo de la red: {destinos})", flush=True)
    if not args.no_abrir and _hay_entorno_grafico():
        webbrowser.open(url)
    try:
        servidor.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        servidor.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
