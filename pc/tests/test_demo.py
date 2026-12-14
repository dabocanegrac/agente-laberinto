import socket

import pytest

from pc import demo
from pc.planners import REGISTRO


def test_lista_los_mapas_de_maps():
    rutas = [m["ruta"] for m in demo.listar_mapas()]
    assert "maps/simulados/ejemplo_5x5.txt" in rutas
    assert all(r.startswith("maps/") and r.endswith(".txt") for r in rutas)


def test_describe_el_mapa_con_todos_los_algoritmos():
    d = demo.describir_mapa("maps/simulados/ejemplo_5x5.txt", 0.5)
    assert (d["filas"], d["cols"]) == (5, 5)
    assert {a["nombre"] for a in d["algoritmos"]} == set(REGISTRO)
    bfs = next(a for a in d["algoritmos"] if a["nombre"] == "bfs")
    assert bfs["acciones"] == len(bfs["ruta"].split())
    assert len(bfs["estados"]) == bfs["acciones"] + 1
    assert bfs["estados"][0] == d["inicio"] and tuple(bfs["estados"][-1][:2]) == tuple(d["meta"])


@pytest.mark.parametrize("ruta", ["../pyproject.toml", "pc/demo.py", "maps/../pc/demo.py", "maps/simulados/ejemplo_5x5.esperado"])
def test_no_sirve_archivos_fuera_de_maps(ruta):
    with pytest.raises(ValueError):
        demo.ruta_mapa(ruta)


def test_crear_servidor_busca_puerto_libre_si_defecto_esta_ocupado(monkeypatch):
    ocupado = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    ocupado.bind(("127.0.0.1", 0))
    ocupado.listen(1)
    puerto_ocupado = ocupado.getsockname()[1]
    monkeypatch.setattr(demo, "PUERTO_DEFECTO", puerto_ocupado)
    monkeypatch.setattr(demo, "MAX_INTENTOS_PUERTO", 10)
    try:
        srv = demo.crear_servidor("127.0.0.1", None, demo.manejador(demo.Carro()))
        try:
            assert srv.server_port != puerto_ocupado
            assert srv.server_port > 0
        finally:
            srv.server_close()
    finally:
        ocupado.close()


def test_crear_servidor_puerto_explicito_ocupado_falla():
    ocupado = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    ocupado.bind(("127.0.0.1", 0))
    ocupado.listen(1)
    puerto_ocupado = ocupado.getsockname()[1]
    try:
        with pytest.raises(OSError):
            demo.crear_servidor("127.0.0.1", puerto_ocupado, demo.manejador(demo.Carro()))
    finally:
        ocupado.close()


# ---------- pestaña de exploración ----------

def test_repite_la_corrida_guardada():
    corridas = {c["nombre"]: c for c in demo.listar_repeticiones()}
    assert corridas["2026-12-14_meta_31s"]["exitosa"] and corridas["2026-12-14_meta_31s"]["segundos"] == 31.1
    r = demo.leer_repeticion("2026-12-14_meta_31s")
    assert r["lineas"][0].startswith("OK EXPLORAR 4x4")
    assert any(l.startswith("OK META explorando") for l in r["lineas"])
    assert not any(l.startswith("## ") for l in r["lineas"])   # los comentarios van en la nota
    assert "31,1 s" in r["nota"]


@pytest.mark.parametrize("nombre", ["../../README", "no_existe", "fallidas/../../../README"])
def test_no_repite_archivos_fuera_de_resultados(nombre):
    with pytest.raises(ValueError):
        demo.leer_repeticion(nombre)


def test_foto_de_una_pose_de_entrenamiento():
    foto = demo.foto_de_pose(0, 0, "E")
    assert foto and len(foto["hex"]) == 2 * foto["ancho"] * foto["alto"]
    assert demo.foto_de_pose(99, 99, "N") is None


def test_info_del_modelo_de_la_red():
    info = demo.info_modelo()
    assert info["bytes"] > 1000 and len(info["acierto"]) == 6 and "fotos" in info["nota"]


def test_graba_la_corrida_de_explorar(tmp_path, monkeypatch):
    monkeypatch.setattr(demo, "CARPETA_REPETICIONES", tmp_path)
    carro = demo.Carro()
    for linea in ["OK bat=7.9V", "OK EXPLORAR 2x2 desde (0,0,E) a (1,1) sin conocer las paredes",
                  "# cámara en (0,0,E): sig izq=1.00 der=0.00 fondo=1.00", "OK META explorando en 3.0 s (cámara 1 veces, 1 paredes vistas)",
                  "OK creencia 2x2 meta 1 1", "CREENCIA 11111"]:
        carro.grabar(linea)
    archivos = list(tmp_path.glob("*_meta_3s.log"))
    assert len(archivos) == 1
    texto = archivos[0].read_text(encoding="utf-8")
    assert "llegó a la meta" in texto and "CREENCIA 11111" in texto and "OK bat" not in texto
    # una que no llega va a fallidas/ y también se lista
    for linea in ["OK EXPLORAR 2x2 desde (0,0,E) a (1,1) sin conocer las paredes",
                  "ERR EXPLORAR: con las paredes vistas no hay camino a la meta"]:
        carro.grabar(linea)
    assert len(list((tmp_path / "fallidas").glob("*.log"))) == 1
    lista = demo.listar_repeticiones()
    assert [c["exitosa"] for c in lista] == [True, False]
