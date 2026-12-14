# Guía para replicar el proyecto desde cero

Para quien tome el curso después. Sigue este orden: cada paso deja algo probado antes de pasar al siguiente, y
así un problema no se mezcla con otro. Los tiempos son aproximados, para alguien que no ha usado un ESP32.

| # | Paso | Tiempo | Detalle |
|---|---|---|---|
| 0 | Leer la arquitectura | 30 min | [ARQUITECTURA.md](ARQUITECTURA.md) |
| 1 | Python y los algoritmos (sin hardware) | 1 h | abajo |
| 2 | Comprar y armar el carro | 1-2 semanas | [montaje-v2.md](montaje-v2.md) |
| 3 | Primer firmware, por cable | 1 h | abajo |
| 4 | Probar sensores, motores, batería y giroscopio | 2 h | abajo y [HANDOFF.md](HANDOFF.md) |
| 5 | Armar el laberinto | 3 h | `python -m pc.imprimir` (README) |
| 6 | Calibrar y recorrer con el mapa conocido (`GO`) | 2 h | [HANDOFF.md](HANDOFF.md), "Calibrar en otro piso" |
| 7 | Cámara + red neuronal + `EXPLORAR` | 1-2 días | [FASE2_CAMARA.md](FASE2_CAMARA.md) |
| 8 | Demo | — | `python -m pc.demo` |

## 1. Python (sin hardware)

```
git clone https://github.com/dabocanegrac/agente-laberinto.git
cd agente-laberinto
python -m venv .venv && source .venv/bin/activate        # en Windows: .venv\Scripts\activate
pip install -e ".[dev,simulador,imprimir]"
python -m pytest                                          # todo en verde antes de tocar nada
python -m pc.planear maps/simulados/ejemplo_5x5.txt --algo all
python -m pc.demo --sin-carro                             # la interfaz, sin carro
```

En `python -m pc.demo --sin-carro`, la pestaña **Exploración con cámara** tiene la repetición de una corrida
real: se ve todo el sistema sin haber armado nada.

## 2. El carro

Lista de compras, distribución, cableado y pruebas por etapas: [montaje-v2.md](montaje-v2.md). Pines: README
(sección Cableado) y `arduino/agente/src/config/pines_esp32s3.h`.

Errores que nos costaron tiempo:
- **Nunca USB y batería al tiempo** en el S3.
- El LED RGB de la placa clon no prende hasta cerrar el puente de soldadura `RGB`.
- La **tinta del plotter es invisible al infrarrojo**: las líneas van con cinta aislante mate (probar que el
  sensor dé > 400).
- El L298N se come ~2 V y frena mal: con el DRV8833 los motores N20 rinden mucho más.
- Una caída de voltaje puede reiniciar el MPU6050 y dejarlo dormido (el firmware lo detecta; ver ARQUITECTURA 4.6).

## 3. Primer firmware

1. Instalar el core `esp32:esp32` **3.3.x** (Arduino IDE o `arduino-cli`). En el Mac con Apple Silicon: Rosetta
   (`softwareupdate --install-rosetta`) y el driver de WCH para el cable.
2. Compilar y subir por cable (USB-C marcado "COM"):
   ```
   FQBN=esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=default,PartitionScheme=app3M_fat9M_16MB
   arduino-cli compile --fqbn $FQBN --output-dir build/agente arduino/agente
   arduino-cli upload -p <puerto> --fqbn $FQBN arduino/agente
   ```
3. Conectarse a la red Wi-Fi **`agente-laberinto`** (clave `laberinto2026`). El carro queda en 192.168.4.1 y
   atiende comandos en el puerto 23: `python -m pc.consola`.
4. Desde ahí se sube por Wi-Fi (OTA), ver ARQUITECTURA 4.2.

En el Mac, la terminal necesita el permiso de **Red local** (Ajustes → Privacidad y seguridad); sin él, Python
da `No route to host` aunque `ping` funcione.

## 4. Probar por partes

Con `python -m pc.consola`:

| Qué | Comando | Qué esperar |
|---|---|---|
| Sensores | `SENS` sobre blanco y sobre la cinta | blanco < 100, cinta > 400 |
| Motores | `MOTOR DER 150 500`, `MOTOR IZQ 150 500` | cada rueda hacia adelante |
| Batería | `BAT`, y `BAT CAL <voltios del multímetro>` + `SAVE` | el voltaje real |
| Giroscopio | `IMU`, girar el carro a mano | girar a la derecha = rumbo positivo |
| Giros | `PASO R` ×4, `PASO L` ×4 | ±4° (`# rumbo=… objetivo=…`) |

## 5-6. Laberinto y `GO`

`python -m pc.imprimir <mapa>` da el PDF 1:1 y el plano para armarlo con cinta. Para calibrar en el piso
donde va a estar (umbral, avance, pared): [HANDOFF.md](HANDOFF.md), sección "Calibrar en otro piso o con otro
laberinto". Después:

```
python -m pc.enviar maps/simulados/prueba_4x4.txt    # el carro planea a bordo y devuelve la ruta
python -m pc.demo                                    # GO desde la interfaz (o GO en la consola)
```

## 7. Fase 2: cámara

Todo en [FASE2_CAMARA.md](FASE2_CAMARA.md): montaje, firmware de la cámara, juntar fotos, entrenar, `EXPLORAR` y,
sobre todo, la sección 7 (lo que no funcionó y por qué).

## Redes (importante)

- Todo va en la red del carro `agente-laberinto`: el PC (192.168.4.2), el carro (192.168.4.1) y la cámara
  (192.168.4.50). **No hace falta internet.**
- El hotspot del celular **no sirve** para la cámara: muchos celulares aíslan a los equipos conectados entre sí.
- Para tener internet a la vez: cable Ethernet o el celular conectado **por USB** al PC. Así el Wi-Fi queda
  libre para la red del carro.
- Cuando el carro se reinicia (por ejemplo, después de un OTA), su red desaparece unos segundos. El PC puede
  pasarse solo a otra red Wi-Fi, y la cámara tarda ~1,5 min en volver a unirse.

## Trabajo en equipo

- `main` protegida; todo por pull request; `python -m pytest` en verde antes de abrir el PR.
- Python es la referencia: lo que se porte al carro (C++) tiene que dar el mismo resultado, y un test lo
  verifica (`test_planner_cpp.py`).
- Los parámetros del carro se cambian con `SET` y `SAVE`, sin recompilar. Anoten en `docs/HANDOFF.md` lo que
  midieron y con qué valores.
