# Arquitectura

Agente que resuelve un laberinto: **percibir → planear → actuar**, todo dentro del carro.
- **Fase 1, mapa conocido (`GO`):** el PC solo le manda el mapa; el carro calcula la ruta a bordo y la ejecuta.
- **Fase 2, exploración (`EXPLORAR`):** el carro solo sabe el tamaño, la salida y la meta; descubre las paredes
  con una cámara y una red neuronal que corre en el S3, y replanea en cada paso. Ver [FASE2_CAMARA.md](FASE2_CAMARA.md).

Objetivos del diseño:

1. **El agente es autónomo:** recibe el mapa, planea y actúa sin depender del PC.
2. **Varios algoritmos comparables:** Python es la referencia para el simulador, la comparación y el informe; los que corren en el carro tienen que dar la misma ruta que su versión en Python (lo verifican los tests).

## 1. Capas

```
  PC                                   CARRO (ESP32-S3)
  maps/*.txt ──► enviar.py ──Wi-Fi──►  COMANDOS     (MAPA ... FIN, PLAN, GO, SET ...)
  (Python: referencia,                     │  mapa
   simulador, comparación)                 ▼
  ESP32-CAM ──UART (foto 64x48)──►    VISIÓN       (red neuronal int8, TFLite Micro + ESP-NN; solo en EXPLORAR)
                                           │  paredes vistas → mapa creído (CREENCIA)
                                           ▼
                                       PLANIFICADOR (BFS o A* a bordo; misma ruta que Python)
                                           │  ruta: "F F L F R"
                                           ▼
                                       EJECUTOR     (sigue la ruta, corrige con sensores, log)
                                           │  avanzar_celda(), girar(), parar()
                                           ▼
                                       MOVIMIENTO   (movimientos de una celda con corrección)
                                           │
                                           ▼
                                       HAL          (motores, sensores, almacenamiento, red)
```

Reglas:
- Cada capa solo llama a la de abajo.
- El planificador no conoce el hardware y el ejecutor no sabe qué algoritmo produjo la ruta.
- El código de `src/planner/` no incluye `Arduino.h`: compila igual en el carro y en el PC, y así los tests lo comparan con Python.

## 2. Contratos compartidos

### 2.1 Mapa (DEC-01: grilla de 0/1)

Grilla `(2n+1) x (2m+1)` de 0/1. El PC (`pc/mapa.py`) y el carro (`src/planner/mapa.cpp`) leen exactamente el mismo archivo.

```
# maps/fisicos/mapa1.txt
inicio 0 0 E        # fila col orientación (N/E/S/O), en celdas
meta 1 1            # fila col, en celdas
11111
10001               # 1 = pared, 0 = libre; los espacios dentro de una fila se ignoran
11101
10001
11111
```

- La celda `(f, c)` está en la posición `(2f+1, 2c+1)` de la grilla; las paredes, entre celdas; las posiciones pares-pares son los postes.
- La fila 0 es la de arriba y la columna 0 la de la izquierda.
- Validaciones (iguales en los dos lectores): ancho y alto impares y de mínimo 3; todo el borde en 1; ninguna celda en 1; inicio y meta dentro del mapa.
- Tamaño máximo en el carro: 16x16 celdas (`MAX_FILAS`, `MAX_COLS` en `mapa.h`).

### 2.2 Ruta

Una lista de movimientos relativos separados por espacios:

| Movimiento | Significado |
|---|---|
| `F` | avanzar una celda |
| `L` | girar 90° a la izquierda |
| `R` | girar 90° a la derecha |

La media vuelta se representa como `R R`. El ejecutor puede optimizarla, pero el contrato no cambia.

### 2.3 Estado y costos (para que los algoritmos se diferencien)

El estado de búsqueda es **`(fila, col, orientación)`**, no solo la celda. Las acciones son `F`, `L` y `R`, y cada una tiene su costo:

| Acción | Costo por defecto |
|---|---|
| `F` | 1.0 |
| `L`, `R` | `COSTO_GIRO` = 0.5 (≈ `T_GIRO90_MS / T_CELDA_MS`, medido en el carro) |

- **BFS** minimiza el número de acciones.
- **UCS y A\*** minimizan el costo, o sea el **tiempo real**, y prefieren rutas con menos giros.
- **DFS y Greedy** encuentran *una* ruta, no necesariamente la óptima.

Así la comparación del informe muestra diferencias reales que se pueden cronometrar con el carro.

Heurística para A\* (`pc/planners/astar.py`): distancia Manhattan, más 1 giro (`COSTO_GIRO`) si la meta no queda al frente, en línea recta en la dirección actual. Es admisible y consistente (lo verifica `test_comparar.py` en todos los estados de todos los mapas).

`python -m pc.comparar` corre todos los algoritmos en todos los mapas y deja `resultados/comparacion.csv` con acciones, giros, costo, nodos expandidos y tiempo (mediana de 5 corridas) para el informe.

## 3. Python (PC): referencia y herramientas

```python
# pc/planners/base.py
@dataclass
class Resultado:
    movimientos: list[str]      # ["F", "F", "L", ...]
    estados: list[Estado]       # (fila, col, orientación) por paso
    costo: float
    nodos_expandidos: int
    tiempo_ms: float

class Planner(ABC):
    nombre: str
    optimiza: str | None        # "acciones", "costo" o None
    @abstractmethod
    def planear(self, mapa: Mapa, inicio: Estado, meta: Celda) -> Resultado | None: ...
```

Agregar un algoritmo es crear un archivo en `pc/planners/` con un `@registrar class Algo(Planner)`. No hay que tocar nada más.

```
python -m pc.generar --filas 8 --cols 8 --ciclos 0.15     # genera un mapa aleatorio válido
python -m pc.planear maps/fisicos/mapa1.txt --algo all     # tabla comparativa
python -m pc.simulador maps/fisicos/mapa1.txt --algo bfs   # dibuja el mapa y anima la ruta (--texto: en la terminal)
python -m pc.comparar                                      # todos los algoritmos en todos los mapas → resultados/comparacion.csv
python -m pc.enviar maps/fisicos/mapa1.txt                 # manda el mapa al carro (o --puerto COM6)
python -m pc.imprimir maps/fisicos/mapa1.txt               # PDF para el plotter y plano para armarlo
```

**Tests** (`python -m pytest`):
- todos los algoritmos dan rutas válidas, y los que prometen ser óptimos lo son (contra un Dijkstra de referencia);
- `test_planner_cpp.py` compila los planificadores del carro en el PC y exige **la misma ruta, costo y nodos expandidos** que `bfs.py` y `astar.py` en todos los mapas y en 60 mapas aleatorios (con ciclos y empates, hasta 16x16), y los mismos errores con mapas malos;
- `test_enviar.py` prueba el protocolo contra un carro simulado;
- `test_imprimir.py` verifica que las piezas del PDF cubren exactamente las paredes, sin superponerse;
- `test_generar.py` comprueba que los mapas generados son siempre solubles, respetan las propiedades del árbol/ciclos y reproducen semillas.

## 4. Firmware (ESP32-S3)

El Arduino IDE solo compila lo que está en la carpeta del sketch y en `src/` (de forma recursiva). Por eso todo el código vive dentro de `agente/src/`.

```
arduino/agente/
├── agente.ino                  # Wi-Fi, OTA, consola (Serial y TCP), comandos y ejecutor (máquina de estados)
└── src/
    ├── config/
    │   ├── pines.h / pines_esp32s3.h
    │   └── parametros.h        # valores por defecto (calibrados el 13/12/2026 con el DRV8833)
    ├── planner/                # sin Arduino.h: compila también en el PC
    │   ├── mapa.h/.cpp         # LectorMapa: valida la grilla línea por línea
    │   ├── busqueda.h          # Ruta, estados y acciones F/L/R compartidos por los planificadores
    │   ├── bfs.h/.cpp          # BFS sobre (fila, col, orientación), arreglos estáticos
    │   └── astar.h/.cpp        # A* con la misma heurística y desempate que astar.py (~60 KB estáticos)
    ├── imu/
    │   └── mpu6050.h/.cpp      # giroscopio por I2C, sin librerías: integra el rumbo (eje Z)
    └── vision/
        ├── red.h/.cpp          # TFLite Micro: carga el modelo, preprocesa la foto e infiere (6 salidas)
        └── modelo.h            # modelo int8 (~21 KB) generado por python -m pc.red.entrenar
```

La cámara tiene su propio firmware (`arduino/camara/camara.ino`, placa "AI Thinker ESP32-CAM").

El ejecutor es una máquina de estados sin `delay()` (STOP y OTA siguen funcionando mientras se mueve): `AVANZAR → BUSCAR_LINEA → ALINEAR`, `GIRAR → PULSO`, con `PAUSA` entre movimientos. En `EXPLORAR`, después de cada movimiento el ejecutor no sigue una ruta fija: le pide la siguiente acción a `siguienteExploracion()` (mirar, anotar, replanear, un paso). Las fases `RETROCEDER`, `CENTRAR_*` y `SONDEAR*` son del modo experimental con los sensores laterales (`t_centrar` > 0).

### 4.1 Pines

| Función | GPIO |
|---|---|
| DRV8833 AIN1 / AIN2 (motor A = llanta derecha) | 15 / 16 (con el L298N: ENA en 7) |
| DRV8833 BIN1 / BIN2 (motor B = llanta izquierda) | 17 / 18 (con el L298N: ENB en 8) |
| ESP32-CAM: su GPIO14 (TX) → / su GPIO13 (RX) ← | 11 / 12 (UART1 a 115200) |
| Voltaje del pack (divisor) | 1 |
| Sensor izq / centro / der | 4 / 5 / 6 (ADC1), alimentados a 3.3V |
| Giroscopio MPU6050 SDA / SCL | 9 / 10 (I2C a 400 kHz, dirección 0x68) |
| LED de estado | 48 (RGB, WS2812; requiere el puente `RGB` soldado) |

Adelante es IN1=H/IN2=L (derecha) e IN3=H/IN4=L (izquierda), sin invertir motores. No usar GPIO 35-37 (PSRAM), 0/3/45/46 (arranque), 19/20 (USB nativo) ni 43/44 (UART).

### 4.2 Compilar y subir

```
FQBN = esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=default,PartitionScheme=app3M_fat9M_16MB
arduino-cli compile --fqbn $FQBN --output-dir build/agente arduino/agente
arduino-cli upload  -p COM6 --fqbn $FQBN arduino/agente                       # por cable (puerto "COM", chip CH343)
espota -i 192.168.4.1 -I <ip del PC> -p 3232 -a <clave OTA> -f build/agente/agente.ino.bin -r   # por Wi-Fi
```

- `CDCOnBoot=default` porque se programa por el USB-C "COM" (UART). Con el USB nativo sería `cdc`.
- `app3M_fat9M_16MB` aprovecha los 16 MB: 3 MB por app y dos slots para OTA.
- `espota` está en `Arduino15/packages/esp32/hardware/esp32/<versión>/tools/` (en el Mac, `python3 espota.py ...`).
- `arduino-cli upload --protocol network` necesita encontrar el carro por mDNS; en la red del carro no siempre lo encuentra (`port not found`). En ese caso, `espota` directo.
- Cuando el carro se reinicia tras el OTA, su red desaparece unos segundos y el computador puede pasarse solo a otra red Wi-Fi: hay que volver a conectarse a `agente-laberinto`.
- **Firewall de Windows:** en el OTA, el ESP32 abre una conexión de vuelta hacia el PC. Windows la bloquea si `espota.exe` no tiene una regla de entrada **para el perfil de la red del carro**. Al primer intento aparece una ventana para permitirlo.
- `control_remoto` y `agente` usan la misma red y el mismo puerto: en el carro va uno a la vez.

### 4.3 Sensores normalizados

`sensores.leer()` devuelve valores de **0 a 1000**: `crudo * 1000 / 4095`, con la polaridad aplicada para que 1000 sea negro. Los umbrales se configuran en esa escala. Referencia (23/10/2026): blanco ~35-57, cinta aislante ~250-860, aire 1000. Referencia (26/10/2026, cinta sobre el impreso): blanco 24-85, cinta 400-690, la tinta del plotter igual que el blanco. Umbral 200.

### 4.4 Protocolo de comandos

Texto, una línea por comando, por `Serial` (115200) o por TCP en `192.168.4.1:23` (red `agente-laberinto`). Responde `OK ...`, `ERR ...` o `RUTA ...`; el log empieza con `#`.

| Comando | Qué hace | Estado |
|---|---|---|
| `MAPA` + líneas + `FIN` | recibe el mapa, lo valida, lo guarda (sobrevive a un reinicio) y responde con la ruta | ✅ |
| `PLAN` | vuelve a calcular la ruta con el mapa guardado | ✅ |
| `RUTA` | imprime la última ruta | ✅ |
| `COSTO_GIRO <v>` | costo de L/R y vuelve a planear | ✅ |
| `ALGO [bfs\|astar]` | algoritmo con el que planea (por defecto `bfs`); lo guarda y vuelve a planear. `pc.enviar --algo astar` lo usa | ⏳ falta probarlo en el carro |
| `INFO` / `STOP` | estado (incluye `imu=ok/no` y la causa del último reinicio) / parar motores | ✅ |
| `GO` | recorre la ruta desde la celda de inicio; calibra el giroscopio al arrancar (carro quieto) | ✅ probado el 26/10 (L298N, ~14 s) y el 13/12 con el DRV8833: ruta A 16,9 s 7/7, ruta B 20,9 s 9/9 |
| `VOLVER` | después de un `GO` que llegó a la meta, planea y recorre el camino a la salida y queda mirando como arrancó | ✅ |
| `PASO F [n]` / `PASO L` / `PASO R` / `PASO A` | un movimiento suelto, para calibrar (`A` = avanzar hasta la línea y alinearse) | ✅ probado |
| `SET <param> <valor>` / `GET` / `SAVE` | parámetros de `src/config/parametros.h` | ✅ probado |
| `SENS` / `SENS ON` / `SENS OFF` | lectura de los 3 sensores (`STOP` no apaga el modo continuo: `SENS OFF`) | ✅ probado |
| `IMU` / `IMU ON` / `IMU OFF` / `IMU CAL` / `IMU DIAG` | rumbo del giroscopio / continuo / recalibrar el sesgo (carro quieto) / diagnóstico del MPU | ✅ probado |
| `BAT` / `BAT CAL <voltios>` | voltaje del pack y factor de compensación / calibrar `bat_k` con el multímetro | ✅ calibrado el 13/12 (`bat_k=3435`) |
| `MOTOR DER\|IZQ <pwm> [ms]` | mueve una sola rueda (para comprobar lados y sentidos) | ✅ probado el 13/12 |
| `RED_SSID <nombre>` / `RED_CLAVE <clave>` / `RED [CONECTAR\|BORRAR]` | hotspot al que se conecta además de su red propia (en Preferences) / estado e IP | ✅ probado con un S24 (pero el hotspot aísla a la cámara: no se usa) |
| `CAM` / `IMG` / `MODELO` | foto + inferencia de la red (y la foto en hex) / solo la foto / estado del modelo | ✅ 14/12: foto ~300 ms, red ~12 ms |
| `EXPLORAR [filas cols fila col ori meta_f meta_c]` | explora sin conocer las paredes (sin argumentos: tamaño, salida y meta del mapa guardado). Timeout 300 s | ⚠️ 1 de 10 a la meta con el mapa perfecto ([FASE2_CAMARA.md](FASE2_CAMARA.md)) |
| `CREENCIA` | el mapa que armó explorando, con `?` en los lados sin ver | ✅ |
| `RECORRER <pausa_ms> F R L …` | movimientos dados con el ejecutor del `GO`, avisando `# QUIETO f c O` en cada parada (para juntar fotos) | ✅ |
| `CENTRAR` | se centra contra la pared de enfrente con los laterales (experimental) | ✅ probado una vez |

Durante el `GO`, después de cada movimiento el log muestra `# rumbo=<grados> objetivo=<grados> pulsos=<n>`.

Desde el PC, `python -m pc.consola` abre una consola TCP con el carro (una línea vacía manda `STOP`); con `--puerto <puerto>` va por cable. El orden de calibración está en `docs/HANDOFF.md`.

Ejemplo:
```
> MAPA
> inicio 0 0 E
> meta 1 1
> 11111
> 10001
> 11101
> 10001
> 11111
> FIN
< OK MAPA 2x2 inicio=0,0,E meta=1,1
< RUTA F R F
< # acciones=3 costo=2.5 expandidos=8 tiempo=... us
```

Los parámetros se guardan en Preferences, así que **calibrar no implica recompilar**.

### 4.5 Alinear con las paredes

Con el carro centrado en una celda (eje de las ruedas en el centro), el sensor frontal queda 16 cm adelante: 4 cm más allá del centro de la línea de enfrente (celda de 24 cm, media celda = 12 cm). Al avanzar hacia una pared, el sensor frontal pisa la línea cuando al eje le faltan ~4 cm para el centro: **al ver la línea, avanzar ~4 cm y parar** (el valor exacto se calibra con `t_alinear`). Con la celda de 22 cm del impreso de prueba son ~6 cm. Eso borra el error acumulado de avanzar por tiempo. El sensor frontal se ignora durante los giros.

- Lo que se mide es el **eje de las ruedas**: la punta del carro siempre queda ~5 cm más allá de la línea.
- El frontal solo busca la línea en la **última celda** del tramo (antes cruzaría la línea de la celda de origen). Si no la ve en el tiempo del tramo, la sigue buscando una celda más (`# no vio la línea de enfrente` si tampoco).
- En esa última celda el carro va a `pwm_aprox` (más lento que `pwm`): llega con menos impulso y frena más cerca, también en bajada.
- **Freno:** el freno en corto del L298N (IN1=IN2=HIGH) es débil con 4xAA, porque la fuerza contraelectromotriz del motor apenas supera la caída de los transistores bipolares. Con `pwm_freno` > 0 frena con **contramarcha**: cada rueda al revés durante `t_freno` ms.

### 4.6 Blindaje (el carro decide solo)

El PC solo observa: si se cae la red a mitad de un `GO`, el carro sigue y termina el recorrido (probado el 27/10 apagando el Wi-Fi del PC).

- **Log sin bloqueo:** al cliente TCP solo se escribe si el socket acepta sin esperar. `NetworkClient::write` reintenta 10 x 1 s y podía congelar el `loop()` con los motores andando.
- **Una conexión nueva reemplaza a la vieja:** si el PC desapareció sin cerrar, la conexión muerta dura minutos y no dejaba volver a conectarse.
- **Giroscopio en su propia tarea** (500 Hz, prioridad 3): nada del loop frena la integración del rumbo.
- **Calibración verificada:** si la desviación de las muestras pasa de 25 (crudo), el carro se movió: el `GO` reintenta una vez y si no, `ERR` y no arranca. Quieto da ~2. Al prender reintenta 3 veces. *(La detección de movimiento todavía no se probó con el carro moviéndose.)*
- **Giroscopio caído:** 25 lecturas I2C fallidas seguidas → `# ERR el giroscopio dejó de responder` y giros por tiempo.
- **Giroscopio reiniciado:** si una caída de voltaje reinicia el MPU, el I2C sigue respondiendo pero el chip queda dormido (`PWR_MGMT_1=0x40`), el giroscopio da 0 y el rumbo deriva a −sesgo/65.5 °/s. Cada ~50 ms se revisa `PWR_MGMT_1`: si cambió, se reconfigura y sale `# ERR el giroscopio se reinició`. `IMU DIAG` muestra los reinicios, la lectura cruda, las lecturas iguales seguidas y los fallos de I2C. Pasó una vez con el pack de 18650 (31/10/2026) y no se repitió en ~80 giros.
- **Timeout:** si en 90 s no llegó a la meta, `STOP` y `ERR`.
- **Hotspot:** si no lo encuentra en 20 s deja de buscarlo (mientras busca, salta de canal y la red propia se vuelve inestable). `RED CONECTAR` reintenta.

### Batería

- [Divisor V2](montaje-v2.md) de 24 kΩ desde el positivo conmutado y 10 kΩ a GND. GPIO 1 (ADC1) lee la unión, con 100 nF a GND. El factor nominal es 3,4 (`bat_k = 3400`). Al cambiar el circuito, recalibrar con `BAT CAL <voltios>` y `SAVE` antes de mover el carro.
- `BAT` y `INFO` dan el voltaje. Mientras se mueve se lee cada 5 ms y al terminar cada movimiento sale `# bateria: min=X V`. Con el pack a 8.0 V en reposo: ~0.6 V de caída en los giros y ~0.36 V al avanzar (04/11/2026).
- **Compensación:** todo PWM se escala por `(v_ref - v_caida) / (V_bat - v_caida)`, así el motor recibe en promedio lo mismo que con el pack en `v_ref` y `t_celda` no depende de la carga. `V_bat` se filtra (~1 s) para seguir la carga y no las caídas de cada arranque (si las siguiera, subir el PWM haría caer más el pack). `v_caida` es lo que se come el driver: ~2 V el L298N, ~0.3 V un DRV8833 o TB6612. `v_ref=0` la apaga; con la lectura por debajo de 5 V (divisor suelto) no compensa. `BAT` muestra el factor (`factor_pwm`). *(Prendida el 13/12/2026 con `v_ref=735`, `v_caida=30`; `t_celda` calibrado con ella.)*

### 4.7 Giros con giroscopio

Los giros por tiempo resultaron muy irregulares (±15-25°): dependen de las pilas, de la pendiente del piso y del roce de la rueda con la cinta. Con el MPU6050:

- El rumbo se integra en cada `loop()` (eje Z, ±500 °/s, filtro de 44 Hz). El sesgo se mide con el carro quieto al prender y al empezar cada `GO`; la deriva medida fue ~0.2° en 48 s.
- En el `GO` el objetivo es **absoluto** (0°, 90°, 180°… desde la salida): el error de un giro no se arrastra al siguiente.
- **Velocidad controlada:** con PWM fijo, la velocidad de giro variaba entre 105 y 300 °/s (el pack de 18650 cae con cada giro y se recupera en reposo, y el piso no es parejo), y con ella lo que se pasaba al cortar (6-39°). Ahora un PI con la velocidad del giroscopio pone el PWM: `giro_vel` °/s, que bajan linealmente a `giro_vel_min` en los últimos `giro_lento` grados (`kp_giro`, `ki_giro`; arranca en `pwm_giro` y puede ir en reversa para frenar).
- El giro corta a `90° - giro_antic_r` (derecha) o `90° - giro_antic_l` (izquierda) y frena; la inercia lo lleva el resto. Cada corte deja en el log `# corte giro: falta vel pwm dur`.
- Si al terminar el error pasa de `giro_tol`, da **pulsos** de `t_pulso` ms hacia el lado que falta (máximo 8). Los pulsos frenan sin contramarcha: con un pulso tan corto, la reversa deshace lo que giró.
- Al avanzar, el giroscopio mantiene el rumbo: `kr` PWM por grado de desvío (máximo ±60). Los sensores laterales (`kp`) quedan de respaldo.
- Protecciones: si el rumbo crece al revés del giro, para (`imu_signo` mal puesto); si no llega en 3 × `t_giro`, para. Si el giroscopio no responde al prender, los giros vuelven a ser por tiempo (`t_giro`).
- Resultado (26/10/2026, 4xAA, PWM fijo): giros a ±4° con 0-4 pulsos.
- Resultado (31/10/2026, 18650, velocidad controlada, `antic` = 2 a los dos lados): R +0.6° ±1.9, L −1.5° ±0.5, sin pulsos. Se calibró con una vuelta completa a cada lado (4 R y 4 L) para que el desnivel del piso se promedie.

## 5. Laberinto físico

- **DEC-02: celda de 24 cm** entre centros de líneas, línea de 2 cm, margen blanco de 5 cm. Quedan 22 cm de blanco entre paredes: con 16 cm entre los sensores laterales hay **3 cm de tolerancia a cada lado** antes de pisar una línea, y 3.5 cm para las ruedas.
- Tamaño: un laberinto de `c` columnas mide `24c + 2` cm de ancho. En un rollo de plotter de 91 cm caben 3 columnas (74 cm + margen); el largo no tiene límite. Con cinta o cartulina no hay límite.
- `pc/imprimir.py` genera el PDF 1:1 para el plotter y un plano con medidas y lista de piezas para armarlo con cinta aislante o tiras de cartulina negra (DEC-03).
- La tinta, la cinta o la cartulina tienen que ser **mate** y absorber IR: probarlas con los sensores (> 400) adentro y al sol.

## 6. Cronograma

| Fecha | Qué |
|---|---|
| Mar 20/10 | Circuito verificado ✅, repo ✅ |
| Vie 23/10 - Sáb 24/10 | ESP32-S3: sensores, motores, alimentación, Wi-Fi, OTA, control remoto ✅ |
| Dom 25/10 | Estructura de `pc/`, BFS; mapa en grilla; el carro recibe el mapa y planea a bordo ✅ |
| Lun 26/10 | Decisiones pendientes cerradas, fecha confirmada con el profe |
| Mar 27/10 | Mapa 1 diseñado, prueba de tinta / cartulina |
| Mié 28/10 | **Corte:** simulador y calibración por Wi-Fi |
| Jue 29/10 | Laberinto impreso o armado, ejecutor en el firmware, A* |
| Sáb 31/10 | El carro recorre el mapa 1 (3 de 3) |
| Dom 1/11 | Ensayo en exterior |
| Lun 2/11 | Comparación de algoritmos en el carro, diapositivas, video |
| Mar 3/11 | Informe en PDF, README final, ensayo general |
| Mié 4/11 | **Presentación** (por confirmar) |

## 7. Riesgos

| Riesgo | Mitigación |
|---|---|
| La tinta del plotter no absorbe IR | **Pasó el 26/10:** el sensor la lee como papel blanco aunque se baje. Se forran las líneas con cinta aislante (plan B) |
| El piso tiene pendiente | **Pasó el 26/10:** de bajada el carro llega con más impulso y se pasa de la pared; además se tuerce 4-6°. Se compensa con `pwm_aprox`, `t_alinear` y `kr`; recalibrar en el piso de la demo (`docs/HANDOFF.md`) |
| La rueda roza la cinta al girar | Frena el giro de golpe: lo compensan los pulsos del giroscopio. Mejor arreglarlo mecánicamente |
| El portapilas suelto | **Pasó el 26/10:** se cayó, cortó la corriente y torció el carro. Asegurarlo antes de cada sesión |
| El sol satura los sensores | Bajar los sensores a 5-8 mm (hoy están a ~1.5 cm) y ponerles faldita; recalibrar el umbral en el sitio |
| Los tiempos cambian con el voltaje de las pilas | Pilas nuevas; `SET t_celda` en el sitio; alinear con las paredes (4.5); los giros van por giroscopio (4.7) |
| La ruta del carro no coincide con la de Python | `test_planner_cpp.py` lo revisa en cada PR; `pc.enviar` lo vuelve a comparar con el carro real |
| El ESP32 se reinicia por los picos de los motores | Alimentación separada (9V al shield para la lógica, AA para los motores) + condensador |
| La batería de 9V se agota rápido | **Pasó el 23/10:** con 7.67V en reposo, el ESP32 entró en bucle de brownout al prender el Wi-Fi. Medir antes de cada sesión (nueva ≈ 9.5V; cambiarla por debajo de ~8.5V). Potencia del Wi-Fi bajada a 8.5 dBm. Batería de repuesto en la demo |
| Motores sin torque (pitan al girar en el eje) | Son N20 6V 500 RPM y el L298N se come ~2V: con 4xAA les llegan ~4V. Siguiente paso: 6xAA (9V) + `PWMMAX` ~85 %. A futuro: N20 de 100-200 RPM **con encoder** |
| Brownout al conectar la batería | Es el rebote del plug en el jack: un solo reinicio al conectar no es problema. Meter el plug firme, de una vez |
| El puerto serial cambia en el Mac (`/dev/cu.usbserial-*`) | `pc.enviar --puerto`; por Wi-Fi no hace falta |
