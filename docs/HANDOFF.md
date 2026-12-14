# Fase 2: cámara + red neuronal · 14 de diciembre de 2026

Rama `fase2/camara-red`. El `GO` con mapa sigue igual de confiable; todo lo nuevo es aparte.

**Calibración con la cámara montada (el peso cambió el avance):** 1 celda = 21 cm y 2 = 44 cm con `t_celda=301`,
`t_arranque=65` (parámetro nuevo: ms que se suman una vez por avance) y `t_freno=250`, `pausa=300` (con 80 ms de
freno seguía rodando). Guardado con `SAVE`. Ruta A con `GO`: META en 19,0 s, paredes 7/7, 1 pulso.

**Redes:** todo en la red del carro `agente-laberinto`. Cámara en 192.168.4.50 (fija); su red propia `agente-cam`
solo si no encuentra la del carro, ahora en 192.168.5.1 (antes 192.168.4.1 = mismo rango que la del carro: la
cámara contestaba por la red equivocada y no se podía subir por OTA). El hotspot del celular aislaba a los
equipos: no usarlo. El Mac se cambia solo al Wi-Fi de la casa cuando se apaga el carro: volver a
`networksetup -setairportnetwork en0 agente-laberinto laberinto2026`. `python -m pc.camara` encuentra la cámara.

**Red neuronal en el S3** (TFLite Micro + ESP-NN, `src/vision/`): la cámara manda la foto 64x48 por UART
(GPIO14→11, 13←12, `IMG?`, ~0,3 s) y el S3 la corre en ~12 ms. 6 salidas: izq/der/fondo de la celda siguiente
y de la de 2 adelante (la línea de enfrente de la propia celda queda debajo del carro: no se ve). Datos:
`python -m pc.red.juntar <mapa>` (el carro recorre el laberinto con `RECORRER`, igual que el GO, y saca foto en
cada parada; etiquetas del mapa) → `datos/camara/` (220 fotos de prueba_4x4 y prueba_4x4_u). Entrenar:
`python -m pc.red.entrenar` → `src/vision/modelo.h`. Acierto en validación: celda siguiente 100 %, 2 adelante
83–100 % (las salidas < 85 % no se usan). Comandos: `CAM`, `MODELO`, `IMG`.

**`EXPLORAR`** (sin conocer las paredes: tamaño, salida y meta del mapa guardado): en cada pose nueva mira con la
cámara, anota (votos pared/libre), planea con A* (costo de giro 2) y da un paso. `CREENCIA` imprime el mapa que
armó. Resultado: 1 de 10 corridas a la meta con el mapa idéntico al real (31,1 s); las demás fallan **cuando el
carro se corre al girar en el sitio** (4 giros R: 1 cm der + 2 atrás; 4 L: 6 izq + 2 adelante; `giro_comp` no lo
arregla, queda en 0). Probamos re-centrarse y tantear la línea de enfrente con los laterales (`CENTRAR`,
`t_centrar`): centra bien contra una pared, pero en las corridas no mejoró; quedó apagado (`t_centrar=0`,
guardado). Tabla de corridas y qué haríamos distinto: [FASE2_CAMARA.md](FASE2_CAMARA.md), sección 7.

**Demo:** `python -m pc.demo` tiene dos modos (Mapa conocido / Exploración con cámara). La exploración muestra la
foto que vio la red, sus 6 salidas, el mapa que arma y el plan; cada corrida se guarda en
`resultados/exploracion/` y se puede repetir sin el carro (`2026-12-14_meta_31s` = la corrida perfecta).

**Estado del carro al cerrar (14/12, madrugada):** firmware de esta rama, modelo de 220 fotos, mapa
`prueba_4x4` cargado, parámetros guardados (`t_celda=301`, `t_arranque=65`, `t_freno=250`, `pausa=300`,
`t_centrar=0`). Pendiente: el informe (`docs/informe`) todavía describe el L298N y no la fase 2; cargar la
batería antes de la demo; el carro aún tiene guardado un hotspot de prueba (`RED BORRAR` si molesta).

# Retomar el carro · 13 de diciembre de 2026

Rama `hardware/drv8833`. Objetivo para el lunes 14: recuperar primero la navegación con el DRV, luego integrar la cámara para detectar las líneas negras del laberinto. El historial de octubre al final describe el montaje anterior.

**Siguiente paso: calibrar en el piso** (la compensación por batería quedó prendida con `v_ref=735`, así que no hace falta cargar antes; giros `PASO R`/`PASO L` ×4, luego `PASO F 2` para `t_celda` y `SENS` sobre el papel). Los PWM guardados (`pwm=168`, `pwm_giro=154`, `pwm_freno=98`, `pwm_aprox=115`, `pwm_min=112`) son de la época del L298N y hay que revisarlos con el DRV.

**Verificado el 13/12 (tarde), con el S3 subido por OTA (`DRIVER_DRV8833 1`):**

- Batería: `BAT CAL 7.37` (multímetro en el jack) → `bat_k=3435`; `v_caida=30`. Guardado con `SAVE`. El pack estaba en 7,37 V (media carga).
- Sensores: blanco 37–76, cinta 751–962 (umbral 100). En una lectura posterior el derecho dio 107–112 sobre la superficie donde estaba el carro: revisar su altura sobre el papel y, si hace falta, subir `umbral` a ~200.
- Giroscopio: whoami 0x68, giro a mano a la izquierda = rumbo negativo (correcto, `imu_signo=1`), deriva 0,1° en 15 s.
- Motores con ruedas en el aire: `PASO F 3` hace girar las dos ruedas hacia adelante y parejas. El pack cae de 7,36 a ~6,93 V al arrancar y se recupera; sin reinicios.
- En el piso, los motores estaban cruzados: la salida A del DRV mueve la llanta izquierda y la B la derecha, y adelante es AIN2/BIN2 en alto. Se corrigió en `pines_esp32s3.h`, sin recablear (con los lados cruzados la corrección de rumbo empujaba al revés: −23° en 2 celdas). Nuevo comando de prueba `MOTOR DER|IZQ <pwm> [ms]`.
- Freno: con el DRV se usa el freno en corto de los MOSFET (`pwm_freno=0`, `t_freno=80`) en vez de la contramarcha. En 8 giros el error quedó entre −0,3° y +2,4° con 2 pulsos, contra −3,7° a +1,9° con 10 pulsos usando contramarcha.
- Giros: `giro_antic_r=3` (error medio 0,0°, de −1,5° a +1,7°), `giro_antic_l=2` (con 3 le faltaba 1,6° en promedio; con 2 se pasa 0,8°). Ningún giro necesitó pulsos con estos valores. Cada giro tarda ~0,9 s y el pack cae a ~6,6 V.
- Avance calibrado (celda 22 cm, pack 7,3 V, compensación `v_ref=735`, freno en seco): `t_celda=373` → 44 cm en `PASO F 2`, rumbo final −1,2° sin pulsos. Todo guardado con `SAVE`.
- Pared (`PASO F 1` + `PASO A` desde la salida): con `pwm_aprox=115` quedaba a 13 cm y torcido 3,5° (115 es casi el mínimo con el DRV); con 168, a 8 cm; con **150, a 10 cm** y derecho (0,3°). `t_alinear=0`. Con el freno en seco ya no hace falta la aproximación lenta del L298N. Guardado.
- **Ruta B (`prueba_4x4_u.txt`) completa con el DRV: META en 15,0 s, paredes 9/9, 0 pulsos** (con el L298N fue 15,6 s). Al terminar los avances el rumbo queda a 2–6° del objetivo, y el giro siguiente lo corrige. Ojo: el carro tenía guardado otro mapa; antes de un GO, mandar el mapa con `pc.enviar` (compara la ruta con Python).
- En esa corrida se montó sobre la pared izquierda al entrar a la meta. Daniel lo atribuye a los giros, así que se cambió a **giros lentos y precisos**: `giro_vel=70`, `giro_vel_min=30`, `giro_lento=70`, `t_giro=900` (el límite de 3 × `t_giro` cortaba los giros lentos), `giro_tol=2` (con 1 los pulsos oscilan), `pausa=200`, `giro_antic_r=2`, `giro_antic_l=1`. En 4R+4L: errores de −0,7° a +0,4°, sin pulsos. Cada giro tarda ~1,5 s (antes ~0,9 s). Guardado. Falta comprobar en un GO si se sigue corriendo de lugar (el giroscopio mide el ángulo, no el desplazamiento).
- **Corrección lateral con memoria** (`lat_grados=6`, `t_lat=300`): los laterales están a 8 cm del centro y 11 cm adelante del eje, así que solo ven la línea con el carro corrido 2–4 cm; más allá la cruzan y vuelven a ver blanco. Ahora el desvío se mantiene un rato aunque el sensor ya esté en blanco. En la última celda antes de una pared no se usa (llegaba en diagonal y se salía en (1,1) → (1,0)). `SET lat_grados 0` vuelve a lo de antes. El frontal está 17 cm adelante del eje.
- Al girar, el lateral barre un círculo de ~13,6 cm y cruza la línea (el firmware no lo mira durante el giro). Con el eje parado a 10 cm de la pared, al girar el lateral quedaba por fuera de esa línea. Con **`pwm_aprox=140`** para a ~11 cm y queda adentro. `giro_tol=3` evita las cadenas de 5–8 pulsos.
- Corridas con todo esto: ruta A en 16,9 s 7/7 sin pulsos; vuelta (2,2,O) → (0,0) en 5,6 s. El avance da 21 cm en 1 celda y 44 en 2 (no se tocó `t_celda`). En 4 giros seguidos el carro se corre solo ~1 cm (los giros no lo desplazan).
- Ruta B con esta versión: META en 20,9 s, 9/9, sin pulsos. En la fila de abajo se empezó a salir y la corrección lateral lo devolvió (se vio desde afuera). Pack en 7,16 V en reposo, mínimo 6,46 V: cargar antes de la demo.
- Siguiente (después de la demo o si sobra tiempo): ruta A y B varias veces seguidas, varias corridas seguidas para ver la repetibilidad; después, integrar la cámara. `t_pulso=40` puede ser corto con el DRV (en un giro 8 pulsos no movieron el carro): subir a ~60 si vuelve a pasar.
- En el Mac, iTerm ya tiene el permiso de Red local; el carro se conecta solo al hotspot del celular (`Dabx`) si está prendido antes que el carro (quedó en 10.131.138.33); `networksetup -setairportnetwork en0 agente-laberinto laberinto2026` pasa el Mac a la red del carro.

## Lo que quedó montado

- Dos 18650 en serie, BMS 2S, fusible y general. Desde la salida del general se alimentan el jack del shield, el divisor, el regulador de cámara y la entrada del interruptor de motores. Solo este último corta VM. El positivo del regulador se soldó a la entrada de ese interruptor.
- Retorno común en P− del BMS para jack, DRV y regulador. El divisor toma GND del shield. Sin conectar el jack faltaba esa referencia. Hubo una lectura inicial de 3,32 V en el BMS con 7,5 V en el portapilas. Se recuperó sin diagnóstico confirmado. Si reaparece, comparar B+/B−, las dos celdas y P+/P− antes de encender.
- [Adaptador DRV](adaptador-drv.png) soldado en baquelita de 30 × 70 mm, zócalos B9–I9 y B15–I15, tira macho B7–I7, tres borneras y condensador en VM. Puentes de señal comprobados sin cortos. Un 104 entre los ojales de cada N20. Un motor midió 16 Ω en reposo. Aislar la cara de soldaduras y fijar sin flexionar.
- Divisor soldado con 24 kΩ arriba (23,4 medidos) y 10 kΩ abajo (9,8 medidos), 104 en paralelo con la inferior. Factor calculado 3,388. Confirmar señal a GPIO 1.
- Regulador de cámara fijo de 5 V / 3 A según especificación indicada, entrada soldada con 470 µF / 50 V. Salida pendiente de cablear al montar el zócalo. Mantener separados los positivos de 5 V del shield y la cámara.

## Pruebas iniciales sin carga

| Punto | Multímetro | Falta verificar |
|---|---:|---|
| Alimentación del DRV con interruptor activo | 7,42 V | Polaridad en VM y tensión al arrancar |
| Señal del divisor a GND del shield | 2,16 V | Comparar simultáneamente con el jack y calibrar |
| Salida del regulador fijo | 5,05 V | Medir en la CAM transmitiendo y con motores activos |

## Orden de trabajo

1. TCRT5000 a 3,3 V y GND, AO izquierdo/central/derecho a GPIO 4/5/6, DO libre. GY-521 a 3,3 V y GND, SDA 9 y SCL 10. Confirmar lecturas de blanco/cinta y giro antes de navegar.
2. Revisar tira del DRV de B7 a I7 en orden: GND, libre, BIN2→18, BIN1→17, STBY→3V3, AIN1→15, AIN2→16, libre. Verificar continuidad con el módulo retirado y sin alimentación. Motor derecho AO1/AO2, izquierdo BO1/BO2. Ver [pines](../arduino/agente/src/config/pines_esp32s3.h).
3. Con el pack desconectado, cargar el firmware de [agente](../arduino/agente) según el README. El código selecciona DRV8833. Revisar ajustes persistidos, en particular `v_motor=600` y `v_caida=30`. Retirar USB para probar con batería. Con motores apagados ejecutar `SET bat_k 3400`, `BAT`, `BAT CAL <voltios del jack>`, `BAT`, `SAVE`. Usar el voltaje medido en ese momento con punto decimal.
4. Ruedas elevadas, probar cada motor brevemente a baja potencia y confirmar sentidos. Recalibrar avance y giros en piso. Conservar una versión funcional antes de integrar visión.
5. [Montaje y pivote](montaje-v2.md). Zócalo de dos tiras de 8, 10 µF y 104 en paralelo junto a 5V/GND. Probar montaje trasero centrado, altura 15–18 cm e inclinación inicial 25–35° hacia abajo. Ajustar según imagen real de la siguiente celda. Sujetar el respaldo del sensor sin plegar el flex. Empezar sin flash.
6. [Firmware CAM](../arduino/camara/camara.ino). TX14 → RX11 del S3, RX13 ← TX12 del S3, masa común. Probar [visor](http://192.168.4.50/) y ajustar regiones con cinta de 2 cm. Falta implementar en el S3 la consulta UART `PAREDES?` a 115200 y validar izquierda, derecha y fondo antes de usar la respuesta para navegar. Confirmar tamaño de celda del mapa real.

---

# Handoff: el carro recorre el laberinto impreso (26/10/2026)

Esto es para seguir en otra máquina (con o sin Claude Code) sin perder el contexto.
Si usas Claude Code allá, pídele que lea este archivo, el `README.md` y `docs/ARQUITECTURA.md`.

## Dónde estamos

- **El 26/10 el carro recorrió el laberinto de prueba:** 6 de 6 corridas en la meta, en ~14 s, con giros a ±4°.
- **El laberinto impreso** es `maps/simulados/prueba_4x4.txt` en la versión para rollo de 91 cm:
  **celda de 22 cm**, línea de 2 cm y margen de 0.5 cm (91 x 91 cm).
  - No es el mapa 1 de la demo, que se arma con celda de 24 cm (DEC-02).
  - Arriba del papel es el norte, porque la fila 0 está arriba. El texto gris del borde queda abajo a la izquierda.
  - **La tinta del plotter es invisible al IR:** las líneas se forraron con cinta aislante.
- **Firmware `arduino/agente` (rama `firmware/ejecutor`, PR #5):**
  - Recibe el mapa, planea con BFS a bordo y recorre la ruta con `GO`.
  - Giros por **giroscopio** (MPU6050) con corrección por pulsos, rumbo mantenido al avanzar, freno con contramarcha y aproximación lenta a las paredes (ver `docs/ARQUITECTURA.md`, 4.5 a 4.7).
  - Los valores por defecto de `src/config/parametros.h` son los calibrados ese día.
- **El hardware:** pines, alimentación, sensores y giroscopio están en el README.
  - Batería de 9 V al jack y 4xAA a los motores. **Nunca conectar USB y batería al tiempo.**
  - La 9 V se agota rápido: si el carro se desconecta y el LED verde (TX) titila sin parar, está en bucle de brownout. `INFO` dice `reset=BROWNOUT`. Cambiarla.
  - Si los motores no responden, revisar el cable de 5 V del shield al L298N.

## Montar la otra máquina

1. Clonar el repo y pasarse a la rama:
   ```
   git clone https://github.com/dabocanegrac/agente-laberinto.git
   cd agente-laberinto
   git switch firmware/ejecutor
   ```
2. Instalar Python 3.10 o más nuevo y las dependencias:
   ```
   pip install pytest ziglang reportlab pyserial
   python -m pytest
   ```
   Tiene que dar 30 pasan y 2 saltados.
3. Instalar el Arduino IDE 2 (o `arduino-cli`) y agregarle el core **esp32 de Espressif**, versión 3.3.12.
   - Si es con el IDE: en Preferencias, agregar la URL `https://espressif.github.io/arduino-esp32/package_esp32_index.json` y luego instalar "esp32" desde el gestor de placas.
   - En un Mac con Apple Silicon hace falta Rosetta (`softwareupdate --install-rosetta`): el `ctags` del core es x86.
4. Configurar la placa como **ESP32S3 Dev Module**:
   - Flash Size: 16MB
   - PSRAM: OPI PSRAM
   - Partition Scheme: 16M Flash (3MB APP/9.9MB FATFS)
   - USB CDC On Boot: Disabled (el default)
   - Con `arduino-cli`, el FQBN es:
     ```
     esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=default,PartitionScheme=app3M_fat9M_16MB
     ```
5. En el Mac: darle a la terminal el permiso de **Red local** (Ajustes → Privacidad y seguridad). Si Python da `No route to host` con el carro y `ping` sí funciona, es eso: apagar y prender el permiso y reabrir la terminal con Cmd+Q.

## Subir el firmware

**Por Wi-Fi:**
1. Prender el carro con la batería y conectar la máquina a la red `agente-laberinto` (clave `laberinto2026`).
2. Compilar y subir con `espota` (está en `Arduino15/packages/esp32/hardware/esp32/3.3.12/tools/`):
   ```
   arduino-cli compile --fqbn <FQBN> --output-dir build/agente arduino/agente
   python3 espota.py -i 192.168.4.1 -I <ip de esta máquina, 192.168.4.x> -p 3232 -a laberinto2026 -f build/agente/agente.ino.bin -r
   ```
   `arduino-cli upload --protocol network` muchas veces no encuentra el carro (`port not found`) porque depende de mDNS.
3. Si el sistema pregunta si deja entrar conexiones, hay que permitirlo: el ESP32 se conecta de vuelta a la máquina.
4. Al reiniciar, la red del carro desaparece unos segundos y la máquina puede pasarse sola a otra red. Volver a conectarse a `agente-laberinto`.

**Por cable:** el chip USB es un CH343, por el USB-C marcado "COM".
- En Windows salía como COM6. En Mac hace falta el driver de WCH (`brew install --cask wch-ch34x-usb-serial-driver` y aprobar la extensión en Ajustes) y sale como `/dev/cu.wchusbserial...`.
- Mientras esté el cable, la 9 V va desconectada. Las 4xAA pueden quedar puestas (solo alimentan los motores).
- `arduino-cli upload -p /dev/cu.wchusbserial... --fqbn <FQBN> --input-dir build/agente arduino/agente`

## Conectarse por el hotspot del celular (recomendado)

Así el PC tiene internet y el carro a la vez (probado el 27/10 con un S24 Ultra, sin Ethernet).

1. En el celular: hotspot con **2.4 GHz** (o "2.4 y 5 GHz"). En Samsung, desactivar "apagar cuando no hay dispositivos". En iPhone, "Maximizar compatibilidad".
2. Una sola vez, conectado a la red propia del carro (`agente-laberinto`) o por cable, en la consola: `RED_SSID <nombre>`, `RED_CLAVE <clave>`, `RED CONECTAR`. `RED` muestra la IP. Quedan guardados en el carro, que se reconecta solo al prender.
3. Conectar el PC al hotspot. `pc.enviar` y `pc.consola` encuentran el carro solos (la primera vez barre la subred, ~5-8 s; después recuerda la IP).
4. OTA por el hotspot: `python3 espota.py -i <ip del carro> -I <ip del PC en el hotspot> -p 3232 -a laberinto2026 -f build/agente/agente.ino.bin -r`.

## Correr la ruta

1. Mandar el mapa (queda guardado y sobrevive a un reinicio):
   ```
   python -m pc.enviar maps/simulados/prueba_4x4.txt
   ```
   Tiene que decir `OK: el carro calculó la misma ruta que Python`: `F F R F F R F R F L F L F F L F F F`.
2. Abrir la consola: `python -m pc.consola` (por Wi-Fi) o `python -m pc.consola --puerto <puerto>` (por cable). Enter con la línea vacía manda `STOP`; Ctrl+C también.
3. Poner el carro en la celda de **arriba a la izquierda**, mirando a la **derecha** (este):
   - el eje de las ruedas (centro de la rueda) a 10 cm del borde de la cinta de la izquierda;
   - el centro del carro a 10 cm del borde de la cinta de arriba.
4. `GO`. **No tocar el carro el primer medio segundo:** calibra el giroscopio.
5. El log muestra cada tramo (`# F x2 -> (0,2,E) alinear con la pared`), el rumbo al terminar cada movimiento (`# rumbo=90.2 objetivo=90 pulsos=1`) y al final `OK META en N s`.

## Calibrar en otro piso o con otro laberinto

Lo que depende del sitio y lo que no:

| Qué | ¿Cambia con el sitio? | Por qué |
|---|---|---|
| Giros | Casi no | El giroscopio mide el ángulo real. Solo revisar con `PASO R`/`PASO L` |
| Rumbo al avanzar | No | El giroscopio lo corrige (`kr`) |
| `umbral` | Sí | Cambia con la cinta, la luz y el papel |
| `t_celda` | Sí | Cambia con el tamaño de la celda, las pilas y la pendiente |
| `t_alinear` / `pwm_aprox` | Sí | Dependen de cuánto impulso trae el carro al llegar a la pared (pendiente, piso) |

**Orden (unos 10 minutos)**, con `GET` al principio y `SAVE` cada vez que un valor quede bien:

1. **Umbral:** `SENS` con los 3 sensores sobre blanco y con cada uno sobre la cinta. `SET umbral` a mitad de camino entre el blanco más alto y la cinta más baja.
2. **Giros:** carro en el centro de una celda de la ruta (sobre el papel, con las ruedas lejos de la cinta). `IMU CAL`, después `PASO R` ×4 y `PASO L` ×4. El log de cada uno dice `# rumbo=… objetivo=…`. Con los pulsos debería quedar a ±4°. Si muchos giros necesitan 5-8 pulsos, ajustar la anticipación: con `SET giro_tol 180` (sin pulsos) se ve el error de cada lado; `giro_antic_r`/`giro_antic_l` nuevo = actual + (lo que se pasa en promedio) o − (lo que le falta). Volver a `SET giro_tol 4`.
3. **Avance:** carro centrado en una celda con 2 celdas libres adelante. `IMU CAL` y `PASO F 2`. Medir cuánto avanzó el centro de la rueda: `t_celda` nuevo = `t_celda` × (2 × tamaño de la celda) / cm. Confirmar con otro `PASO F 2`. El avance resultó proporcional al tiempo con el freno de contramarcha.
4. **Pared:** carro centrado, mirando hacia una celda libre que tiene pared al fondo. `PASO A`. El centro de la rueda debe quedar a media celda menos 1 cm del borde de la cinta (10 cm con celda de 22, 11 cm con celda de 24).
   - Si le falta: subir `t_alinear` (cada 10 ms ≈ 0.4 cm).
   - Si se pasa con `t_alinear` en 0: bajar `pwm_aprox` de a 10. No bajar de ~130: con 100 los motores no arrancan.
   - **Si el piso tiene pendiente,** hacerlo en la dirección de bajada: es donde más se pasa. En las otras direcciones quedará un poco corto, y eso no afecta.
5. **`GO`** varias veces. Si en algún tramo se tuerce hacia la cinta del lado, subir `kr` (de a 2).

Con la celda de 24 cm de la demo, como punto de partida: `t_celda` ≈ 536 × 24 / 22 ≈ 585.

## Qué falta

- Mezclar el PR de `firmware/ejecutor`. Necesita la aprobación de otro integrante.
- Fijar `COSTO_GIRO` con los tiempos reales: un giro tarda ~1-1.5 s y una celda ~0.6-0.8 s, así que el costo de un giro es ~2, no 0.5 (en `pc/modelo.py` y en el carro).
- Que la rueda no roce la cinta en los giros (arreglo mecánico): es la mayor fuente de pulsos.
- Calibrar en el sitio de la demo, con pilas nuevas y la 9 V de repuesto.
- Los pendientes del grupo están en el Excel (`Organizacion_Agente_Laberinto.xlsx`, en el Drive).

## Reglas del grupo (para quien siga con Claude Code)

- No asignar responsables ni roles a los integrantes: eso lo decide el grupo.
- No hacer push, PR ni merge sin que Daniel lo pida.
- Responder en español.
