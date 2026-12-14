# Fase 2: explorar sin conocer el mapa (cámara + red neuronal en el ESP32-S3)

En la fase 1 el carro **conoce el mapa**: lo recibe, calcula la ruta con BFS o A* y la recorre (`GO`). En la fase
2 el carro solo sabe el **tamaño** del laberinto, la **salida** y la **meta**. Las paredes las descubre con una
cámara: en cada pose nueva, una **red neuronal que corre dentro del ESP32-S3** mira la foto y dice qué paredes
hay en las 2 celdas de adelante. El carro arma su mapa, planea con A* sobre lo que cree y da un paso. Las dos
fases conviven en el mismo firmware: `GO` (mapa conocido) y `EXPLORAR` (sin mapa) son comandos distintos.

![Interfaz de la demo, pestaña de exploración](demo-exploracion.png)

**Estado (14/12/2026).** La red reconoce bien las paredes cuando el carro está bien parado en la celda: 100 % en
validación para la celda siguiente. `EXPLORAR` llegó a la meta con un mapa idéntico al real en 1 de 10 corridas
(31,1 s). En las demás se pierde: **al girar en el sitio, el carro se corre 1-2 cm**, y desde ahí la foto
muestra otra cosa y la red se equivoca. Además, la línea de enfrente de su propia celda no la ve nadie. La
sección 7 explica qué se probó y qué haríamos distinto.

## 1. Por qué un ESP32-S3

El S3 tiene instrucciones vectoriales (SIMD) que la librería **ESP-NN** de Espressif usa para acelerar las
capas de una red neuronal. Con **TensorFlow Lite Micro**, que viene precompilada en el core de Arduino para
ESP32 3.x (`espressif__esp-tflite-micro` y `espressif__esp-nn`, se enlazan solas), una red convolucional
pequeña cuantizada a int8 corre en **~12 ms**. No hace falta ningún PC durante la exploración: la foto, la
inferencia, el mapa y el plan pasan dentro del carro.

## 2. Montaje

| Pieza | Detalle |
|---|---|
| Cámara | ESP32-CAM AI-Thinker con OV2640, en un mástil sobre el carro, **inclinada hacia adelante lo más que da** ([esquema](montaje-camara.svg)) |
| Alimentación | 5 V de un buck fijo (MP1584) desde el interruptor general, con 10 µF + 100 nF en 5V–GND. Nunca al pin 3V3 |
| Cable al S3 | GPIO14 (TX de la cámara) → GPIO11 del S3; GPIO13 (RX de la cámara) ← GPIO12 del S3; GND común |
| Programación | La cámara se programa montada en su placa MB (USB). Después se actualiza por Wi-Fi (OTA) |

**Qué ve.** Con el carro centrado en una celda, la imagen empieza ~5 cm después de la línea de enfrente de su
propia celda (esa línea queda **bajo la nariz del carro**), muestra completa la celda siguiente y parte de la de 2
adelante. Por eso la red tiene **6 salidas**:

```
          ┌───fondo2───┐
     izq2 │ 2 adelante │ der2
          ├───fondo1───┤
     izq1 │ siguiente  │ der1
          ├ ─ ─ ─ ─ ─ ─┤   ← la línea de enfrente de su celda: NO se ve
          │   carro ▲  │
          └────────────┘
```

Si se mueve la cámara (ángulo o altura), **las fotos de entrenamiento dejan de servir**: hay que juntar fotos
nuevas y reentrenar.

## 3. Firmware

### 3.1 Cámara (`arduino/camara/camara.ino`)

- FQBN `esp32:esp32:esp32cam:PartitionScheme=min_spiffs`. Placa en el IDE: "AI Thinker ESP32-CAM".
- UART con el S3 a 115200. El S3 manda `IMG?` y la cámara responde `IMG 64 48\n`, 3072 bytes en grises y `\n`.
  La imagen sale de promediar bloques de 5x5 de la foto QVGA (320x240). Tarda ~300 ms.
- **Wi-Fi:** se une a la red del carro `agente-laberinto` con IP fija **192.168.4.50**. Si no la encuentra,
  prende su red propia `agente-cam` (clave `laberinto2026`) en **192.168.5.1**, en otra subred para no chocar
  con la del carro, y cada 60 s vuelve a buscar el carro si nadie está conectado.
- Páginas: `http://192.168.4.50/` (visor en vivo), `/mini` (la foto de 64x48 en PGM, la que usa `pc.red.juntar`),
  `:81/stream` (video), `/estado`.
- `python -m pc.camara` encuentra la cámara y abre el visor.

### 3.2 Carro (`arduino/agente/`)

```
src/vision/
├── red.h / red.cpp   # TFLite Micro: carga el modelo, arena de 96 KB en RAM interna, preprocesa e infiere
└── modelo.h          # el modelo entrenado (lo genera pc.red.entrenar), int8, ~21 KB
```

- `red::inferir()` estira la imagen al rango 0..1 (mín-máx por foto, **igual que en Python**), la cuantiza con
  la escala de la entrada y devuelve las 6 probabilidades.
- Las operaciones del modelo tienen que estar en el `MicroMutableOpResolver` de `red.cpp`: CONV_2D, SHAPE,
  STRIDED_SLICE, PACK, RESHAPE, FULLY_CONNECTED y LOGISTIC. Si cambian la arquitectura y `MODELO` dice
  "NO cargado", falta agregar una operación ahí.

Comandos nuevos (por TCP en 192.168.4.1:23 o por Serial):

| Comando | Qué hace |
|---|---|
| `CAM` | foto + inferencia con el carro quieto: `OK cam sig izq=… der=… fondo=… \| 2adel … \| foto N ms, red N us`, y después la foto en hex (`IMG 64 48 <hex>`) |
| `MODELO` | si el modelo cargó y con qué datos se entrenó |
| `IMG` | solo la foto, en hex |
| `EXPLORAR` | explora con el tamaño, la salida y la meta del mapa guardado (`EXPLORAR filas cols fila col ori meta_f meta_c` sin mapa) |
| `CREENCIA` | el mapa que armó, en el formato de grilla, con `?` en los lados que no vio |
| `RECORRER <pausa_ms> F R L …` | recorre esos movimientos con el ejecutor del `GO` (giros absolutos, se alinea con las paredes del mapa) y avisa `# QUIETO f c O` en cada parada: para juntar fotos |
| `CENTRAR` | experimental: se centra contra la pared de enfrente con los sensores laterales |

### 3.3 El algoritmo de `EXPLORAR`

Estilo micromouse:

1. **Creencia inicial:** solo las paredes del borde. Los lados que no ha visto se suponen **abiertos**: así el
   plan es optimista y el carro va a mirar.
2. En cada pose nueva **mira**: foto → red → anota las paredes de la celda siguiente y de la de 2 adelante
   (`anotarVista`). Una salida con acierto de validación menor que 85 % no se usa. Lo de 2 adelante no pisa lo
   que ya vio de cerca.
3. **Votos:** cada lado acumula votos de "pared" y de "libre"; gana la mayoría. Lo que cruzó el carro y lo que
   pisaron los sensores cuenta como seguro.
4. **Planea con A\*** desde la pose actual, con costo de giro 2: girar sale caro, porque cada giro lo corre.
5. **Da un solo paso** con el mismo ejecutor del `GO`: giros a ángulos absolutos con el giroscopio, corrección
   lateral con los IR, y alineación con el sensor de adelante si ya sabe que hay pared enfrente.
6. Si se queda **sin camino**, desconfía de las paredes dudosas (vistas una vez, o con votos en contra) y
   vuelve a planear.
7. Si la red dijo pared adelante y el sensor de adelante no la encontró, la borra.

El log (`# cámara en …`, `# plan …`, `# paso …`, `CREENCIA …`) es lo que dibuja la interfaz.

## 4. Juntar fotos y entrenar (en el PC)

```
pip install tensorflow numpy pillow                       # o: pip install -e ".[red]"
python -m pc.enviar maps/simulados/prueba_4x4.txt         # el mapa real (para las etiquetas y para alinearse)
python -m pc.red.juntar maps/simulados/prueba_4x4.txt     # el carro recorre todo y se bajan 2 fotos por parada
python -m pc.red.entrenar                                 # entrena y escribe arduino/agente/src/vision/modelo.h
python -m pc.red.evaluar datos/camara                     # acierto del modelo con una carpeta de fotos
```

- `juntar` arma un recorrido en profundidad por todas las celdas (ida y vuelta, sin vueltas en el sitio), se lo
  manda al carro con `RECORRER` y en cada `# QUIETO` baja dos fotos de `http://192.168.4.50/mini`. La etiqueta
  sale del mapa. Guarda `datos/camara/*.pgm` y `etiquetas.csv`; `-1` = esa celda está fuera del laberinto
  (no cuenta en la pérdida).
- Para tener más variedad, conviene juntar en **varios laberintos**: nosotros usamos `prueba_4x4` y
  `prueba_4x4_u`, que es el mismo laberinto con otra salida, así que se recorre al revés.
- `entrenar`: Keras, 3 convoluciones 3x3 con paso 2 (8, 16, 32 filtros) → aplanar → dropout 0,3 → 6
  sigmoides. Aumenta los datos con brillo, contraste, ruido y corrimientos de 1-2 px, y separa 80/20 para
  validar. Convierte a TFLite int8 y mide el acierto **del modelo cuantizado**. `--aumento-fuerte` también
  corre y gira cada foto (ver 7).
- Después: compilar y subir el firmware del carro (el modelo va dentro del binario).

**Datos actuales:** 220 fotos (`datos/camara/`). Acierto en validación: izq1, der1, fondo1, izq2 y der2 100 %,
fondo2 83 %.

## 5. La interfaz (`python -m pc.demo`)

Pestaña **Exploración con cámara · red neuronal**:
- el mapa que va armando el carro: paredes que vio la red en azul, confirmadas por los sensores en naranja,
  lados abiertos punteados en verde, lo que no ha visto en gris, y el plan de A* animado;
- la foto exacta que vio la red (64x48), un dibujo de las 2 celdas de adelante con la probabilidad de cada
  pared, el diagrama de la red y las 6 salidas;
- las decisiones paso a paso, y las estadísticas: tiempo, consultas a la red, celdas visitadas, lados conocidos
  y acierto contra el mapa real (el que esté elegido en la pestaña Mapa conocido);
- **Repetir:** cada corrida en vivo se guarda en `resultados/exploracion/` y se puede repetir sin el carro.
  `2026-12-14_meta_31s` es la corrida que llegó con el mapa perfecto. También se puede abrir directo:
  `http://localhost:8000/?modo=explorar&repetir=2026-12-14_meta_31s&mapa=maps/simulados/prueba_4x4.txt`.

Pestaña **Corridas**: cada `EXPLORAR` que llega a la meta queda en `resultados/exploracion/<fecha>_meta_<s>s.log`
(con las fotos reales) y las que no, en `resultados/exploracion/fallidas/`; todas se pueden repetir.

Pestaña **Entrenamiento** (para un sitio nuevo: otro piso u otra luz): 1) el carro recorre el mapa elegido y se
juntan fotos etiquetadas, que se **suman** a `datos/camara/`; 2) se entrena en el PC (guarda el modelo anterior
en `build/modelo_anterior.h`, con botón para volver a él); 3) compila y sube el firmware por OTA. Antes de
reentrenar, conviene probar con «Mirar» en 3-4 celdas del borde: si la red acierta, no hace falta.

Pestaña **Presentación**: diapositivas sobre la red (`pc/demo/presentacion.html`).

## 6. Calibración con la cámara montada

El peso de la cámara cambió el avance. Medido el 14/12/2026, con `t_celda=301`, `t_arranque=65` (ms que se
suman una vez por avance) y `t_freno=250`, una celda da 21 cm y dos dan 44 cm (celda de 22 cm). La ruta A con
`GO` llegó a la meta en 19,0 s con 7 de 7 paredes vistas.

## 7. Lo que aprendimos (léanlo antes de seguir)

| Corrida (14/12) | Cambio | Resultado |
|---|---|---|
| 1-2 | primera versión | sin camino: una pared falsa vista desde una pose corrida bloquea el único camino |
| 3-4 | desconfiar de lo visto una vez; laterales al arrancar | "meta", pero **cruzó** la pared sur de (1,3): borró una pared real |
| 5 | A* con giro caro (menos giros) | **meta en 31,1 s, mapa idéntico al real** |
| 6 | igual | se perdió |
| 7 | re-centrarse contra la pared antes de girar | sin camino: pared falsa al oeste de (2,2) |
| 8-9 | votos pared/libre | "meta", pero cruzó paredes reales de (2,2) |
| 10 | tantear la línea de enfrente antes de cada avance | los laterales dieron un falso positivo y un falso negativo, y se perdió |

1. **El carro se corre al girar en el sitio.** Con 4 giros a la derecha se mueve 1 cm a la derecha y 2 cm
   atrás; con 4 a la izquierda, 6 cm a la izquierda y 2 cm adelante (el piso estaba algo inclinado). Bajarle
   potencia a la rueda derecha al girar (`giro_comp`) no lo arregló.
2. **Con el carro corrido, la red se equivoca.** Se entrenó con el carro bien parado: con las fotos de un
   recorrido en el que el carro se corría, acierta 59-82 %. Simular corrimientos al entrenar
   (`--aumento-fuerte`) apenas mejoró (66 → 69 %) y empeoró el caso centrado.
3. **El punto ciego:** la línea de enfrente de su propia celda no la ve la cámara. Los IR laterales quedan justo
   encima de esa línea con el carro centrado (11 cm adelante del eje), pero con el carro torcido o corrido
   1-2 cm dan falsos positivos (pisan una línea de los lados) y falsos negativos.
4. **Re-centrarse contra una pared funciona** (`CENTRAR`, `t_centrar=250`, `t_volver=150`: quedó centrado), pero
   solo cuando hay pared enfrente. Quedó apagado (`t_centrar=0`) porque no mejoró las corridas.

**Qué haríamos con más tiempo:**
- Montar la cámara **más atrás o más alta**, para que vea la línea de enfrente de su propia celda.
- **Encoders en las ruedas** (motores N20 con encoder) o un sensor de distancia ToF: para saber cuánto se corrió.
- Juntar fotos con el carro **corrido a propósito** (1-3 cm y ±10°), con las etiquetas de la celda donde está.
- Que la red también diga **cuánto está corrido** el carro (regresión) y usar eso para centrarse.
- Girar menos: elegir los caminos por número de giros, no por longitud.
