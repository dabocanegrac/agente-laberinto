# Carro de laberinto · guía de montaje

[Diagrama V2](circuito-v2.svg) · [Referencia anterior](circuito.png)

Guía para el pack 2S, shield ESP32-S3, GY-521 actual, DRV8833 y cámara con buck fijo propio. El esquema muestra las ramas eléctricas. Los cables de retorno se reúnen físicamente en la salida protegida del BMS o en una bornera cercana.

## Lector de batería

Conecta el positivo después del interruptor general a R1. Une el otro extremo de R1 con GPIO 1, R2 y C2. Conecta los extremos libres de R2 y C2 al GND del S3. Los valores medidos y la calibración pendiente figuran en [HANDOFF](HANDOFF.md).

El pin recibe el voltaje del pack dividido por 3,4. A 7,4 V se esperan 2,176 V y a 8,4 V se esperan 2,471 V. Como comprobación de margen del lector, con una entrada hipotética de 9 V y las tolerancias más desfavorables se obtienen 2,685 V. Este cálculo no establece un voltaje de carga.

**Al sustituir las resistencias**, con los motores apagados, ejecuta `SET bat_k 3400` y luego `BAT`. Compara con el multímetro en el jack y ejecuta `BAT CAL <voltios>` sustituyendo el argumento por la lectura real con punto decimal. Comprueba con `BAT` y ejecuta `SAVE` para conservar los ajustes. El S3 recupera los parámetros guardados al arrancar, incluso después de actualizar el firmware. Si aún tienes el divisor anterior, conserva su calibración hasta cambiarlo.

## Lista para montar

| Ref. | Cantidad | Valor | Dónde soldar |
|---|---:|---|---|
| R1 | 1 | 24 kΩ | Positivo conmutado a GPIO 1 |
| R2 | 1 | 10 kΩ | GPIO 1 a GND |
| C2 | 1 | 100 nF cerámico 104 | GPIO 1 a GND |
| C4 | 1 | 10 µF 16 V | 5 V a GND en la CAM |
| C5 | 1 | 100 nF cerámico 104 | En paralelo con C4 |
| C6 | 1 | 1000 µF 25 V electrolítico | VM a GND después del interruptor de motores |
| C7, C8 | 2 | 100 nF 104 sin polaridad | Uno entre terminales de cada motor. Sirven los de poliéster previstos |
| C9, C10 | 2 | 10 µF 16 V y 100 nF | Uno de cada valor entre VCC y GND del GY-521 |
| C1 opcional | 1 | 470 µF 16 V | Entrada DC del shield si hay caídas breves |
| C3 | 1 | 470 µF 50 V | Entrada del buck fijo, entre VIN+ y VIN− |

El negativo de cada electrolítico va a GND. Conservar el desacoplo propio de las placas. Confirmar en el módulo DRV el cerámico de 10 µF junto a VM que recomienda [TI, sección 10](https://www.ti.com/lit/ds/symlink/drv8833.pdf). Si falta, añadirlo junto al chip, aparte de C6. Los valores de reserva son iniciales y dependen del cableado y la carga.

## Distribución física

- Junto al pack, colocar BMS, fusible en el positivo protegido e interruptor general. Elegir el fusible según la corriente prevista y la capacidad del cableado, conectores e interruptores. No puentear el BMS si se desconecta.
- Cerca del eje, montar el DRV con C6 y trenzar cada par de motor. Llevar el retorno de potencia directo al punto común sin pasar por el shield.
- Fijar el GY-521 rígidamente al chasis y alejar su cable I²C del buck fijo y de las salidas de motor. Dejar el divisor junto al S3 y usar la masa local del S3 para la resistencia inferior y C2.
- Llevar 5 V y GND juntos desde el buck fijo al mástil. Mantener C4 y C5 en el extremo de la cámara. Usar solo la salida del buck fijo. Desconectar la CAM del carro al programarla con el adaptador MB.

## Pruebas por etapas

1. Con todo desconectado verificar pines y polaridad. Con motores abiertos y cámara desconectada, encender el general y comprobar que el buck fijo entregue unos 5 V. Apagar antes de recablear. Desconectar el pack para programar por USB.
2. Comparar BAT con el multímetro en el jack. El nodo del divisor debe medir el voltaje real dividido por 3,4. Si la lectura fluctúa, revisar conexiones antes de usar BAT CAL con el valor medido en voltios. [Espressif recomienda filtrado del ADC con 100 nF](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/adc_calibration.html).
3. Probar la CAM con Wi-Fi activo y motores apagados. Medir 5 V en la cámara. Confirmar el firmware cargado en la placa y la corriente de bloqueo de los N20 frente a la capacidad por canal del módulo antes de probar tracción.
4. Elevar las ruedas y probar el sentido de cada motor. Repetir con la cámara activa. Revisar BAT, INFO y los mensajes de reinicio del giro. Si falla solo al arrancar, medir en el jack y en la CAM. Un multímetro puede perder picos breves. Si hay caída sostenida, revisar pack, contactos y reguladores antes de añadir capacidad.
5. Probar bajo carga en el piso y recalibrar giros y tiempo por celda. El código local selecciona DRV8833 y limita el PWM según la tensión estimada con v_motor=600 y v_caida=30 por defecto. Confirmar los valores guardados. Este límite promedio no limita la corriente de bloqueo.

## Mástil y cámara desmontable

[Altura y campo de visión](montaje-camara.svg) · [Despiece del pivote](pivote-escuadras.svg) · [Zócalo y conexiones](circuito-v2.png)

1. Presenta las piezas antes de cortar. Prueba una baquelita de 60 × 65–75 mm y selecciona los agujeros del chasis que permitan girarla sin rozar los pilares. Las medidas dependen del flex y de las escuadras.
2. Atornilla una L fija a cada pilar y dos L móviles detrás de la baquelita. Alinea los ejes. En cada lado monta desde afuera tornillo, arandela plana, L fija, arandela de caucho, L móvil, arandela plana y tuerca autofrenante. Comprueba el largo y la rosca antes de comprar.
3. Suelda dos tiras hembra de 8 contactos. Con el módulo retirado, suelda los cuatro cables por debajo a las patas del zócalo. Identifica las patas por continuidad, pues la vista inferior queda invertida. En baquelita de islas independientes debes hacer cada puente. C4 y C5 quedan junto al zócalo.
4. Si el flex sobresale, fija el respaldo rígido de la OV2640 sobre la baquelita, centrado por encima de la placa, con cinta doble faz aislante. Deja holgura y evita pliegues. Los dibujos del pivote simplifican la posición del sensor. Gira el conjunto completo y sujeta los cables al mástil con holgura para el giro.
5. Con el carro centrado, apunta al centro de la celda siguiente. Mide la altura real del lente y su distancia horizontal al objetivo. El ángulo bajo la horizontal es arctan(altura / distancia). Con celda de 24 cm, lente 4 cm por delante del centro y altura de 20 cm, empieza en 45°. Ajusta hasta ver izquierda, derecha y fondo de la celda siguiente.
6. En el [visor](http://192.168.4.50/) comprueba que la parte superior corresponda al fondo. Empieza con el flash apagado. Compara los porcentajes de píxeles oscuros con y sin cinta en cada región y repite con el flash encendido. Elige la iluminación que mejor separe ambas lecturas. Aprieta los pivotes y termina de ajustar regiones y umbral.

| Zócalo de la CAM | Cable sugerido | Destino |
|---|---|---|
| 5V | Rojo | buck fijo OUT+ |
| GND | Negro | buck fijo OUT−, con masa común al S3 |
| IO14 TX | Azul | GPIO 11 RX del S3 |
| IO13 RX | Verde | GPIO 12 TX del S3 |

La [CAM](../arduino/camara/camara.ino) espera `PAREDES?` a 115200 baudios. Queda pendiente integrar la consulta en el S3. Para retirar la placa, desconecta la alimentación y libera el flex si el sensor queda fijo en el soporte.

## Compras con repuestos

Descuenta lo que ya tienes. La tabla de montaje indica las cantidades instaladas.

- [ ] Resistencias de ¼ W al 1 % — 5 de 24 kΩ y 5 de 10 kΩ.
- [ ] 10 cerámicos de 100 nF (104) de 50 V y 2 cerámicos de 10 µF de 16 V para comprobar o completar el desacoplo del DRV.
- [ ] Electrolíticos de 16 V — 2 de 10 µF, 2 de 220 µF y 3 de 470 µF. Otros 2 de 1000 µF de 25 V.
- [ ] 2 baquelitas universales de 7 × 9 cm, 2 tiras hembra de 8 contactos y una macho opcional de 4, paso 2,54 mm. Cables Dupont según los extremos, estaño, flux y termorretráctil.
- [ ] Cable de potencia rojo y negro (1 m de cada uno, sección según corriente), cable flexible de señales de 26 AWG, 4 borneras de dos polos y jack macho de 5,5 × 2,1 mm.
- [ ] Pack 2S con 2 celdas 18650 compatibles y 2 portapilas, BMS HW-391, buck fijo, 2 interruptores, portafusible 5 × 20 mm y 3 fusibles lentos. Amperaje pendiente de dimensionar.
- [ ] 4 escuadras de 15 o 20 mm, 4 extensiones de pilar de 40 o 50 mm si hacen falta, cinta doble faz fina y amarras.
- [ ] Si las roscas son M3, 10 tornillos de 8 mm, 10 de 12 mm y 6 de 16 mm, 4 tuercas autofrenantes, 15 normales, 20 arandelas planas y 4 de caucho. Broca de 3,2 mm para agujeros de paso.
- [ ] Verificar módulos existentes — S3 y shield, ESP32-CAM con OV2640 y adaptador MB para programar, DRV8833, GY-521, tres TCRT5000 y dos N20.
