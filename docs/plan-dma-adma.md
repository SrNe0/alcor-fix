# Plan: DMA de más de una página por armado (contador con tramos y ADMA)

Estado: **`dma_mode=2` (tramos) decidido e implementado en `alcor.c`, sin probar en hardware** (ver NOTAS.md §10.8 y
`docs/escalera-dma-mode2.md`); ADMA (`dma_mode=1`) sigue siendo solo plan. Medidas de `dma_timing` que lo motivan: NOTAS.md §10.8. Base: NOTAS.md §10 (comportamiento de Windows) y las
medidas de `dma_timing` (NOTAS.md §10.4). Objetivo: acercar SDR104 a los 83/74 MB/s de Windows (Linux: 64,4/44,9).

## 0. Qué hay que decidir con las medidas (fase 1) antes de escribir nada

Con `dma_timing=1`, `bench.sh` da por fase: periodo por página (armada→IRQ + IRQ→re-armado), el ideal del bus
(39,4 µs/página a 208 MHz), huecos entre peticiones y esperas de busy. Lectura de los números:

| Si se ve… | Entonces… |
|---|---|
| (armada→IRQ) ≈ ideal y re-armado ≥ 10 µs | el cuello es el software por página: tramos/ADMA lo eliminan |
| (armada→IRQ) muy por encima del ideal con re-armado pequeño | cuello en la latencia de la IRQ o en la tarjeta: tramos/ADMA ayudan poco |
| histograma con cola > 128 µs en escritura, `tm_dend`/busy grandes | la escritura está limitada por la tarjeta (programación de la flash), no por el DMA |
| hueco entre peticiones > 5 % de la pared | subir `max_blk_count` o revisar el núcleo MMC antes que el DMA |

Si el periodo por página ya está cerca del ideal, **no se implementa nada de lo que sigue**.

## 1. Parámetro `dma_mode` (carga del módulo, solo lectura; por defecto 0)

| Valor | Modo | Escribe 0x0c |
|---|---|---|
| 0 (defecto) | una página por armado (hoy) | no |
| 1 | ADMA: tabla de descriptores en MMIO 0x10 | **sí**, solo dentro de una petición |
| 2 (propuesta, no pedida) | contador de páginas con **tramos** contiguos: 0x05 = N, 0x00 = dirección | no |

Recomiendo hacer **2 antes que 1**: es lo mismo que ya funciona (0x05 y 0x00) con N > 1, no toca 0x0c (el registro
que causó el DPC), y el límite del riesgo es el mismo que hoy (el chip solo lee/escribe las páginas que mapeamos). Si
2 funciona, se miden los beneficios; ADMA solo se justifica si queda margen.

Condiciones comunes para `dma_mode != 0` (si no se cumplen, el módulo pone 0 y lo avisa):
`use_dma != 0`, `CHIP = 0x25`, grupo IOMMU con dominio de traducción, máscara DMA de 32 bits, `dma_sin_iommu = 0`.
En modo armado (`use_dma=2`) solo la petición armada usa el modo nuevo.

## 2. Qué hay que escribir (todo detrás de `dma_mode`, un commit por pieza)

1. **Tramos (modo 2).** Subir el tamaño máximo de segmento del dispositivo PCI para que `dma_map_sg` fusione páginas
   con IOVA contigua; en `alcor_pre_req` aceptar segmentos de múltiplos de 4 KiB, alineados a 4 KiB, y que no
   crucen 4 GiB (`dma_set_seg_boundary`). `alcor_data_set_dma` escribe 0x05 = páginas del segmento y 0x00 = dirección;
   un `DMA_END` por segmento. Lo que ya se verifica hoy (lectura de vuelta de 0x05, puntero vivo en 0x00 al terminar un
   tramo = inicio + N×4096, `dma_ptr_strict`) se mantiene.
2. **Tabla ADMA (modo 1).** `dma_alloc_coherent` de 4608 B (576 entradas de 8 B), una vez; entradas
   `{páginas (16 bits, resto 0), dirección (32 bits)}` por segmento mapeado; escritura de la tabla, barrera, y solo
   entonces MMIO 0x10 = dirección de bus de la tabla (comprobar < 4 GiB), **lectura de vuelta** de 0x10.
   Orden por petición: tabla → 0x10 → 0x6c (bytes totales) y 0x83 (0x41/0xC1) → opcode, argumento, 0x81.
3. **0x0c solo durante la petición.** `alcor_adma_on()` lee 0x0c, guarda el valor, escribe 0x10 justo antes de 0x10/0x6c;
   `alcor_adma_off()` restaura el valor guardado al terminar la petición (también en error y en `remove`). Como Windows
   reescribe 0x0c tras cada reset, un reset del chip deja el modo normal; así un fallo no deja el chip en un modo
   raro entre peticiones.
4. **Validación por software antes de armar** (si falla, la petición va por PIO y se cuenta): nº de entradas ≤ 576;
   suma de páginas × 4096 = bytes de la petición; cada dirección alineada a 4 KiB; ninguna entrada cruza 4 GiB; todas
   dentro del rango mapeado.
5. **Vigilancia.** El watchdog actual (1 s lecturas, 3 s sin progreso en escrituras) se mantiene; con ADMA no hay IRQ
   intermedia, así que el límite es «tiempo ideal de la petición × 4 + 1 s». Ante timeout, `-EIO`, IRQ de error o
   discrepancia: reset DAT/CMD (0x79), `alcor_adma_off()`, `dma_mode` efectivo = 0 **hasta recargar el módulo**
   (bandera pegajosa `dma_mode_off`, con `dev_err`), y el núcleo MMC repite la petición por el camino por páginas.
6. **Contadores** (siempre activos): peticiones y páginas por modo, entradas escritas, validaciones rechazadas,
   IRQ `DMA_END`/`DATA_END` por petición, resets provocados. El `dev_info` de la petición armada indica modo, nº de
   entradas, bytes y contadores de IRQ **sin suponer** cuáles deben salir (son hipótesis de NOTAS §10.5).
7. **Prueba en seco en el host** (programa C con la misma función de construcción de la tabla): nº de páginas con
   direcciones no alineadas, fragmentos de 1 página, de 256, borde de 4 GiB, 576/577 entradas, suma ≠ bytes.

## 3. Escalera de pruebas (cada paso solo si el anterior fue limpio; lecturas primero)

Antes de empezar: arranque limpio, **ningún `mmcblk` montado**, `iommu.strict=1` en la línea del núcleo durante las
pruebas (con vaciado perezoso un destino equivocado podría caer en una página ya reutilizada), `probar.sh` verifica los
dos módulos y la IOMMU. Referencia de cada lectura: el mismo rango leído por PIO dos veces, con sha256 **por página**,
sin páginas de ceros (como `dma_prueba.sh`).

| Paso | Qué | Tamaño | Criterio |
|---|---|---|---|
| 0 | Solo dry-run del host (§2.7) y compilación | — | sin avisos |
| 1 | Modo 2, petición armada de lectura | 8 KiB (tramo de 2 páginas) | hash por página = PIO; sin DMAR/AER/DPC; `0x05` leído = 2; puntero vivo al final = inicio + 8192 |
| 2 | Modo 2, armado | 64 KiB, 256 KiB, 1 MiB | igual; anotar IRQ por tipo y tiempos |
| 3 | Modo 2, producción (`use_dma=1`), `bench.sh` 100 MB lectura y escritura | 1 MiB/petición | sha256 correcto, 0 fallbacks, 0 EIO; MB/s y `dma_timing` frente a la línea base |
| 4 | Modo 1, **configurar la tabla sin DMA**: tabla puesta a cero válida, 0x10 y 0x0c, un comando sin datos (CMD13), restaurar 0x0c | — | el chip sigue respondiendo (`setpci` del VENDOR_ID, CHIP en MMIO 0x7f), sin AER |
| 5 | Modo 1, armado, lectura | 4 KiB con 1 entrada, 8 KiB con 1 entrada de 2 páginas, 8 KiB con 2 entradas | como el paso 1 |
| 6 | Modo 1, armado | 64 KiB, 256 KiB, 1 MiB, también con entradas de 1 página cada una (peor caso) | como el paso 2 |
| 7 | Modo 1, producción, lectura 100 MB | 1 MiB | como el paso 3 |
| 8 | Escrituras (modos 2 y 1 por separado) con la zona de pruebas de `dma_prueba_escritura.sh` (copia, patrón, restauración) | 4 KiB → 1 MiB | patrón idéntico leído por PIO, zona restaurada |
| 9 | `bench.sh` 100 MB escritura con modo ganador; suspend/resume y reinserción | — | sin errores del núcleo |

Un paso que no cumpla su criterio detiene la escalera: no se pasa al siguiente ni se sube el tamaño.

## 4. Red de seguridad y recuperación

**Antes de cada paso:** comprobar con `setpci` que el lector responde (VENDOR_ID 1aea, CHIP 0x25 en MMIO 0x7f) y que
el puerto raíz no tiene errores previos; guardar la hora del journal.

**Vigilante** (como el de `prueba-remove.sh`, que no está en este repositorio): lee el journal cada segundo; si aparece
`AER:`, `DPC`, `MalfTLP`, `DMAR` con fallo de DMA, `not ready`, `can't recover`, `D3cold` o `CHIP 0xff`, la prueba se
aborta, **no se vuelve a cargar ni descargar nada** (un `rmmod` con el enlace caído se queda colgado), se crea
`ABORTADO-REQUIERE-APAGADO.txt` y mientras exista los scripts no ejecutan nada.

**Fallo blando** (timeout, `-EIO`, hash distinto, contador distinto de lo esperado, el chip sigue respondiendo):
1. el driver ya ha hecho reset DAT/CMD, restaurado 0x0c y desactivado el modo nuevo hasta recargar (§2.5);
2. `sudo rmmod alcor` (con la tarjeta sin montar), `modprobe`/`insmod` con `dma_mode=0` (el camino por páginas, que es el
   que se mide hoy y funciona); si la tarjeta no responde, sacarla y meterla;
3. confirmar con `bench.sh` 4 KiB / 1 MiB que vuelve a dar los números de antes.

**Fallo duro** (AER/DPC o chip a 0xff): no tocar el módulo ni la tarjeta; **apagado completo** (no reinicio), arrancar,
borrar el marcador, y volver a empezar con `dma_mode=0`. Los datos de la tarjeta no corren riesgo en las lecturas; en las
escrituras (paso 8) la zona de pruebas tiene copia previa y se restaura desde el arranque limpio con PIO.

**No se hace nunca:** escribir 0x0c fuera de `alcor_adma_on()`; escribir 0x0c con 0x10 sin programar o sin tabla válida
(es la combinación que produjo el DPC, NOTAS §10.6); activar modo 1 o 2 sin IOMMU; subir el tamaño si el anterior falló.

## 5. Qué esperar (hipótesis, para comprobar con las medidas)

Con tramos de N páginas el nº de IRQ por petición pasa de 256 a ~1 y el re-armado deja de estar en el camino crítico,
así que el periodo por página tendería al ideal del bus (≤ 104 MB/s) y la lectura quedaría limitada por la tarjeta.
La escritura (44,9 MB/s frente a 74 de Windows) puede no mejorar si el cuello es la espera de la tarjeta: lo dirán
`tm_dend`, `tm_busy` y la cola del histograma. Nada de esto está medido todavía.
