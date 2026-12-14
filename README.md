# agente-laberinto

**[Guía para replicarlo desde cero](docs/GUIA_REPLICAR.md)** · [Arquitectura](docs/ARQUITECTURA.md) · [Fase 2: cámara y red neuronal](docs/FASE2_CAMARA.md) · [Montaje](docs/montaje-v2.md) · [Bitácora](docs/HANDOFF.md)

Agente que resuelve un laberinto de cinta en un carro 2WD con ESP32-S3. Ciclo **percibir → planear → actuar**,
todo dentro del carro. Dos modos, que se eligen en la demo:

1. **Mapa conocido (`GO`).** El carro recibe el mapa, calcula la ruta a bordo con BFS o A* (la misma que la
   referencia en Python; lo verifican los tests) y la recorre. Usa el giroscopio para los giros y los
   sensores IR para corregir la deriva y alinearse con las paredes.
2. **Exploración con cámara (`EXPLORAR`).** El carro solo sabe el tamaño, la salida y la meta. Una ESP32-CAM
   le manda una foto de 64x48 por cable, y una **red neuronal convolucional que corre en el propio ESP32-S3**
   (TensorFlow Lite Micro + ESP-NN, int8, ~12 ms) dice qué paredes hay en las 2 celdas de adelante. El carro
   arma su mapa, planea con A* sobre lo que cree y da un paso. Llegó a la meta con el mapa perfecto, pero
   todavía se pierde cuando se corre al girar: ver [FASE2_CAMARA.md](docs/FASE2_CAMARA.md).

| Mapa conocido | Exploración con cámara |
|---|---|
| ![Mapa conocido](docs/demo-mapa-conocido.png) | ![Exploración](docs/demo-exploracion.png) |

Proyecto de la clase de IA, Universidad Nacional (2026).

## Estructura

```
agente-laberinto/
├── maps/
│   ├── fisicos/          # mapas que se imprimen para la demo (+ .esperado con la ruta de BFS)
│   └── simulados/        # mapas para probar y comparar algoritmos
├── pc/                   # Python: referencia de los algoritmos, herramientas y tests
│   ├── mapa.py           # leer y validar el mapa (grilla de 0/1)
│   ├── modelo.py         # estado (fila, col, orientación), acciones F/L/R y costos
│   ├── generar.py        # python -m pc.generar: generador de mapas aleatorios válidos
│   ├── planners/         # un archivo por algoritmo (bfs.py, dfs.py, ucs.py, astar.py, ...)
│   ├── planear.py        # python -m pc.planear <mapa> --algo <nombre|all>
│   ├── simulador.py      # python -m pc.simulador <mapa>: dibuja el mapa y anima la ruta
│   ├── comparar.py       # python -m pc.comparar: todos los algoritmos en todos los mapas → resultados/
│   ├── enviar.py         # python -m pc.enviar <mapa>: manda el mapa al carro
│   ├── camara.py         # python -m pc.camara: encuentra la cámara y abre el visor en vivo
│   ├── red/              # fase 2: juntar.py (fotos etiquetadas), entrenar.py (red → modelo.h), evaluar.py
│   ├── imprimir.py       # python -m pc.imprimir <mapa>: PDF para el plotter o para armarlo
│   ├── demo.py + demo/   # python -m pc.demo: interfaz web (mapa conocido y exploración con cámara)
│   └── tests/            # corren solos con todos los algoritmos y todos los mapas
├── datos/camara/         # fotos de entrenamiento (64x48 .pgm) + etiquetas.csv
├── resultados/           # comparacion.csv (algoritmos) y exploracion/ (logs de EXPLORAR para repetir en la demo)
├── arduino/
│   ├── agente/           # firmware del carro: mapa, planificación a bordo, GO y EXPLORAR
│   │   ├── src/planner/  #   lector del mapa, BFS y A* en C++ (misma ruta que Python, lo verifican los tests)
│   │   ├── src/imu/      #   giroscopio MPU6050: giros por ángulo y rumbo al avanzar
│   │   └── src/vision/   #   red neuronal (TFLite Micro + ESP-NN) y el modelo entrenado (modelo.h)
│   ├── camara/           # firmware de la ESP32-CAM: foto 64x48 por UART, visor web, red Wi-Fi
│   ├── control_remoto/   # manejar el carro y ver los sensores desde el celular
│   └── pruebas/          # sketches sueltos, uno por carpeta
└── docs/                 # arquitectura, informe, fotos
```

## Contratos

1. **Mapa** (`maps/**/*.txt`): grilla `(2n+1) x (2n+1)` de 0/1. La celda `(f, c)` está en la posición `(2f+1, 2c+1)` y las paredes quedan entre las celdas. El PC y el carro leen exactamente el mismo archivo.

   ```
   # comentario
   inicio 0 0 E        fila col orientación (N/E/S/O), en celdas
   meta 1 1            fila col, en celdas
   11111
   10001               1 = pared, 0 = libre (los espacios se ignoran)
   11101
   10001
   11111
   ```
2. **Ruta:** lista de movimientos relativos, por ejemplo `F F L F R`. `F` avanza una celda; `L` / `R` giran 90° a la izquierda / derecha.
3. **Dónde se planea:** en el carro. El PC manda el mapa y el carro responde con la ruta. Python es la referencia: el BFS y el A* en C++ del carro tienen que dar exactamente la misma ruta (`pc/tests/test_planner_cpp.py`). Por defecto el carro planea con BFS; `ALGO astar` (o `python -m pc.enviar <mapa> --algo astar`) lo cambia a A*.

## Cómo agregar un algoritmo

1. Crear `pc/planners/<nombre>.py` con una clase `@registrar` que herede de `Planner` (ver el ejemplo en `pc/planners/bfs.py` y el contrato en `pc/planners/base.py`).
2. Poner `optimiza = "acciones"`, `"costo"` o `None` según lo que garantice el algoritmo. Los tests verifican esa promesa.
3. Correr `python -m pytest`. No hay que tocar nada más: `planear.py` y los tests lo encuentran solos.
4. Para correrlo también en el carro: portarlo a `arduino/agente/src/planner/` (como `astar.cpp`), agregarlo a `A_BORDO` en `test_planner_cpp.py` y en `pc/enviar.py`, y al comando `ALGO` de `agente.ino`.

## Cómo trabajamos con git

- `main` está protegida: todo entra por **pull request** con **1 aprobación** de otro integrante.
- Una rama por cosa: `algo/astar`, `firmware/movimiento`, `mapas/mapa1`, ...
- Ramas cortas y PRs pequeños; se mezclan con *squash* y la rama se borra sola.
- Antes de abrir el PR: `python -m pytest` en verde.

## Cómo correr

### PC (Python 3.10 o más reciente)

Desde la raíz del repo:

```
pip install -e ".[dev,simulador,imprimir]"          # para la red neuronal, además: ".[red]"
python -m pc.generar --filas 8 --cols 8 --ciclos 0.15              # genera mapa aleatorio
python -m pc.planear maps/simulados/ejemplo_5x5.txt              # ruta de BFS
python -m pc.planear maps/simulados/ejemplo_5x5.txt --algo all   # tabla con todos los algoritmos
python -m pc.simulador maps/simulados/ejemplo_5x5.txt            # anima la ruta de BFS (pip install matplotlib)
python -m pc.simulador maps/simulados/ejemplo_5x5.txt --texto    # lo mismo en la terminal
python -m pc.comparar                                            # todos los algoritmos en todos los mapas → resultados/comparacion.csv
python -m pytest                                                 # tests
```

`ziglang` trae un compilador de C++ para probar el planificador del carro en el PC; si ya tienen `g++` o `clang++` no hace falta.

### Mandar el mapa al carro

Conectarse a la red Wi-Fi `agente-laberinto` (clave `laberinto2026`) con el carro prendido y el firmware `arduino/agente`:

```
python -m pc.enviar maps/simulados/ejemplo_5x5.txt
```

El carro valida el mapa, lo guarda (sobrevive a un reinicio), calcula la ruta y la devuelve. `enviar.py` la compara con la de Python. Por cable: `--puerto COM6` (o `/dev/cu.wchusbserial...` en el Mac; `pip install pyserial`).

Para calibrar y correr la ruta: `python -m pc.consola` (por Wi-Fi) o `python -m pc.consola --puerto <puerto>` (por cable). Una línea vacía manda `STOP`. Los comandos están en `docs/ARQUITECTURA.md` (4.4) y el paso a paso en `docs/HANDOFF.md`.

**Redes:** todo va en la red del carro: el PC, el carro (192.168.4.1) y la cámara (192.168.4.50). No hace falta internet. Para tener internet a la vez, usar Ethernet o el celular conectado por USB. El hotspot del celular por Wi-Fi **no sirve con la cámara**: muchos celulares aíslan a los equipos entre sí. (El carro todavía puede unirse a un hotspot con `RED_SSID`, `RED_CLAVE` y `RED CONECTAR`; `pc.enviar` y `pc.consola` lo encuentran barriendo la subred.)

### Interfaz de la demo

```
python -m pc.demo                                      # abre http://localhost:8000
python -m pc.demo --ip 10.55.105.33                    # sin buscar el carro
python -m pc.demo --sin-carro                          # solo mapas y algoritmos
```

Una página en el navegador, sin dependencias ni internet (sirve en el sitio de la demo). Arriba se elige el modo.

**Exploración con cámara · red neuronal:** el mapa que va armando el carro (paredes vistas, confirmadas, sin ver y el plan de A* animado), la foto exacta que vio la red, las 6 salidas y el diagrama de la red, las decisiones paso a paso y el acierto contra el mapa real. Cada corrida en vivo se guarda en `resultados/exploracion/` y se puede **repetir sin el carro** (`?modo=explorar&repetir=2026-12-14_meta_31s`). Detalle en [FASE2_CAMARA.md](docs/FASE2_CAMARA.md).

**Corridas:** todas las exploraciones guardadas (las que llegaron a la meta y, aparte, las fallidas), con botón para repetirlas.

**Entrenamiento:** reentrenar la red en el sitio sin terminal: el carro recorre el laberinto y se juntan fotos etiquetadas (se suman a las que había), se entrena en el PC viendo el acierto por época, y se compila y sube el firmware por Wi-Fi. Guarda el modelo anterior para volver a él.

**Presentación:** diapositivas sobre la red neuronal (qué ve la cámara, los datos, la arquitectura, el entrenamiento, la inferencia en el S3, resultados y lo que sigue). También en `http://localhost:8000/presentacion`.

**Mapa conocido:**
- **Laberinto:** elegir un mapa de `maps/` (o dejarlo fijo con `?mapa=maps/fisicos/mapa1.txt` en la URL), mandarlo al carro, GO, Volver y STOP (también con la barra espaciadora). El carro se mueve en vivo sobre el mapa con la posición que reporta en cada tramo, y avisa si el carro tiene otro mapa o si su ruta no coincide con la de BFS en Python.
- **Algoritmos:** ruta, acciones, costo, nodos expandidos y tiempo de cada planificador registrado; tocar una fila dibuja su ruta.
- **Telemetría:** batería (y la caída de cada movimiento), rumbo del giroscopio, sensores IR y el error del último giro.
- **Control:** pasos manuales y los parámetros del carro (leer, cambiar con SET, guardar con SAVE).
- **Log:** todo lo que manda el carro y una caja para escribir comandos.

El carro atiende una conexión a la vez: con la interfaz abierta no se pueden usar `pc.enviar` ni `pc.consola` (y al revés). Desde otro equipo o el celular en la misma red: `http://<ip-del-pc>:8000`.

En el Mac, la terminal necesita el permiso de **Red local** (Ajustes → Privacidad y seguridad). Sin él, Python da `No route to host` aunque `ping` funcione.

### Imprimir o armar el laberinto

```
python -m pc.imprimir maps/fisicos/mapa1.txt --celda 24 --linea 2 --margen 5
```

Genera en `build/impresion/`:
- `<mapa>_plotter.pdf`: escala 1:1 en una sola página. Imprimir **al 100 %** y comprobar la regla de 10 cm del borde.
- `<mapa>_armado.pdf`: plano con medidas, lista de piezas y materiales, para armarlo con **cinta aislante** o con **tiras de cartulina negra** sobre una base blanca.

La cinta o la cartulina tienen que ser **mate** y absorber IR: probarlas antes con los sensores (deben dar > 400).

**La tinta del plotter no sirve:** es invisible al IR de los TCRT5000 (lee igual que el papel blanco, 26/10/2026). El impreso se usa como guía y las líneas se forran con cinta aislante (~1.9 cm, centrada sobre la línea de 2 cm), sin arrugas y pasándola ~1 cm en las esquinas.

### ESP32-S3

Core `esp32:esp32` 3.3.x. Se programa por el USB-C marcado "COM" (chip CH343). Monitor Serial a 115200 baudios.

```
FQBN=esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=default,PartitionScheme=app3M_fat9M_16MB
arduino-cli compile --fqbn $FQBN --output-dir build/<sketch> arduino/<ruta>/<sketch>
arduino-cli upload -p <puerto> --fqbn $FQBN arduino/<ruta>/<sketch>
```

En el IDE: placa "ESP32S3 Dev Module", Flash Size 16MB, PSRAM "OPI PSRAM", Partition Scheme "16M Flash (3MB APP/9.9MB FATFS)". Después de la primera carga se puede flashear por Wi-Fi (OTA), ver `docs/ARQUITECTURA.md`.

En el Mac con Apple Silicon, el `ctags` del core es x86: instalar Rosetta (`softwareupdate --install-rosetta`). Para el cable, el driver de WCH (`brew install --cask wch-ch34x-usb-serial-driver`) y aprobar la extensión en Ajustes.

### Sketches

| Sketch | Para qué |
|---|---|
| `arduino/agente` | Firmware del carro: recibe el mapa, calcula la ruta y la recorre (`GO`), o explora con la cámara (`EXPLORAR`). Comandos por TCP en 192.168.4.1:23 |
| `arduino/camara` | ESP32-CAM: foto 64x48 por UART para la red, visor web, red Wi-Fi (FQBN `esp32:esp32:esp32cam:PartitionScheme=min_spiffs`) |
| `arduino/control_remoto` | Manejar el carro desde el celular y ver los sensores. Página en http://192.168.4.1 |
| `arduino/pruebas/diagnostico_esp32s3` | Lectura de los sensores por Serial |
| `arduino/pruebas/prueba_motores_esp32s3` | Identificar motor izquierdo/derecho y sentido de giro |
| `arduino/pruebas/prueba_alimentacion_esp32s3` | Arranques de motores para buscar reinicios por brownout |
| `arduino/pruebas/wifi_ota_esp32s3` | Wi-Fi AP, comandos por TCP y OTA |

## Hardware

| Pieza | Detalle |
|---|---|
| Placa | ESP32-S3 N16R8 de 44 pines + shield de expansión con jack DC (6.5-9V) |
| Chasis | 18 x 10 cm; 15 cm de ancho con ruedas; 20 cm de largo con el sensor frontal |
| Motores | 2x motorreductor N20-10, 6V, 500 RPM, sin encoders (rápido y de poco torque) |
| Llantas | 43 mm de diámetro, 19 mm de ancho, eje D de 3 mm (≈1.1 m/s a 500 RPM) |
| Driver | DRV8833 (módulo rojo con el orden de pines del TB6612). Para volver al L298N: `DRIVER_DRV8833 0` en `pines_esp32s3.h` |
| Sensores | 3x TCRT5000, salida analógica (AO). 16 cm entre las puntas de los laterales; el frontal a 16 cm del eje de las ruedas |
| Giroscopio | MPU6050 (módulo GY-521) por I2C, plano con el chip hacia arriba, fijado rígidamente al chasis |
| Energía | Pack 2S de 18650 (dos portapilas de 1×18650 en serie) con BMS 2S (HW-391) → fusible 5×20 lento → interruptor general → shield (jack DC), divisor de batería, buck fijo a 5 V (cámara) e interruptor de motores → DRV8833. **Nunca USB y batería al tiempo** |
| Cámara | ESP32-CAM AI-Thinker (OV2640) en un mástil, inclinada hacia adelante, alimentada por el buck; foto de 64x48 por UART al S3. [Firmware](arduino/camara/camara.ino) · [Fase 2](docs/FASE2_CAMARA.md) |

## Cableado

[Guía de montaje y compras](docs/montaje-v2.md) · [Esquema ampliable](docs/circuito-v2.svg) · [Pivote](docs/pivote-escuadras.svg)

![Circuito V2](docs/circuito-v2.png)

**Al cambiar el divisor**, ejecuta `SET bat_k 3400`, verifica con `BAT`, calibra con `BAT CAL <voltios>` y guarda con `SAVE`. Un valor guardado prevalece sobre el predeterminado.

Los pines están en `arduino/agente/src/config/pines_esp32s3.h`.

| Función | GPIO |
|---|---|
| DRV8833 AIN1 / AIN2 (motor A = llanta derecha, AO1/AO2) | 15 / 16 |
| DRV8833 BIN1 / BIN2 (motor B = llanta izquierda, BO1/BO2) | 17 / 18 |
| DRV8833 STBY | 3.3V del shield |
| Voltaje del pack (divisor 24 kΩ / 10 kΩ, 100 nF en el pin) | 1 |
| ESP32-CAM: IO14 (TX) → RX / IO13 (RX) ← TX | 11 / 12 |
| Sensor izquierdo / centro / derecho (AO) | 4 / 5 / 6 |
| Alimentación de los sensores | 3.3V (filas G/V/S del shield) |
| Giroscopio SDA / SCL (VCC a 3.3V; AD0, XDA, XCL e INT sin conectar) | 9 / 10 |
| LED RGB (WS2812) | 48 |

- DRV8833: VM al interruptor de motores, GND al común, STBY a 3.3V (sin él queda dormido). El PWM va en las entradas (no tiene enable): GPIO 7 y 8 quedan libres. El firmware limita el PWM a `v_motor` (6 V en promedio para los N20) porque el DRV8833 casi no se come voltaje.
- Condensadores: 1000 µF/25 V en VM–GND pegado al DRV8833, un 104 de poliéster entre las patas de cada motor, 10 µF y 100 nF en paralelo en 5V–GND de la ESP32-CAM y 100 nF en el pin del divisor.
- El buck fijo entra del interruptor general y sale a 5 V al pin 5V de la ESP32-CAM (nunca al 3V3). Medir 5.0 V antes de conectar la cámara.
- El LED RGB de esta placa clon no prende hasta cerrar con estaño el puente de soldadura marcado `RGB`. El LED rojo fijo es el de power y el verde que titila es el TX del CH343 (si titila sin parar, el ESP32 está en un bucle de brownout).
- Tierra común entre el pack (⊖ del BMS), driver, buck, placa y sensores.
- Adelante = IN1=H/IN2=L (derecha) e IN3=H/IN4=L (izquierda), sin invertir motores.
- No usar GPIO 35-37 (PSRAM), 0/3/45/46 (arranque), 19/20 (USB nativo) ni 43/44 (UART).
- Motor A en AO1-AO2, motor B en BO1-BO2 (con el L298N: OUT1-OUT2 y OUT3-OUT4).

## Calibración en el sitio

Los tiempos de movimiento y los umbrales de los sensores dependen de las pilas, la tinta y la luz. Calibrar siempre en el sitio de la demo y con pilas nuevas.

Los valores por defecto de `arduino/agente/src/config/parametros.h` son los del 14/12/2026, con el DRV8833, el pack de 18650 y la cámara montada (`t_celda=301`, `t_arranque=65`, `t_freno=250`, `pausa=300`; ruta A en 19 s). Los giros dependen del giroscopio y no de los tiempos, así que en otro sitio normalmente solo hay que recalibrar `umbral`, `t_celda` y `t_alinear` (paso a paso en `docs/HANDOFF.md`). Los valores guardados con `SAVE` mandan sobre los de `parametros.h`.
