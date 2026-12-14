"""Encuentra la cámara (ESP32-CAM) y abre su visor: python -m pc.camara [--ip <ip>] [--no-abrir]

La cámara se une a la red del carro (192.168.4.50); sin el carro prende su red propia agente-cam (192.168.5.1);
con un hotspot guardado y sin carro, toma IP por DHCP. Como el hotspot del celular filtra mDNS,
se prueba la última IP conocida, luego las fijas, y si no, se barre la subred buscando el puerto del video (81)
y se confirma con /estado.
"""

import argparse
import json
import pathlib
import sys
import urllib.request
import webbrowser

from pc.enviar import barrer_subredes

PUERTO_VIDEO = 81
FIJAS = ("192.168.4.50", "192.168.5.1")
ULTIMA_IP = pathlib.Path.home() / ".agente-laberinto-camara-ip"


def estado(ip, timeout=2):
    """El JSON de /estado si en `ip` hay una cámara del agente; si no, None."""
    try:
        with urllib.request.urlopen(f"http://{ip}/estado", timeout=timeout) as r:
            datos = json.loads(r.read().decode())
        return datos if "camara" in datos and "rois" in datos else None
    except (OSError, ValueError):
        return None


def buscar(ip=None):
    """IP de la cámara, o None. Recuerda la última encontrada."""
    if ip:
        return ip if estado(ip) else None
    conocidas = [ULTIMA_IP.read_text().strip()] if ULTIMA_IP.exists() else []
    for candidata in conocidas + list(FIJAS):
        if estado(candidata, timeout=1.5):
            ULTIMA_IP.write_text(candidata)
            return candidata
    print("(buscando la cámara en la red...)", file=sys.stderr)
    candidata = barrer_subredes(PUERTO_VIDEO)
    if candidata and estado(candidata):
        ULTIMA_IP.write_text(candidata)
        return candidata
    return None


def main(argv=None):
    p = argparse.ArgumentParser(description="Encuentra la cámara del agente y abre su visor.")
    p.add_argument("--ip", help="IP de la cámara (por defecto la busca)")
    p.add_argument("--no-abrir", action="store_true", help="solo mostrar la dirección")
    args = p.parse_args(argv)

    ip = buscar(args.ip)
    if not ip:
        print("no encontré la cámara: ni en el hotspot, ni en la red del carro (192.168.4.50), ni en agente-cam (192.168.5.1)",
              file=sys.stderr)
        return 1
    datos = estado(ip) or {}
    url = f"http://{ip}/"
    print(f"cámara en {url}  red={datos.get('red', '?')}  cámara_ok={datos.get('camara')}")
    if not args.no_abrir:
        webbrowser.open(url)
    return 0


if __name__ == "__main__":
    sys.exit(main())
