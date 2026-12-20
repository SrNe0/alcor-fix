# CAMBIOS (fase 2, versión `alcor-fix-0.1`)

Las fuentes originales de Linux 7.3.9 (kernel.org stable) no se incluyen en este repositorio. Los modificados están en `src/`
(`make` en `src/`; salen `alcor_pci.ko` y `alcor.ko`, `modinfo -F version` → `alcor-fix-0.1`;
al cargar, el dmesg dice «alcor-fix: ... probe (modulos modificados)»).
Los includes pasan de `<linux/alcor_pci.h>` a `"alcor_pci.h"` para usar el header local.
Todos los registros y valores salen de NOTAS.md; los números son las secciones de ese archivo.

## Diagnóstico del reinicio (sin sección de NOTAS: es nuevo)
- `alcor_trace()` (alcor_pci.c): lee BAR0 y COMMAND con `pci_read_config` y los imprime en cada paso de
  probe, chip_init, hw_init, set_ios, cada comando (`request: CMDn`) y cada paso de `power_on`.
- Tras **cada escritura MMIO** (`alcor_write8/16/32/32be`) se lee BAR0 y se compara con el inicial.
  Si cambia: mensaje `*** REINICIO DEL CHIP` con las últimas 4 escrituras (registro, ancho, valor, hace cuántos µs).
  Se avisa una sola vez. El criterio es **BAR0**, no el bit Mem (que se lee siempre 0).
- Estado compartido en `struct alcor_dbg` (puntero en `priv`), porque `mfd_add_devices` copia `priv` al hijo.
- Parámetro `trace=0` en alcor_pci lo desactiva.

## alcor_pci.c
| Cambio | NOTAS |
|---|---|
| ASPM: `alcor_aspm_off()`. Llama a `pci_disable_link_state`, relee LnkCtl y, si quedan bits 1:0, los borra a mano (primero dispositivo, luego root port). Se ejecuta **al inicio del probe** (antes de tocar MMIO), en resume y antes del encendido de la tarjeta. Antes se llamaba al final del probe. Log de LnkCtl antes y después. | 3.1, 7.A.1 |
| Identificación: 0x7f=0 → REV, 0x7f=1 → CHIP; log de REV, CHIP, 0x77, 0xeb, 0xf3. CHIP=0x25 y REV=0x28 → variante A; CHIP=0x25 y otro REV → B (se anota B2 si REV≠0xA8). Otro CHIP → sin ajustes de 6625. Parámetro `force_variant` (1=A, 2=B) solo para pruebas. | 1, 7.A.3 |
| `alcor_chip_init()` (probe y resume, antes de DETECT_EN): PLL 0x1a5=0x03 y 0x1a8=0x2de4. **A**: 0x5a bit7=0, bit6=1; 0x52 \|= 0x04. **B**: 0xf1 calculado desde 0xeb; 0x52 = 0x04. 0x74 = 0x30. | 2.3, 2.1, 2.10, 7.A.4, 7.B.11-12 |

## alcor.c
| Cambio | NOTAS |
|---|---|
| Encendido de la familia 6625 (`alcor_power_on_6625`): apagado previo (0x7a, 0x70, 0x85) + 10 ms; 0x75=1; 0x85=0; 0x86 = 0x10 (A) / 0x00 (B) en vez de 0x20; 0x82=0; 0x86 &= 0x3f; reloj de identificación; 0x70 \|= 1; 20 ms; 0x7a \|= 1; 0x83=0x80; 20 ms; 0x69=0x7d. Se quitan la doble programación del reloj y los 100 ms. | 2.6, 7.B.9 |
| Reloj (`alcor_set_clock_6625`): tabla por MHz (identificación 0x72=0xC701), 0x88, bit X2 con ≥60 MHz, pad drive por banda (0x01/0x00/0x00, 0x22/0x02/0x00, 0x43/0x04/0x00), PLL 0x1a6/0x1aa en cada cambio (0x5e35 o 0x6e98 con ≥208 MHz; 0x1aa=0x40). Orden elegido: pads → PLL → 0x72 → 0x88 (el orden de 0x88 es hipótesis). Reloj 0 sigue escribiendo 0x72=0. | 2.2, 2.3, 2.4, 7.B.10-11 |
| `hw_init`: 0x74=0x30 y pads 0x01/0x00/0x00 (en vez de 0 y 0x44/0x44/0x00); DETECT_STATUS 0x00 y luego 0x80. | 2.10, 7.A.5, 7.B.12 |
| `MMC_CAP2_NO_MMC`. | 7.B.8 |
| Sin UHS: **se quitan todos los caps UHS, incluidos SDR12 y SDR25**, no solo SDR50/SDR104/DDR50. Motivo: `mmc_host_can_uhs()` es cierto con cualquiera de ellos, y el núcleo pediría S18R en ACMD41 y negociaría 1,8 V. Es una desviación de lo que pediste; se revierte en una línea. | 7.B.13 |
| PIO forzado (`force_pio=1` por defecto; `pre_req` no mapea DMA). | 7.C.18 |

Todo lo anterior solo se aplica si `variant != NONE`; con otro CHIP el comportamiento es el original.

## No incluido todavía
Orden de armado de datos (7.C.15), CMD_XFER_CTRL 0x10 solo en CMD12 (7.C.16), polaridad de WP en A (7.C.17),
CLK_DELAY por frecuencia (7.C.19), espera de 20 µs tras cada comando (2.6 punto 13), CMD11/`card_busy`,
MSI (7.A.6), AER (7.A.7), L1SS/LTR/RTD3, 0x0c=0x10, MMC según 0xf3.

## Mejoras (0.1, segunda tanda)
- probar.sh: aborta si BASE_ADDRESS_0 de 02:00.0 ≠ b4400004 antes de cargar; añade `lsblk | grep mmc` al final del log.
- alcor_pci probe: si BAR0 ≠ `pci_resource_start(pdev,0)` lo reescribe (BAR0 y BAR1 si es 64 bits) y lo registra; el BAR0 restaurado pasa a ser la referencia de la detección de reinicio. Si CHIP lee 0xff, el probe falla con -ENODEV.
- alcor_irq: INT_STATUS = 0xffffffff se trata como «dispositivo desaparecido»: IRQ_NONE y un solo mensaje (`gone_logged` en `alcor_dbg`).

## Tercera tanda (0.1)
**Logs → dev_dbg.** Todos los logs de depuración (trazas BAR0/COMMAND, pasos del encendido, ASPM, set_ios, request, etc.) son `dev_dbg`: se ven con dynamic debug. Queda un solo `dev_info`, en el probe de alcor_pci: `CHIP=0x25 REV=0xb8 variante B (B2)`. Siguen como `dev_err/dev_warn` los avisos de error reales (reinicio detectado, BAR0 restaurado, CHIP 0xff, INT_STATUS 0xffffffff). El parámetro `trace` de alcor_pci pasa a 0 por defecto (el detector de reinicio hace una lectura de configuración por escritura MMIO); `probar.sh` carga con `dyndbg=+p trace=1`.

**ASPM (3.1).** `alcor_aspm_off()` borra primero LnkCtl[1:0] directamente (dispositivo y luego root port) y solo si queda algún bit llama a `pci_disable_link_state`, una sola vez por dispositivo. Ya no sale «can't disable ASPM».

**Inicialización a 400/300/200 kHz (2.3, 2.4, 2.6 p.13).**
- Comparación con 2.6: apagado previo 10 ms, POWER→20 ms→OUTPUT→0x83=0x80→20 ms, 0x69=0x7d y CLK_DELAY B = 0x00 ya coincidían (confirmado en el log: 8a→8b = 21 ms, 8c→9 = 21 ms).
- Diferencia real encontrada: el núcleo llama a `set_ios()` entre comandos (20 veces en el log; p. ej. justo tras CMD0) y `alcor_set_clock_6625` reescribía cada vez pads, PLL (0x1a6/0x1aa) y 0x72 con el mismo reloj. Windows lo hace solo en un cambio de reloj. Ahora se guarda el último 0x72 (`last_sel`) y no se reprograma si no cambia; se fuerza en el encendido y en `hw_init`.
- Añadidos los 20 µs antes de cada comando a reloj de identificación (`cmd_delay_us`, def. 20). Es la única espera de 2.6 que faltaba, pero el hueco real entre comandos ya es ~0,8 ms, así que por sí sola no debería cambiar nada.
- Parámetros para probar sin recompilar (alcor): `pwr_off_ms` (def. 10), `pwr_settle_ms` (def. 0), `cmd_delay_us`.
- Diagnóstico: cada comando registra al terminar `CMDn done: err=… resp0=…`.

## Cuarta tanda: probar.sh (sin cambios en el driver)
- Aborta si hay algún `/dev/mmcblk*` (con o sin particiones) en `/proc/mounts`.
- Captura el kernel con `dmesg --follow-new` en segundo plano desde antes de descargar los módulos, a `logs/<fecha>.dmesg-raw.txt`; espera a ver la marca antes de seguir. Se detiene al final (y en cualquier salida por `exit`, con `trap`).
- El dmesg filtrado (alcor|mmc|aer) sale de esa captura; si está vacía, las últimas 300 líneas del `dmesg` filtrado.
- Resumen final: nº de «error -110», nº de `CMDn done`, los que tienen err≠0 (con recuento), líneas «new … card»/«removed», avisos de reinicio y tamaño de mmcblk0 según lsblk.
- `alcor.ko` se carga con `dyndbg="+p;func alcor_trf_block_pio -p"`: todo activo salvo el mensaje «PIO, … block size» (uno por bloque). Además se escribe `module alcor func alcor_trf_block_pio -p` en `/sys/kernel/debug/dynamic_debug/control` y se imprime su estado en el log. Siguen activos, una vez por comando, «send CMD», «xfer ctrl», «RSP0», «prepare DATA», `request:` y `CMDn done`.

## Quinta tanda
**Tiempos de encendido por defecto (2.6 p.1, p.8–9; medido).** `pwr_off_ms` pasa de 10 a **100** y `pwr_settle_ms` de 0 a **50** (siguen siendo parámetros de alcor.ko). Prueba en el hardware con `pwr_off_ms=100 pwr_settle_ms=50`: la tarjeta se inicializa al primer intento, sin ningún `error -110`, en 3 de 3 pruebas (comprobado con journalctl). Sin ellos fallaba el primer intento: ACMD41 devolvía busy (0x00ff8000) dos veces y luego CMD55 daba -110 cuatro veces, como si la tarjeta perdiera alimentación durante su inicialización interna. NOTAS.md dice 10 ms de apagado previo (valor de Windows); el núcleo Linux apaga la tarjeta solo ~1 ms antes de llamar a `set_ios`, y estos valores mayores compensan, sin que sepamos aún cuál de los dos pesa más. Pendiente: probar cada uno por separado.

**probar.sh**
- Log del kernel con `journalctl -k --since "<inicio>" -o short-monotonic` (se guarda la hora de inicio antes de descargar los módulos); el resumen sale de ahí. Se elimina la captura con `dmesg --follow-new` y la marca. El journal completo queda en `logs/<fecha>.journal.txt`; si está vacío, se usan las últimas 300 líneas de dmesg.
- Por defecto se apagan por dynamic debug los dev_dbg originales «PIO, … block size», «send CMD»/«xfer ctrl» (`alcor_send_cmd`), «prepare DATA» (`alcor_prepare_data`) y «RSP0/RSP1,2,3» (`alcor_cmd_irq_done`). `VERBOSE=1` los activa todos. El log muestra el estado de esas funciones en el control de dynamic debug.
- La comprobación de `/dev/mmcblk*` montado ya existía (se ejecuta antes de tocar nada); se verificó el patrón contra `/proc/mounts` de ejemplo (mmcblk0 y mmcblk0p1).

## Sexta tanda: debounce de la detección de tarjeta (sin sección de NOTAS)
**Síntoma** (`logs/20261219-120752.journal.txt`): justo tras `mmc0: new high speed SDHC card`, a los ~20 ms, llega `card removed` (CMD18 y seis CMD13 con err=-123), unos 13 ms después `card inserted`, y reinicialización completa. Antes ya salían tres `card inserted` seguidos. Es rebote del pin de detección mientras la tarjeta termina de asentarse. Los seis CMD13 fallaban porque `alcor_get_cd()` leía el pin en crudo (ausente) durante el rebote, y el IRQ cancelaba la petición en curso.

**Cambio** (alcor.c, parámetro `detect_delay_ms`, def. 200, 0644):
- `alcor_cd_irq()` ya no cancela nada ni avisa al núcleo: reinicia con `mod_delayed_work` una ventana de `detect_delay_ms` (cada flanco la reinicia, así solo cuenta el estado final).
- `alcor_cd_work()`, al vencer la ventana, lee DETECT_STATUS. Si coincide con el estado ya confirmado, el cambio se revirtió y se ignora (`deteccion: cambio revertido, ignorado`). Si no, lo confirma, cancela la petición en curso solo si la tarjeta ya no está (-ENOMEDIUM, como antes) y llama a `mmc_detect_change(mmc, 0)`.
- `alcor_get_cd()` devuelve el estado confirmado (`cd_state`), no el pin en crudo; así los comandos durante un rebote no fallan por -ENOMEDIUM.
- `hw_init` fija `cd_state` y programa una comprobación tras la ventana (también en resume). Los trabajos se cancelan en remove y suspend.

**Limitaciones.** Una extracción real tarda ahora hasta `detect_delay_ms` en notificarse, y una transferencia en curso con la tarjeta ya fuera acaba por error del propio chip (timeout), no por -ENOMEDIUM inmediato. Con `detect_delay_ms=0` se acerca al comportamiento anterior (la comprobación va por el workqueue, no en el hilo de la IRQ).

## Séptima tanda
**Workqueue obsoleta.** `queue_delayed_work(system_dfl_wq, …)` / `mod_delayed_work(system_dfl_wq, …)` en lugar de `schedule_delayed_work` y `system_wq` para `cd_work` (debounce) y también para `timeout_work` (original, usaba `schedule_delayed_work` y habría dado el mismo aviso). `system_dfl_wq` existe en las cabeceras 7.3.9 (`workqueue.h`). Compila sin avisos.

**DKMS (`dkms/`).** Paquete `alcor-au6625`, versión 0.1: `dkms/alcor-au6625-0.1/{dkms.conf,Kbuild,Makefile,alcor.c,alcor_pci.c,alcor_pci.h}`, `dkms/sincronizar.sh` (copia `src/` al árbol DKMS) y `dkms/README.md` con instalación, comprobación, prioridad de módulos (`depmod`: `updates` antes que `kernel`) y desinstalación. Instala en `updates/dkms`, `AUTOINSTALL=yes`. Se comprobó la compilación como lo hará DKMS (`make -C <build> M=<copia> modules`, en una copia del scratchpad). No se ha ejecutado `dkms`.

## Fase de velocidad (rama `velocidad`, partiendo de f2736fc)

### 8.1 `alcor_after_write`: sin coste con `trace=0`
Cada `alcor_write8/16/32` tomaba un spinlock con irqs desactivadas y llamaba a `ktime_get_ns()` para anotar la escritura en el anillo de depuración **incluso con `trace=0`**, aunque el anillo solo se lee al detectar un reinicio (que solo se comprueba con `trace=1`). Ahora `alcor_after_write` sale antes si `trace=0`. No cambia ningún valor escrito. Efecto esperado: pequeño (unas 6 escrituras por bloque × decenas de ns), pero es gratis.

### 8.2 Diagnóstico de la velocidad PIO (`pio_stats`; no cambia el comportamiento)
**Datos de partida.** `logs/20261219-121255.journal.txt`: 99 lecturas (CMD17/18) con mediana de **3,5 ms por CMD18 de 8 bloques (4 KiB), ≈0,44 ms por bloque**, con ~0 ms de coste fijo (un CMD18 de 1 bloque tarda 0,5 ms). En el bus, 512 B a 50 MHz × 4 bits son ~20 µs. Los otros ~420 µs por bloque son del anfitrión. Escritura medida por el usuario: 4 MB/s ≈ 128 µs/bloque; lectura 1,4 MB/s ≈ 365 µs/bloque (razón 3:1).

**Modelo a partir del código (NO medido en el hardware; no puedo cargar módulos).** Por cada bloque leído por PIO el driver hace:
1. IRQ `READ_BUF_RDY`: 1 lectura de INT_STATUS, 1 escritura de vuelta y **128 lecturas de 32 bits** de MMIO 0x08 (`ioread32_rep`).
2. IRQ `DATA_END` separada: `alcor_data_irq_done()` sale justo después del caso `READ_BUF_RDY` (`return 1`), así que el `DATA_END` no puede venir en la misma IRQ. Esa segunda IRQ lee INT_STATUS y rearma el bloque siguiente (escribe BLOCK_SIZE y DATA_XFER_CTRL).
Las lecturas MMIO a un dispositivo PCIe son *non-posted* (la CPU espera la ida y vuelta, ~1–3 µs cada una en memoria UC), y las escrituras son *posted*. ≈130 lecturas × ~3 µs ≈ 0,4 ms: coincide con los 0,44 ms medidos y explica que **leer sea ~3 veces más lento que escribir** (128 escrituras posted por bloque no esperan a la respuesta). Predicción comprobable: `stat_rd_ns / stat_rd_blocks` ≈ 350–400 µs, `stat_irq_buf` ≈ `stat_irq_dend` ≈ bloques, y `data_ns` ≈ `irq_ns` (el tiempo no se pierde en esperas entre IRQ).

**Instrumentación.** `pio_stats=1` (0644) activa contadores globales (`/sys/module/alcor/parameters/stat_*`, ns): IRQ propias y tiempo en el handler, IRQ por tipo (buf/data_end/dma_end/cmd/wake), hilo de la IRQ, bloques y tiempo en `ioread32_rep`/`iowrite32_rep`, y tiempo de pared por petición con datos. `bench.sh` los lee antes y después. Con `pio_stats=0` el coste es una comprobación de un `bool`.

**¿Ineficiencia barata en la lectura PIO?** Solo la de 8.1 (sin efecto apreciable). No hay más:
- Quitar la segunda IRQ por bloque (releer INT_STATUS dentro del handler en vez de salir) ahorraría una latencia de IRQ (decenas de µs) frente a ~380 µs de lecturas: ≤10 %, y toca la máquina de estados. No lo hago sin medir.
- Leer con 64 bits para reducir a la mitad las ida y vuelta no es válido: 0x08 es un puerto FIFO y 0x0c es otro registro (`AU6621_DMA_CTRL`); una lectura de 8 bytes leería también 0x0c.
- Conclusión: el límite es el número de lecturas MMIO por bloque; la solución real es DMA (8.3).

### 8.3 DMA de la familia 6625, modo de estilo 6621 por páginas (`use_dma`, por defecto 0)
**Elección (NOTAS §4).** Hay dos candidatos: contador de páginas (0x0c=0x10, 0x05 = nº de páginas, 0x00 = dirección) y ADMA (tabla en 0x10). Se elige el primero, en su variante más simple: **una página de 4 KiB por disparo**, que es el camino que `alcor.c` ya implementa (`alcor_data_set_dma`: dirección en 0x00 y la siguiente página en cada IRQ `DMA_END`), con `0x05 = 1` como el 6621 y `0x0c = 0x10` como Windows. Motivos: reutiliza código ya probado en el 6601/6621 y NOTAS **no** describe cómo termina la tabla ADMA (¿nº de entradas?, ¿marca de fin?), y un descriptor mal formado podría hacer que el chip escriba en memoria que no es suya. Siguiente paso, si funciona: contador de páginas con N páginas contiguas, o ADMA.

**Parámetro** `use_dma` (se fija al cargar; `probar.sh`: `PARAMS_ALCOR="use_dma=2"`):
- `0` (def.): PIO, y rige `force_pio` como antes. Nada cambia respecto a f2736fc.
- `2`: DMA solo en lecturas (CMD18). **Probar primero esto**: si el DMA estuviera mal, una lectura puede ensuciar RAM pero no la tarjeta.
- `1`: DMA en lecturas y escrituras (CMD18/CMD25).
Solo se usa DMA en las peticiones que ya cumplían las condiciones del driver (CMD18/CMD25, ≥ 4 KiB, todos los segmentos de exactamente 4096 B y offset 0); el resto va por PIO.

**Registros (solo variante ≠ NONE y `use_dma ≠ 0`).** `hw_init`: 0x05 = 1 en vez de `cfg->dma`; MMIO 0x0c = 0x10 al iniciar y **tras cada reset 0x79** (`alcor_reset`), como Windows (§2.10, §4).

**API DMA — dos correcciones de fondo** (afectan solo cuando hay DMA):
1. **Dispositivo correcto.** El driver mapeaba con `host->dev`, que es el dispositivo *plataforma* hijo de MFD, sin grupo IOMMU ni ops DMA propios; el chip PCIe hace el DMA a través del dispositivo PCI. Con IOMMU activo, las direcciones mapeadas con el hijo no existirían para el chip. Ahora `dma_map_sg`/`dma_unmap_sg` usan `&pdev->dev` del PCI (`alcor_dma_dev()`), y el límite de segmento también se fija ahí.
2. **Alineación.** `dma_set_min_align_mask(…, 4095)` para que swiotlb, si rebota (RAM > 4 GiB con máscara de 32 bits, `AU6601_SDMA_MASK` ya fijada en `alcor_pci`), conserve la alineación de 4 KiB. Tras `dma_map_sg` se comprueba que haya tantos segmentos como antes, cada uno de 4096 B y con dirección alineada a 4 KiB; si no, se desmapea y esa petición va por PIO.

**Riesgos conocidos (no verificados en hardware).**
- El comentario de `alcor_pci.h` dice que el motor del 6621 *se dispara por cambio de dirección*: dos páginas seguidas con la misma dirección lo dejarían parado. Con E/S directa de `dd` reutilizando el mismo buffer podría ocurrir entre peticiones. El contador `stat_dma_same_addr` (con `pio_stats=1`) cuenta cuándo se repite la dirección; si aparecen timeouts de 10 s (`Timeout waiting for hardware interrupt`) y ese contador sube, esa es la causa.
- No sé si el SDMA de estilo 6601/6621 funciona igual en el 6625 (NOTAS §8, dudas abiertas).
- El camino de escritura DMA (`use_dma=1`) es el de mayor riesgo para los datos de la tarjeta: usar solo con la tarjeta de pruebas.

### 8.4 `bench.sh` (sin sudo)
`./bench.sh [/run/media/$USER/SDCARD]`; `SIZES` (def. `4096 1048576 104857600`), `REPS` (def. 1). Por tamaño: datos aleatorios locales → sha256 → `dd bs≤4M oflag=direct conv=fsync` a la tarjeta (tiempo de escritura real, con fsync) → `dd iflag=direct | sha256sum` (lee de la tarjeta, no de la caché de páginas; ese tiempo incluye el hash, mucho más rápido que la tarjeta) → comparación. **Se detiene al primer hash distinto**, deja el archivo malo en la tarjeta y sale con código 1. Si el módulo se cargó con `pio_stats=1`, imprime por fase los IRQ/bloque, µs/bloque en `ioread32_rep`/`iowrite32_rep`, tiempo en el handler y en el hilo, y para DMA las páginas y `dma_same_addr`. Al final cuenta mensajes de error del kernel durante la prueba (si `journalctl` lo permite sin sudo). Aborta si el punto de montaje no es un `mmcblk` (`BENCH_FORCE=1` lo salta, solo para probar el script) o falta espacio.
Verificado en seco, sin tarjeta: en tmpfs con tamaños pequeños, y la ruta de fallo con un `sha256sum` falso (para en el primer hash distinto, conserva el archivo, código 1).

**Protocolo sugerido** (cada paso recargando los módulos con `probar.sh`, tarjeta desmontada; `sudo PARAMS_ALCOR="…" ./probar.sh`):
1. `pio_stats=1` (PIO, referencia): confirma o desmiente el modelo de 8.2 (`bench.sh`).
2. `pio_stats=1 use_dma=2` (DMA solo lectura): ver si `dma_pages`>0, la velocidad de lectura y que no haya `Timeout waiting for hardware interrupt` (si lo hay y `dma_same_addr`>0, ver riesgos de 8.3).
3. `pio_stats=1 use_dma=1` (DMA lectura y escritura), solo si el 2 fue limpio.

## Novena tanda: arreglos de los scripts (rama `velocidad`)

### 9.1 probar.sh: cargar siempre los dos módulos de `src/`
**Fallo** (`logs/20261219-124019.txt`): tras `insmod src/alcor_pci.ko`, `alcor_pci` crea el hijo MFD `alcor_sdmmc` y udev carga *su* `alcor` por el alias de la plataforma (el de `updates/dkms`, versión 0.1 instalada); entonces `insmod src/alcor.ko` fallaba con «File exists». Se probó `alcor_pci` nuevo con `alcor` viejo (de ahí `use_dma=?`, `pio_stats=?`, y los timeouts/-110 de esa prueba, que no valen).
**Arreglo.** (a) Si `insmod src/alcor.ko` falla y hay un `alcor` cargado, se descarga ese (el de udev) y se reintenta, hasta 15 veces cada 0,2 s. Una vez cargado el de `src/`, el alias de udev ya no puede cargar otro (mismo nombre). (b) Verificación obligatoria: se compara el `srcversion` de `/sys/module/{alcor_pci,alcor}` con el de `modinfo -F srcversion src/*.ko`, se muestra en el log y **se aborta** si alguno no coincide. (c) La misma comprobación se repite en el RESUMEN. Los `srcversion` de los módulos DKMS instalados (`F6B66D7E…`/`DA621DEC…`) difieren de los de `src/` (`C1E92421…`/`9EB20CC7…`), así que la comprobación distingue una combinación mezclada.
No se toca nada fuera de la carpeta (no se escribe en `/etc/modprobe.d`).

### 9.2 bench.sh: locale y resultado de fases incompletas
**Fallo 1: `value too great for base (error token is "062916")`.** Con `LC_NUMERIC=es_CO.UTF-8` `$EPOCHREALTIME` usa coma decimal (`1797702194,298974`); `${EPOCHREALTIME/./}` no la quitaba y la aritmética de bash trataba la coma como operador (el token `062916` se leía como octal). Reproducido en este equipo. Ahora: `export LC_ALL=C` al inicio (también arregla el punto decimal de `awk`), y `ahora_us()` quita `.` o `,`, comprueba que queden solo dígitos (si no, usa `date +%s%N`) y convierte en base 10 (`10#`).
**Fallo 2: «todos los hashes coinciden» sin haber completado nada.** Ahora se cuentan las fases esperadas (`tamaños × REPS`) y las completadas con hash correcto. Cualquier error de `dd` (tras el reintento sin `direct`), tiempo no válido o hash distinto marca `FALLO`, anota la fila como `FALLO (motivo)` y detiene la prueba. `RESULTADO: todos los hashes coinciden (N de N)` solo sale si se completaron todas; si no, `RESULTADO: FALLO` y código 1. Los errores previos (`die`) también imprimen `RESULTADO: FALLO`.
**Aviso nuevo:** si el `alcor` cargado no tiene el parámetro `use_dma` (es decir, no es el de `src/`), bench.sh lo avisa al principio.
Probado en seco con `LC_NUMERIC=es_CO.UTF-8`: éxito (rc 0), fallo simulado de escritura con un `dd` falso (rc 1, 0 de 2 completadas), y hash distinto con un `sha256sum` falso (rc 1, se detiene, conserva el archivo).

### 9.3 `alcor_pci` ↔ `alcor`: control de ABI (no depender de combinaciones mezcladas)
**Comprobación estática del par nuevo** (sin cargar nada): todos los símbolos `alcor_*` que necesita `alcor.ko` (`alcor_aspm_off`, `alcor_trace`, `alcor_read8/32/32be`, `alcor_write8/16/32/32be`) los exporta `alcor_pci.ko` de `src/`; `modinfo -F depends` = `alcor_pci,mmc_core`; mismo `vermagic` (7.3.9-arch1-1). `alcor_pci.h` no cambió desde f2736fc, por eso el `alcor` viejo de DKMS *sí* se enlazaba con el `alcor_pci` nuevo sin errores y la prueba mezclada «funcionaba» a medias: el fallo era silencioso.
**Control.** `alcor_pci` exporta `alcor_fix_abi` (`"alcor-fix-abi-2"`, definida en `alcor_pci.h`, que comparten los dos módulos) y `alcor` la compara en el probe de la plataforma: si difiere, `dev_err` explícito y `-ENODEV`. Un `alcor_pci` sin el símbolo (p. ej. el de DKMS 0.1) ni siquiera deja cargar el `alcor` nuevo («Unknown symbol»). Subir el número al cambiar `struct alcor_pci_priv`, `struct alcor_dbg` o las funciones exportadas. Contra el caso inverso (`alcor` viejo con `alcor_pci` nuevo) protege la verificación de `srcversion` de `probar.sh` (9.1).
**Pendiente de verificar en hardware:** que el par nuevo funcione de extremo a extremo; no puedo cargar módulos. `probar.sh` ya garantiza que se prueban los dos de `src/`.

### 9.4 probar.sh: no probar binarios viejos
Los `.ko` están versionados en git. `probar.sh` aborta antes de tocar nada si `src/alcor.c`, `src/alcor_pci.c` o `src/alcor_pci.h` son más nuevos que el `.ko` correspondiente («ejecuta make en src/») o si el `vermagic` del `.ko` no es el del kernel en ejecución.

## Décima tanda (rama `velocidad`)

### 10.1 `remove`: quitar el host MMC antes de apagar el hardware
**Fallo** (logs `124938` y `130229`): `rmmod alcor` con tarjeta insertada tardaba ~41 s (`CMD7 done: err=-110` ×4, un `Timeout waiting for hardware interrupt` de 10 s cada vez) y hasta ~267 s si había una inicialización en curso (`task rmmod blocked for more than 122 seconds` en `mmc_stop_host → cancel_delayed_work_sync`). `alcor_pci_sdmmc_drv_remove()` llamaba a `alcor_hw_uninit()` (que enmascara las IRQ) **antes** de `mmc_remove_host()`, que aún envía comandos al quitar el host; sin IRQ, cada uno esperaba al `timeout_work`.
**Cambio.** Orden nuevo: cancelar `cd_work` → `mmc_remove_host()` (IRQ activas) → `alcor_hw_uninit()` → `synchronize_irq()` → cancelar `cd_work` y `timeout_work` de nuevo (una IRQ de detección durante el remove podría reencolar `cd_work`).
**¿Es un error del driver original?** Sí, el mismo orden está en Linux 7.3.9 (`drivers/mmc/host/alcor.c:1127-1128`: `alcor_hw_uninit(host); mmc_remove_host(mmc);`). **Candidato a parche upstream** (`mmc: alcor: remove the host before masking interrupts`). Solo se manifiesta con tarjeta insertada o inicialización en curso al descargar el módulo, por eso pasa desapercibido.

### 10.2 DMA: no escribir MMIO 0x0c y verificar contador y dirección antes de cada DMA
**Causa del reinicio del chip con `use_dma=2`** (log `130229`): `alcor_dma_hw_setup()` escribía MMIO 0x0c = 0x10 siempre. NOTAS 2.10 (l.257) y 5 (l.326) lo dan «si ADMA está activo»; aquí solo se usa el modo de contador de páginas. El primer CMD18 con DMA produjo un TLP de escritura mal formado (`MalfTLP`, cabecera `0x40000020 0x020001ff 0x00000076`) → DPC en 00:1b.0 → reinicio del chip (hipótesis, no demostrada).
**Cambios.**
- Eliminada `alcor_dma_hw_setup()` y sus llamadas (hw_init y `alcor_reset`): **0x0c ya no se escribe nunca**.
- Nueva `alcor_dma_program()`: escribe el contador (MMIO 0x05, 16 bits = 1 página) y luego la dirección (MMIO 0x00), **y los lee de vuelta**. Si no coinciden, `dev_warn_ratelimited`, y esa petición se hace por PIO (`host->dma_fallback`, contador `stat_dma_fallbacks`). Se comprueba en cada página, también en las re-armadas por la IRQ `DMA_END`.
- Fallback: en la primera página se prepara el `sg_miter` y sigue por PIO; en páginas posteriores del mismo DMA no es posible, ver «límite».

**Qué NOTAS deja claro y qué no.** Claro: contador de páginas = MMIO 0x05 (16 bits) y luego dirección en MMIO 0x00 (l.310, 323-324); 0x83 = 0x41/0xC1 para DMA; 0x0c = 0x10 solo con ADMA (l.257, 326). **No claro:** la l.310 pone «MMIO 0x0c = 0x10» en la fila de ambos modos, y las l.381 y 444 dicen «con 0x0c = 0x10» para el modo de páginas; NOTAS no dice qué escribe Windows exactamente en el modo de páginas (ni si el contador se escribe por transferencia o una vez, ni si 0x05 vale el total de páginas o 1). Se siguió la indicación de no escribir 0x0c y las líneas más específicas; el valor 1 por página es una elección, no un dato.

### 10.3 IRQ atascada: desactivar INTx tras `INT_STATUS=0xffffffff`
**Fallo** (log `130229`): tras morir el enlace, `alcor_irq()` devolvía `IRQ_NONE` para cada `0xffffffff` y el nucleo dejaba la IRQ 19 (compartida) en `irq 19: nobody cared` / `Disabling IRQ #19`, afectando a otros dispositivos.
**Cambio.** En la primera lectura `0xffffffff` se llama a `pci_intx(pdev, 0)` (bit `INTX_DISABLE` del COMMAND), se registra y se devuelve `IRQ_HANDLED` una vez; las siguientes devuelven `IRQ_NONE` sin tocar nada. En el probe de la plataforma se hace `pci_intx(pdev, 1)` antes de pedir la IRQ, por si quedó desactivada. Límite: si el enlace está caído, la escritura al config space tampoco llega al dispositivo; no hay forma de comprobarlo sin hardware (se probará con el siguiente fallo, si lo hay).

### 10.4 `probar.sh`: exigir IOMMU si `use_dma` != 0
Si `PARAMS_ALCOR` contiene `use_dma=N` con N distinto de 0 y `/sys/bus/pci/devices/0000:02:00.0/iommu_group` no existe, `probar.sh` aborta con un mensaje (sin IOMMU, un TLP de DMA con dirección equivocada escribiría en RAM real; con IOMMU queda bloqueado y registrado). Probado en seco extrayendo el bloque: con `use_dma=2` y sin IOMMU sale con código 1; sin `use_dma` continúa. No se pudo probar el camino «con IOMMU» (esta máquina aún no ha reiniciado con `intel_iommu=on`).

## Undécima tanda

### 11.1 Los ~267 s entre «card removed» y «new card» (log `135556`): `rmmod` del alcor de DKMS 0.1
Confirmado con el log: probar.sh imprime `ya hay un alcor cargado por udev (srcversion DA621DEC…)`, que es el DKMS 0.1 instalado (con el orden de `remove` erróneo); el de `src/` es `207C0FF5…` y solo aparece después (`alcor-fix-0.1 sdmmc probe` en 323.368 s, justo cuando termina el `rmmod`). La traza `task rmmod:4056 blocked for more than 122 seconds … mmc_stop_host → cancel_delayed_work_sync` (246.8 s) es el `rmmod` de ese módulo mientras `mmc_rescan` inicializaba la tarjeta con las IRQ ya enmascaradas (10 s por comando). Desglose: 56→97 s = 4 timeouts de la descarga inicial (qué `alcor` estaba cargado antes de probar.sh no consta en el log; si era el de `src/` de una prueba anterior, tampoco tenía el arreglo), y 97→323 s = el rmmod del DKMS. **La corrección de `remove` de `src/` (10.1) no se ejecutó nunca en esta prueba.**
**Cambio en `probar.sh`.** Durante la prueba se crea `/run/modprobe.d/zz-alcor-fix-probar.conf` (`blacklist alcor` + `install alcor /bin/false`; tmpfs, nada en /etc) y se borra con `trap` en EXIT/INT/TERM/HUP; udev ya no carga el DKMS y se elimina el bucle de reintentos con `rmmod`. Si `insmod src/alcor.ko` falla, aborta sin hacer `rmmod`. Probado en seco (sin sudo): la sintaxis, que `modprobe -C <dir> --show-config` lee la regla, y que el trap borra el archivo con EXIT, SIGINT (rc 130) y SIGTERM. **No probado:** que udev respete la regla (hay que verlo en la siguiente ejecución: no debe aparecer `File exists`). Un SIGKILL dejaría el archivo hasta reiniciar.

### 11.2 `error -110 whilst initialising SD card` en el primer intento
Ver el análisis en la conversación: aparece solo en logs con el `rmmod` durante la inicialización (124019, 124938, 130229, 135556) y nunca en el `alcor` de `src/` cargado sin interferencias. Sin cambios de código.

## Duodécima tanda

### 12.1 Prueba armada del DMA: `dma_verify_addr`, `dma_arm`, `stat_dma_armed_done`
**Motivo** (log `140920`, IOMMU activa): con `use_dma=2` todos los DMA se abortaban porque MMIO 0x00 se lee siempre como 0 (`direccion 0x00000000 (esperada 0xfffff000)`); el contador (0x05) sí se lee bien. NOTAS no dice que 0x00 sea legible ni lo lee Windows, así que esa comprobación era una suposición mía. Se necesita una forma controlada de probar un DMA real sin ella.
**Cambio** (por defecto nada cambia: `dma_verify_addr=1`):
- `dma_verify_addr` (bool, 0444, def. 1). Con 0 y solo con `use_dma=2`: se mantiene la comprobación del contador y se omite la de la dirección, **pero solo para la petición armada**.
- `dma_arm` (int, 0644, def. 0). Escribir 1 arma UNA petición: lectura, 4096 B (`blocks*blksz`), un solo segmento. Se consume con `cmpxchg` al elegir esa petición (una petición no elegible no gasta el armado). Cualquier otra petición mapeada va por PIO (sin contarla como fallo). Con `use_dma != 2` se ignora (aviso en el probe).
- `stat_dma_armed_done` (0444, siempre activo, no depende de `pio_stats`): peticiones armadas que terminaron habiendo hecho DMA.
- Dos `dev_info` por petición armada: al programar (`DMA armado: CMDn arg=… IOVA … contador … direccion leida …`, antes de arrancar, para que llegue al log aunque el chip se reinicie) y al terminar (`DMA armado terminado: … cmd_err data_err bytes dma_hecho`). Se usan desde `dma_prueba.sh`.
**Límite.** Un TLP mal formado (como el de 130229) lo descarta el puerto raíz antes de la IOMMU: la IOMMU protege la RAM de un DMA válido a una dirección equivocada, no evita el DPC ni el reinicio del chip.

### 12.2 `probar.sh`: exigir que el grupo IOMMU traduzca (tipo DMA o DMA-FQ)
Con `use_dma != 0`, además de `iommu_group`, se lee `iommu_group/type` y se aborta si no es `DMA` ni `DMA-FQ` (p. ej. `identity` por `iommu=pt`: hay grupo pero el dispositivo ve la RAM sin traducción). Probado en seco sustituyendo `/sys/bus/pci` por un árbol falso: DMA y DMA-FQ pasan; `identity` y tipo ausente abortan con código 1. En esta máquina el tipo real es `DMA-FQ`.

### 12.3 `dma_prueba.sh`: la prueba armada del DMA en un solo comando
Script nuevo (con `sudo`; no escribe en la tarjeta: solo `dd if=/dev/mmcblk0`). Sigue la secuencia: (1) comprueba srcversion de los dos módulos contra `src/`, `use_dma=2`, `dma_verify_addr=0`, `dma_arm=0` y grupo IOMMU DMA/DMA-FQ (si no, NO EJECUTADO); (2) lee el bloque N (def. 2048, `./dma_prueba.sh N` o `SKIP=N`) por PIO dos veces y guarda el sha256 (NO EJECUTADO si difieren o si el bloque es todo ceros, porque un DMA que no escribiese nada pasaría por bueno); (3) arma `dma_arm=1`, repite la lectura y compara; (4) muestra `stat_dma_armed_done`, los `dev_info` de la petición y las líneas nuevas de `journalctl -k` (cursor tomado al empezar) con DMAR/AER/DPC/alcor-fix; (5) si hay fallo, decodifica la cabecera TLP del AER o la `fault addr` de DMAR y la compara con la IOVA (coincide con el byte alto = hipótesis del byte alto; con un offset MMIO <0x200 que no es un byte de la IOVA = hipótesis del offset de registro; ambas posibles = «ambigua»); (6) `RESULTADO: DMA OK / DMA FALLO / DMA NO EJECUTADO` (códigos 0/1/2). Guarda `logs/AAAAMMDD-HHMMSS.dma.txt`.
Comprobaciones del sector: el `dev_info` lleva `arg=`; si el armado lo gastó otra lectura (arg ≠ N·8) el resultado es NO EJECUTADO y se pide repetir con la tarjeta desmontada.
**Probado en seco (sin sudo, sin módulos):** sin root → NO EJECUTADO (rc 2); decodificación del TLP real de `130229` (`0x40000020 0x020001ff 0x00000076`): MWr de 32 DW, dirección 0x76 no alineada, coincide con el byte 3 de la IOVA 0x76a3e000; casos sintéticos de DMAR con IOVA 0xfffff000 (0xff → byte alto/ambigua, 0x74 → offset de registro, completa, otra); y el flujo completo con `sysfs`/`dd`/`journalctl` simulados: DMA OK, contenido distinto, AER, y armado gastado por otra lectura. **No probado:** nada con el hardware ni con un `journalctl` real.

## Decimotercera tanda

### 13.1 `dma_hecho` siempre 0 y IRQ por tipo en la petición armada (log `142314`)
**Fallo mío en 12.1.** `dma_prueba.sh` dio FALLO con un DMA que sí funcionó (hash igual al de PIO, sin DMAR/AER/DPC, BAR0 intacto): el `dev_info` «terminado» imprimía `host->dma_on`, pero `alcor_finish_data()` lo pone a 0 al principio (`alcor.c`, tras `host->data = NULL`), antes de llamar a `alcor_request_complete()`; por tanto `dma_hecho` valía 0 siempre y `stat_dma_armed_done` nunca subía. Con el código de 7.3.9 un DMA de una página termina por `DATA_END` (`alcor_data_irq_done`: con `dma_on` devuelve 0 y la IRQ del hilo llama a `alcor_finish_data`), no por `DMA_END`.
**Cambio.** Bit nuevo `host->dma_used` (se pone al arrancar el DMA en `alcor_trigger_data_transfer`, se borra en `alcor_prepare_data`, no lo toca `finish_data`); el `dev_info` y `stat_dma_armed_done` (solo sin errores de comando ni de datos) lo usan. Además, durante la petición armada se cuentan en `alcor_irq` las IRQ por tipo y el `dev_info` «terminado» añade `irq_buf_pio` (READ/WRITE_BUF_RDY), `irq_data_end`, `irq_dma_end`, `irq_cmd_end` e `irq_otras`. Una lectura por PIO de 4 KiB da ~8 `irq_buf_pio`; si el DMA movió los datos debe ser 0.

### 13.2 `dma_prueba.sh`: veredicto y tiempos
**Fallo mío** (log `142314`): el veredicto exigía `dma_hecho=1` y que `stat_dma_armed_done` subiera, y ambos eran falsos por el error de 13.1; por eso dio FALLO con un DMA correcto. **Nuevo criterio:** DMA OK si el hash coincide con PIO, `cmd_err=0 data_err=0 bytes=4096`, no hay DMAR/AER/DPC/reinicio del chip y `irq_buf_pio=0` en el `dev_info` «terminado». Con hash igual pero `irq_buf_pio>0` → FALLO («los datos llegaron por PIO»); sin `irq_buf_pio` (módulo viejo) → NO EJECUTADO. `dma_hecho` y `stat_dma_armed_done` pasan a ser solo avisos. Además imprime los tiempos `request: CMD18 → CMD18 done` de cada lectura del sector (las anteriores, PIO; la última, armada/DMA). Probado en seco con el journal real de `142314`: 2,95 ms y 4,01 ms (PIO) y 0,53 ms (DMA); casos simulados `irq_buf_pio=0` → DMA OK y `irq_buf_pio=8` → DMA FALLO.

## Decimocuarta tanda

### 14.1 `dma_max_pages`: petición armada de varias páginas, con fallo rápido
**Resultado previo** (log `142812`, `DMA OK`): una página de 4096 B por DMA con hash idéntico a PIO, `irq_buf_pio=0 irq_data_end=1 irq_dma_end=1 irq_cmd_end=1`. Conclusiones: 0x00 es de solo escritura y `DMA_END` llega también tras la última página.
**Cambios** (por defecto nada cambia: `dma_max_pages=1` y `dma_verify_addr=1`):
- `dma_max_pages` (int, 0644, def. 1, tope 64 = `AU6601_MAX_DMA_SEGMENTS`). La petición armada ya no tiene que ser de 4096 B: vale una lectura de 1 a `dma_max_pages` páginas completas (`blocks*blksz == sg_count*4096`; `pre_req` ya exige segmentos de 4096 B alineados). El resto sigue por PIO.
- **Re-armado:** cada `DMA_END` con páginas pendientes llama a `alcor_data_set_dma()` → `alcor_dma_program()`; la comprobación de la dirección se omite igual que en la primera página (la bandera `dma_armed_req` es de toda la petición).
- **Fallo a mitad de petición.** Volver a PIO a mitad no es posible (el chip ya está en modo DMA y los datos restantes no se pueden re-pedir). Hice **dos cosas**: (1) si no se puede re-armar una página (contador leído ≠ 1), `alcor_data_irq_done()` marca `data->error = -EIO` y `dma_failed`, registra `DMA: no pude re-armar la pagina siguiente…` y el hilo de IRQ llama enseguida a `alcor_finish_data()` (error de datos → `alcor_reset` + CMD12 → mmc_core reintenta), sin esperar al timeout; antes ese fallo se ignoraba y la petición se quedaba esperando 10 s. (2) Para las armadas, el watchdog de `send_cmd` (10 s) se acorta a **1 s** con `mod_delayed_work` si el chip no vuelve a dar IRQ (p. ej. no llega un `DMA_END`): timeout → reset → `-ETIMEDOUT`. Solo afecta a la petición armada.
- El `dev_info` «DMA armado» (primera página) añade `paginas=N`; las re-armadas se anotan con `dev_dbg`. El de «terminado» añade `paginas`, `rearmadas` y `dma_fallo`.
**NOTAS no dice cómo se re-arma** (ver la conversación): el código escribe en cada página 0x05 = 1 (16 bits) y luego 0x00 = dirección.

### 14.2 `dma_prueba.sh [TAMANO [N]]`: lecturas de varias páginas
Argumentos nuevos: `TAMANO` en bytes (múltiplo de 4096, ≤ 122880 = un `max_req_size`; def. 4096; también `SIZE=`) y `N` (posición en unidades de 4096 B; def. 2048; antes era el primer argumento). Si `dma_max_pages` es menor que las páginas pedidas, lo sube durante la prueba y lo restaura al salir (trap). La lectura PIO de referencia calcula un sha256 **por página** (`split --filter`), exige que las dos lecturas PIO coincidan y que ninguna página sea de ceros; si el DMA difiere, lista las páginas distintas. Veredicto DMA OK: hash por página igual, `cmd_err=0 data_err=0 bytes=TAMANO`, `dma_fallo=0`, `irq_buf_pio=0`, sin DMAR/AER/DPC; avisos (no fallo) si `paginas` o `irq_dma_end` no son N. Los tiempos incluyen MB/s. Probado en seco con mocks: 4096, 65536, 24576 con la página 3 distinta (lista «2»), tamaño inválido (rc 2) y `dma_fallo=1`; `dma_max_pages` se restaura. Sin hardware.

## Decimoquinta tanda

### 15.1 MMIO 0x00 es el puntero vivo del motor DMA, no un registro de solo escritura
**Resultado** (4 pruebas armadas `143xxx`/`143529`/`143601`, todas DMA OK: 1 página 1,02 ms; 2 págs 1,26 ms; 16 págs 3,15 ms = 20,8 MB/s; 30 págs 6,93 ms = 17,7 MB/s frente a ~1,1-1,3 MB/s por PIO; siempre `irq_buf_pio=0`, `irq_dma_end=N`, `rearmadas=N-1`, `dma_fallo=0`, hash idéntico, sin DMAR/AER/DPC, BAR0 intacto). **Corrige lo anotado en 12.1/13.x** («0x00 se lee siempre como 0 / es de solo escritura»):
- Primera página: se escribió `0xf8fa6000` y se leyó `0xf8fad000` = **fin del DMA anterior** (`0xf8fac000 + 0x1000`). Antes leía 0 porque tras el reinicio del chip no había terminado ningún DMA.
- Páginas re-armadas: se lee IOVA+0x180/+0x200/+0x400, es decir, el motor ya estaba copiando en la página nueva.
Conclusión: lo escrito se guarda y se carga al arrancar; la lectura devuelve el **puntero actual**. NOTAS no lo dice (no se menciona ninguna lectura de 0x00).
**Decisión sobre la comprobación.** La igualdad `leído == escrito` no tiene sentido y se **elimina** (`alcor_dma_program` ya no compara la dirección y solo lee MMIO 0x00 en la petición armada, para el log). Se sustituye por algo que sí es una invariante observada: en cada `DMA_END`, antes de re-armar, el puntero debe valer *(página que acaba de terminar) + 0x1000* (`alcor_dma_check_ptr`, una lectura MMIO por página, una sola vez aunque la IRQ se procese dos veces). Cubre también la última página (el `DMA_END` final llega, confirmado en 142812) y demuestra que el chip recorrió la página completa donde le dijimos. Como esa invariante es nueva y solo se ha visto en reposo, **no es fatal por defecto**: una discrepancia incrementa `stat_dma_ptr_mismatch` y avisa (ratelimited); con `dma_ptr_strict=1` (0644) pasa a `-EIO` inmediato. Cuando las lecturas estén medidas sin discrepancias se podrá poner estricto. Coste: ~2,5 µs por página de 4 KiB (≈1 % de los ~200 µs por página).
El **contador** (MMIO 0x05) se sigue leyendo: en la primera página un valor ≠ 1 aborta el DMA y esa petición va por PIO; en las re-armadas solo cuenta (`stat_dma_cnt_mismatch`), o es error con `dma_ptr_strict=1`, porque con el motor en marcha podría ser también un registro vivo (en las pruebas siempre valió 1). Contadores nuevos: `stat_dma_ptr_mismatch`, `stat_dma_cnt_mismatch`, `stat_dma_eio`.

### 15.2 Modo de producción para lecturas (`use_dma=2`)
**Cambio** (por defecto nada cambia: `use_dma=0`):
- `use_dma=2` hace DMA en **todas** las lecturas CMD18 elegibles: segmentos de 4096 B alineados (lo exige `pre_req`), `blocks*blksz == sg_count*4096` y sin límite de páginas propio (el de la petición: `max_blk_count=240` → 30 páginas); el resto, PIO. Sin armado. Medido en armado: ~18-21 MB/s en 16-30 páginas frente a ~1,2 MB/s por PIO.
- El **diagnóstico armado** sigue disponible con `dma_solo_armado=1` (nuevo, 0444) o con el antiguo `dma_verify_addr=0` (obsoleto: la dirección ya no se compara; equivale a `dma_solo_armado=1`). Solo en ese modo rige `dma_max_pages`.
- Fallback seguro de producción (sin cambios de lógica, ahora para todas las DMA): primera página con contador ≠ 1 → PIO; fallo a mitad (`dma_ptr_strict`) → `-EIO` inmediato; y el **watchdog de 1 s** (antes solo en las armadas) se aplica ahora a toda petición DMA al arrancarla (`ALCOR_DMA_WATCHDOG_MS`); una petición de 30 páginas dura ~7 ms.
- `use_dma=1` (DMA en **escrituras**) **no está habilitado**: se avisa con `dev_warn` y se fuerza `use_dma=0` en el probe. Tampoco valen valores fuera de 0/2.

### 15.3 Seguridad al cargar: no hacer DMA sin IOMMU de traducción
En el probe de `alcor` (tras sanear `use_dma`), si `use_dma != 0` se consulta `iommu_get_domain_for_dev()` del dispositivo PCI (el que hace el DMA). Si el dominio tiene `__IOMMU_DOMAIN_DMA_API` (DMA o DMA-FQ) se anota con `dev_info` y se permite; si no hay IOMMU o el dominio es `identity`, se avisa con `dev_warn` y se **fuerza `use_dma=0`**, salvo que se pase `dma_sin_iommu=1` (0444, def. 0), que lo permite con un `dev_warn` de peligro. Complementa a `probar.sh`/`dma_prueba.sh`, que ya lo comprueban desde el espacio de usuario: esto protege también una carga manual, por udev o por DKMS. No probado con hardware: en la máquina de pruebas (`iommu_group` tipo `DMA-FQ`) debe salir el `dev_info`; para ver el aviso habría que arrancar sin `intel_iommu=on`.

### 15.4 `probar.sh`: `dma_sin_iommu` y comprobación de `use_dma` efectivo
- Si `PARAMS_ALCOR` lleva `dma_sin_iommu=1`, se omite la comprobación de `iommu_group` (con un AVISO), de modo que el módulo decide (ver 15.3).
- Tras cargar, si se pidió `use_dma != 0` y `/sys/module/alcor/parameters/use_dma` es otro valor (el módulo lo forzó a 0 por falta de IOMMU de traducción, o por pedir `use_dma=1`), aborta con un mensaje en vez de hacer una «prueba DMA» que en realidad es PIO.
Probado en seco con un árbol `/sys` falso: `use_dma=2` sin tipo aborta, con `dma_sin_iommu=1` avisa y sigue, con `DMA-FQ` pasa, y sin `use_dma` no hace nada. La comprobación posterior a la carga no se pudo probar sin cargar módulos.

### 15.5 `dma_prueba.sh`: exige el modo armado y muestra los contadores nuevos
Como `use_dma=2` ya hace DMA en todas las lecturas elegibles, la prueba comparativa solo vale con `dma_solo_armado=1` (o el obsoleto `dma_verify_addr=0`); sin él termina en NO EJECUTADO («compararía DMA con DMA»). Carga recomendada: `PARAMS_ALCOR="use_dma=2 dma_solo_armado=1 pio_stats=1"`. Muestra `stat_dma_ptr_mismatch`, `stat_dma_cnt_mismatch` y `stat_dma_eio` antes/después y avisa si el puntero MMIO 0x00 o el contador 0x05 no valieron lo esperado (no es fallo mientras `dma_ptr_strict=0`). Probado en seco con mocks (armado, producción y modo obsoleto); sin hardware.

### 15.6 Contadores DMA siempre activos
`stat_dma_reqs` (peticiones que arrancaron un DMA, `dma_used`) y `stat_dma_pages` (páginas programadas, incluida una primera página abortada por el contador) ya no dependen de `pio_stats`; solo siguen dependiendo de él `stat_dma_same_addr` y los tiempos. Junto con `stat_dma_fallbacks`, `stat_dma_ptr_mismatch`, `stat_dma_cnt_mismatch`, `stat_dma_eio` y `stat_dma_armed_done` (siempre activos) permiten a `bench.sh` mostrar el DMA aunque no se cargue con `pio_stats=1`.

### 15.7 `bench.sh`: contadores DMA por fase
Tras cada fase (escritura y lectura) imprime una línea `[fase] DMA: N reqs, P paginas, fallbacks a PIO F, puntero!=esperado X, contador!=1 Y, EIO Z` (con `<-- REVISAR` si X, Y o Z no son 0) cuando hubo actividad DMA, **aunque no se cargue `pio_stats=1`** (los contadores DMA son siempre activos, 15.6). La cabecera muestra `dma_solo_armado`, `dma_ptr_strict` y `dma_sin_iommu`, y avisa si el módulo está en modo armado (donde solo una petición hace DMA y no vale para medir). Probado en seco: `informe_dma` con snapshots sintéticos (con DMA, con discrepancia, sin actividad → sin línea) y una ejecución completa de `bench.sh` con `BENCH_FORCE=1` sobre un directorio temporal (sin DMA: no imprime la línea; hashes OK). Sin hardware.

## Decimosexta tanda: escrituras por DMA (solo diagnóstico armado)

### 16.1 Resultado de producción de lecturas y qué dice NOTAS de la escritura
**Medido** (`bench.sh`, log `144232`, `use_dma=2`): 100 MB lectura **16,48 MB/s** (PIO 1,35), 875 peticiones y 25 600 páginas por DMA, `irq_buf`=0, fallbacks 0, puntero≠esperado 0, contador≠1 0, EIO 0, sha256 OK; 1 MB 11,84 MB/s; 4 KB 0,87 MB/s; escritura (PIO) 3,76 MB/s.
**NOTAS sobre la escritura por DMA — lo que dice:** §4 (l.311): «MMIO 0x6c = tamaño…; **0x83 = 0x01 (lectura) / 0x81 (escritura); DMA → 0x41 / 0xC1**»; l.310/323-324: contador de páginas en 0x05 y dirección en 0x00 (sin distinguir dirección); l.312: Windows arma 0x6c/0x83 **antes** de escribir opcode/argumento/CMD_XFER_CTRL (Linux lo hace después, y así funciona en lecturas); los comandos sin datos llevan 0x83 = 0x80. **Lo que NO dice:** si el registro 0x05/0x00 cambia para escribir, qué IRQ espera Windows (DMA_END, DATA_END, WRITE_BUF_RDY…), si el puntero 0x00 se comporta igual al leer de memoria, cómo se sabe que la tarjeta terminó de programar, ni nada del re-armado (ver 14.1). Por lo tanto el código reutiliza la ruta de lectura cambiando solo el bit de dirección (`0xC1 = DATA_WRITE|DMA_MODE|START`, ya presente en `alcor_trigger_data_transfer`) y es una **extrapolación** a comprobar con la prueba armada.
### 16.2 Escritura armada: `dma_arm_write`
**Cambio** (por defecto nada cambia; `use_dma=1` sigue forzándose a 0): `dma_arm_write` (int, 0644). Con `use_dma=2` y `dma_solo_armado=1`, escribir 1 arma la **siguiente escritura CMD25** de 1 a `dma_max_pages` páginas completas (bytes = páginas·4096; una escritura de 4 KiB llega como CMD25 de 8 bloques, CMD24 solo escribe 1 bloque y no es elegible). `alcor_pre_req` mapea una escritura solo en ese caso (antes solo mapeaba CMD18) y `alcor_dma_gate` consume `dma_arm_write` con `cmpxchg` para escrituras y `dma_arm` para lecturas (una no gasta el armado de la otra). Se reutilizan sin cambios el contador MMIO 0x05, la comprobación del puntero en `DMA_END`, el fallback `-EIO`, el watchdog de 1 s y los contadores/`dev_info` («DMA armado … CMD25 …»). Riesgo del watchdog en escrituras: el `DATA_END` puede esperar al ocupado de la tarjeta; 1 s cubre una escritura de 30 bloques normal, pero una tarjeta lenta podría dar un `-ETIMEDOUT` espurio (la prueba lo mostraría). Seguridad: en una escritura el chip **lee** de memoria; con la IOMMU en traducción una dirección equivocada da un fallo DMAR de lectura y no escribe en RAM; lo que se arriesga es el contenido de la tarjeta (por eso `dma_prueba_escritura.sh` hace copia y restaura).

### 16.3 `dma_prueba_escritura.sh DESPLAZAMIENTO [TAMANO]` (ESCRIBE en la tarjeta)
Prueba armada de una escritura por DMA (1..30 páginas) con red de seguridad:
- **Desplazamiento obligatorio** (sin él muestra el tamaño del dispositivo y una sugerencia cerca del final); debe ser múltiplo de 4096, ≥ 1 MiB (sector de arranque, tabla de particiones y FAT) y `desplazamiento+tamaño ≤ tamaño del dispositivo` (`blockdev --getsize64`); `blockdev --getro` debe ser 0.
- **Tarjeta desmontada:** aborta si `/proc/mounts` o `lsblk` muestran algo montado. Además se relanza bajo `udevadm lock --device=/dev/mmcblk0` para que udev/udisks no monten la tarjeta (ni reescriban el bit de «sucio» de la FAT) mientras dura la prueba; si no hay `udevadm lock`, NO EJECUTADO.
- **Copia y restauración:** lee la zona por PIO dos veces, guarda `logs/AAAAMMDD-HHMMSS.dma_escritura.orig.bin` (verificada por hash; **no se borra nunca**), escribe un patrón conocido (distinto del original página a página) con `dma_arm_write=1`, lo lee por PIO y compara, y **siempre** restaura la copia por PIO y verifica que la zona quedó idéntica (también ante error, `Ctrl+C` o `SIGTERM` tras la escritura: la restauración está en el `trap`). Si la restauración falla, imprime el comando `dd` manual y el resultado es DMA FALLO.
- **Veredicto:** DMA OK si el patrón leído por PIO es idéntico, el `dev_info` terminado es `CMD25 … cmd_err=0 data_err=0 bytes=TAMANO dma_fallo=0`, `irq_buf_pio=0` (ninguna `WRITE_BUF_RDY`: los datos salieron por DMA), sin DMAR/AER/DPC, BAR0 intacto y restauración verificada; avisos si `paginas` o `irq_dma_end` no son N o hay discrepancias de puntero/contador. NO EJECUTADO si no se consumió el armado o lo gastó otra escritura. Muestra los tiempos CMD25 (DMA armado y la restauración por PIO) y las IRQ por tipo, como en lectura; reutiliza `analiza_journal`/`decodifica_tlp` de `dma_prueba.sh`.
**Probado en seco** con un archivo de 8 MiB como «dispositivo» y mocks de `journalctl`/`dd`/sysfs: OK con 1 y 16 páginas, escritura corrupta (lista la página 1; restaura), `irq_buf_pio=8` (FALLO), armado no consumido (NO EJECUTADO), restauración fallida (FALLO + comando manual), validaciones de desplazamiento y tamaño, y `SIGTERM` tras la escritura (restaura). La zona quedó idéntica al original en todos los casos salvo el de restauración forzada a fallar. **No probado:** nada con hardware ni con `udevadm lock` real.

## Decimoséptima tanda: escrituras por DMA en producción (`use_dma=1`)

### 17.1 Resultado de las pruebas armadas de escritura (medido, logs `1453*`, `145638`, `145707`)
Cuatro pruebas `DMA OK` (1, 2, 16 y 30 páginas): `irq_buf_pio=0`, `irq_dma_end=N`, `rearmadas=N-1`, `dma_fallo=0`, ptr/cnt mismatch 0, EIO 0, sin DMAR/AER/DPC, patrón idéntico, zona restaurada. 1 página 720 ms (primera escritura en la zona: borrado de la tarjeta; la restauración por PIO tardó 704 ms), 2 pág. 15 ms, 16 pág. 45 ms (pausa de 33 ms de la tarjeta entre las páginas 5 y 6), 30 pág. 16,8 ms = 7,3 MB/s (PIO 4,1 MB/s). NOTAS no decía nada de la IRQ ni del re-armado en escritura; queda confirmado por medida que es igual que en lectura (`DMA_END` por página + `DATA_END` final).
### 17.2 `use_dma=1` = DMA en lecturas Y escrituras, sin armado
`use_dma=1` ya no se fuerza a 0 (solo se rechaza fuera de 0..2). `alcor_pre_req` ya aceptaba CMD18 y CMD25 con `use_dma != 2` y `alcor_dma_gate` devuelve true sin armado cuando `use_dma != 2`, así que las escrituras elegibles (mismas reglas que lectura: ≥ 4 KiB, páginas completas de 4096 B alineadas, bytes = páginas·4096, mapeo IOMMU correcto) usan DMA y el resto PIO. `use_dma=2` sigue siendo solo lecturas (y con `dma_solo_armado=1` el diagnóstico armado). La comprobación de IOMMU de traducción al cargar y la de `probar.sh` se aplican igual a `use_dma=1`. **Por defecto (`use_dma=0`) nada cambia.** Riesgo nuevo respecto a lecturas: en una escritura una dirección equivocada no escribe en RAM (el chip lee), pero sí puede escribir basura en la tarjeta; por eso sigue siendo opt-in.
### 17.3 Watchdog de escrituras: 3 s por página (antes 1 s para todo)
Con 1 s total, la primera escritura en una zona (720 ms por el borrado) quedaba al borde y una tarjeta más lenta daría un `-ETIMEDOUT` espurio que el reintento del núcleo repetiría. `mmc_set_data_timeout()` limita el timeout de datos de una escritura SD a 3 s, así que las escrituras usan `ALCOR_DMA_WATCHDOG_WRITE_MS = 3000` y además el watchdog **se re-arma tras cada página** re-armada con éxito: el límite es «3 s sin progreso», no «3 s la petición entera» (una de 60 páginas con pausas de la tarjeta no tiene por qué caber en 3 s). Las lecturas conservan 1 s sin cambios. Coste: un fallo real de escritura se detecta en ≤ 3 s en lugar de 1 s. No se usa `data->timeout_ns` (el valor del núcleo es el máximo 3 s de todos modos y depende de la tarjeta).
### 17.4 `bench.sh`
El encabezado indica si hay DMA en escrituras (`use_dma=1`) o solo en lecturas, y `informe_dma` imprime la línea de contadores de **cada** fase (también la de escritura) siempre que `use_dma != 0`, incluso con 0 peticiones (así se ve que esa fase fue PIO). Probado en seco con la función aislada (use_dma 0/1/2); no se ejecutó bench.sh completo (necesita la tarjeta).

## Decimoctava tanda: resumen de la fase de velocidad y cierre (`alcor-fix-0.2`)

### 18.1 Resumen de la fase de velocidad (de `f2736fc` a `alcor-fix-0.2`)
| | PIO | DMA (`use_dma=1`) |
|---|---|---|
| Lectura 100 MB | 1,35 MB/s | **16,26 MB/s** (≈12×) |
| Escritura 100 MB | 3,76 MB/s | **4,25 MB/s** |
| IRQ en escritura de 100 MB | 412 233 | 28 711 |
Medido con `bench.sh` (log `20261219-145921`): 875 peticiones y 25 600 páginas por DMA por fase, fallbacks 0, discrepancias de puntero/contador 0, EIO 0, 0 errores del kernel, sha256 correcto en las tres fases.
Qué se hizo, en orden: contadores de diagnóstico (`pio_stats`) y `bench.sh` para medir; DMA «de estilo 6621» por páginas (contador MMIO 0x05 y luego dirección 0x00) en vez del ADMA; **no escribir MMIO 0x0c** (causó el reinicio del chip del log `130229`); pruebas armadas de una sola petición (`dma_arm`, `dma_prueba.sh`) con IRQ por tipo y comparación por hash; descubrimiento de que **MMIO 0x00 es el puntero vivo del motor** (no se compara con la dirección escrita: en cada `DMA_END` vale página+0x1000); `dma_max_pages` y re-armado por página con fallo rápido `-EIO`; modo de producción de lecturas (`use_dma=2`); seguridad (`use_dma` se fuerza a 0 sin IOMMU de traducción, `probar.sh` lo exige); escritura armada (`dma_arm_write`, `dma_prueba_escritura.sh` con copia y restauración); `use_dma=1` en producción con watchdog de escrituras de 3 s por página; correcciones de `remove` (orden), del bloqueo de udev durante las pruebas (el DKMS 0.1 cargado por udev causaba los `rmmod` colgados y los -110 aparentes) y de INTx tras `0xffffffff`.
Lo que sigue **por hacer / abierto**: la escritura no gana mucho porque el cuello es la tarjeta (programación de la flash), no el bus; no se probó `use_dma=1` con otras tarjetas (solo la SDHC de pruebas); UHS sigue desactivado; NOTAS no dice nada del re-armado ni de `DMA_END` (todo es medido).

### 18.2 `bench.sh`: métricas por bloque con DMA
`rd_blocks`/`wr_blocks` solo cuentan bloques PIO (con DMA salían «bloques=2» y 353 182 µs/bloque en el handler). El denominador pasa a ser `data_blocks` (bloques de 512 B de todas las peticiones, PIO y DMA); `ioread32_rep`/`iowrite32_rep` por bloque siguen usando los bloques PIO, que es lo que miden. Probado en seco con la función aislada y los números del log 145921.

### 18.3 Rama `velocidad` → `master`, `.gitignore` y binarios
Se integra `velocidad` en `master`. Se deja de versionar `src/*.ko`, `*.o`, `.*.cmd`, `*.mod*`, `Module.symvers`, `modules.order` (siguen en disco, `.gitignore` nuevo; `logs/` nuevos también se ignoran, los ya versionados se conservan).

### 18.4 DKMS 0.2 y modprobe.d
`ALCOR_FIX_VERSION` = `alcor-fix-0.2` (la ABI entre los módulos no cambia: `alcor-fix-abi-2`). `dkms/alcor-au6625-0.2/` sincronizado con `src/` (idéntico: mismo `srcversion` al compilarlo como lo hará DKMS en un directorio temporal), `PACKAGE_VERSION="0.2"` y sin la línea `CLEAN=` (DKMS ya limpia por defecto; la del paquete 0.1 apuntaba a `make clean` en un directorio que DKMS gestiona). `dkms/sincronizar.sh` apunta a 0.2. Propuesta de `/etc/modprobe.d/alcor-fix.conf`: `dkms/modprobe-alcor-fix.conf` (`options alcor use_dma=1`; el módulo fuerza `use_dma=0` sin IOMMU de traducción). **No instalado**: el equipo ya arranca con `intel_iommu=on` (comprobado en `/proc/cmdline`).

### 18.5 Valores por defecto para uso diario (revisión, sin cambios de código)
`trace=0`, `pio_stats=0`, `dma_solo_armado=0`, `dma_arm=dma_arm_write=0`, `dma_ptr_strict=0`; los `dev_info` por petición («DMA armado…», «DMA armado terminado…») solo salen en la petición armada del diagnóstico; el resto de trazas son `dev_dbg`. El arranque deja: `alcor-fix: CHIP=0x25 REV=0xb8 variante B (B2)` (alcor_pci), `alcor-fix: IOMMU en traduccion (dominio tipo 0x…); DMA permitido` (alcor) y las de `mmc0` del núcleo. `pwr_off_ms=100`, `pwr_settle_ms=50`, `detect_delay_ms=200` ya eran los medidos. ~~El `initramfs` no contiene `alcor` (`lsinitrd`), así que `modprobe.d` no exige regenerarlo.~~ **ERROR corregido en 21.1.**

### 18.6 `README.md` y `UPSTREAM.md`
`README.md` (instalar, verificar, volver a PIO, desinstalar, requisito `intel_iommu=on` y cómo comprobarlo) y `UPSTREAM.md` (lista de parches candidatos por separado, ordenados por madurez: orden de `remove`, workqueue, debounce, INTx, serie AU6625; nada enviado).

## Decimonovena tanda (rama `peticiones`): tamaño de las peticiones (`max_blk_count`)

### 19.1 Medición que motiva el cambio
Samsung EVO Select U3 239 GB (SDXC, High Speed 50 MHz), dos adaptadores, `use_dma=1`, 100 MB: escritura 11,37 / 11,02 MB/s, lectura 20,08 / 20,72 MB/s, 3/3 sha256 OK, 0 fallbacks, 0 errores. La lectura está en el techo práctico de High Speed (~25 MB/s). Hipótesis para la escritura: 875 CMD25 por 100 MB (peticiones de 117 KiB), cada una con CMD12 y espera de ocupado de la tarjeta. **Es una hipótesis**: se comprobará con `bench.sh` (bytes por petición) y la escritura con peticiones mayores.

### 19.2 Diagnóstico: de dónde salen los límites
- `alcor.c` (7.3.9, `drivers/mmc/host/alcor.c:1060-1077`; en `src/alcor.c` igual): `max_blk_count = 240`, `max_req_size = 240 × 512 = 122880 B`, `max_seg_size = 4096`, `max_segs = AU6601_MAX_DMA_SEGMENTS = 64`. El comentario del código original dice: «El hardware hace DMA de 4096 bytes a/desde una sola dirección… **La petición entera se limita a 240 sectores, igual que el driver original del fabricante**». Es decir: **240 es una elección del driver copiada del fabricante, no un límite medido ni documentado del chip.** `max_seg_size = 4096` sí es del modo SDMA (una página por armado) y `max_segs = 64` (256 KiB) no es el factor limitante hoy (240 bloques son 30 páginas).
- **Lo que dice NOTAS** (§4, l.310-311 y l.324): contador de páginas en **MMIO 0x05, 16 bits** (hasta 65 535 páginas = 256 MiB por armado) y, en el ADMA, cada entrada = {nº de páginas de 4 KiB del fragmento (16 bits bajos), dirección}; MMIO 0x6c = «tamaño, como mucho 0x200 por bloque» (para PIO). **Lo que NO dice:** ningún registro de «número de bloques» (el chip no lo tiene en lo descrito: la longitud es el tamaño en 0x6c), el **ancho de 0x6c** cuando se usa para DMA (el driver ya escribe ahí `páginas × 0x1000` en 32 bits; 240 bloques = 0x1E000 son 17 bits y funcionan), ni ningún `MaxTransferLength` (INF o código de Windows): no aparece en NOTAS.md. El límite real del hardware **no está documentado en NOTAS**: se descubre por escalera de pruebas.
- **Qué pasa si se supera el límite real.** El único candidato es el ancho de 0x6c (el contador 0x05 vale 1 en cada armado y 16 bits sobran). Hipótesis sin medir: los bits altos se pierden (la longitud se trunca). Consecuencias, por riesgo:
  1. *Fuera de la zona o de RAM:* **no es posible** con el diseño actual. El chip solo puede mover la página que se le arma (contador = 1) y la IOMMU solo mapea esas páginas; una escritura a la tarjeta termina con el `CMD12` de la petición, así que no se alcanzan bloques posteriores a los que pide el `arg`+`blocks`. El peor caso es dentro de la zona pedida.
  2. *Longitud truncada (el chip termina antes):* llega `DATA_END` con páginas sin armar. **Antes no se detectaba** (`bytes_xfered = blocks × blksz` sin más): una escritura habría dejado datos incompletos en la tarjeta sin error. **Ahora sí** (19.3): `-EIO`, contador `stat_dma_eio` y mensaje «el chip terminó con N de M páginas sin armar».
  3. *Longitud no truncada pero superior (no puede ocurrir por el ancho; sería el chip esperando más páginas):* el watchdog (1 s lecturas, 3 s escrituras, ambos por página) da `-ETIMEDOUT`.
  4. *Caso residual no detectable por el driver:* el chip termina justo tras la página N−1 con la N ya armada (queda `sg_count = 0`). Lo detecta el hash (`dma_prueba*.sh` comparan por página y `bench.sh` el sha256).
  La escalera de prueba 256 → 512 → 1024 → 2048 bloques cruza cada vez un bit nuevo de 0x6c (bits 18, 19, 20, 21), así que un truncado aparecería en el primer valor que lo supere.

### 19.3 Cambios en `alcor.c` (por defecto nada cambia)
- Parámetro `max_blk_count` (uint, 0444, **def. 240**): bloques de 512 B por petición. Se redondea hacia abajo a múltiplo de 8 (páginas completas) y se limita a 8..**2048** (1 MiB, 256 páginas; 21 bits en 0x6c). Es un tope conservador mío, no del hardware: subirlo exige evidencia de las pruebas. Con valores > 240 sale un `dev_warn` «EXPERIMENTAL».
- `max_segs = max(64, max_blk_count/8)` (una página por segmento; con 240 sigue siendo 64), `max_req_size = max_blk_count × 512`. El re-armado por página no cambia. `dma_max_pages` (solo modo armado) ya no tiene tope fijo de 64 sino `max_segs`.
- **Red de seguridad nueva** en `alcor_finish_data()`: una petición que hizo DMA, sin error y con páginas sin armar termina con `-EIO` (ver 19.2, punto 2). Antes quedaba como éxito.
- El watchdog de DMA se **re-arma en cada página también en lecturas** (antes solo en escrituras): el límite es «1 s sin progreso», no «1 s la petición entera», necesario para peticiones de 1 MiB en una tarjeta lenta. Con peticiones de 240 bloques el efecto es solo no matar una lectura lenta que avanza.

### 19.4 `dma_prueba.sh` y `dma_prueba_escritura.sh`
El tamaño máximo ya no es 122880 fijo: `tam_max_bytes()` (en `dma_prueba.sh`, compartida) = `max_blk_count/8×4096` del módulo cargado (240 si el módulo no tiene el parámetro), recortado por `/sys/block/<dev>/queue/max_sectors_kb` (si no, el bloque del nucleo partiría la E/S en varias peticiones y la «armada» no sería la de TAMANO bytes → NO EJECUTADO). **Probado en seco** (archivo de 8 MiB y mocks): 240 bloques rechaza 1 MiB y acepta 122 880 B; 2048 bloques con cola de 1280 KiB acepta 1 MiB (256 páginas, DMA OK, zona restaurada); con cola de 512 KiB lo rechaza y dice el máximo (524 288); 1024 bloques acepta 512 KiB; un módulo sin el parámetro mantiene 122 880.

### 19.5 `bench.sh`
Cada fase imprime «bytes por petición»: con DMA `páginas×4096/peticiones DMA` (siempre disponible) y, con `pio_stats=1`, `data_blocks×512/data_reqs` (todas las peticiones con datos). La cabecera incluye `max_blk_count`. Probado en seco con la función aislada (875 pet. → 119 837 B; 100 pet. → 1 MiB; sin DMA → «n/d»).

### 19.6 Procedimiento de pruebas (no ejecutado: necesita hardware)
En la Kingston Clase 4 (sin datos): `max_blk_count=240` (referencia) y luego 256, 512, 1024, 2048 con `dma_prueba.sh` (lectura) y `dma_prueba_escritura.sh` en zona libre con TAMANO = máximo; después `bench.sh` con cada valor y comparar bytes por petición y MB/s; vigilar `stat_dma_eio`, `-EIO` y el hash. Detenerse en el primer valor que falle: ese revela el ancho de 0x6c. Solo después, la EVO.

## Vigésima tanda: `max_blk_count=2048` permanente y `alcor-fix-0.3`

### 20.1 Resultados en hardware (medidos por el usuario, EVO Select U3 239 GB, `use_dma=1`, `max_blk_count=2048`)
- Pruebas armadas: lectura de 256 KiB OK (Kingston); escritura de 1 MiB OK en la EVO (16,3 MB/s, 255 páginas re-armadas, zona restaurada). La lectura armada de 1 MiB en la EVO salió `NO EJECUTADO` por páginas de ceros (tarjeta casi vacía; ver 20.4).
- `bench.sh` (log `20261219-153710`), 100 MB: escritura **16,96 MB/s** (11,0 con 240), lectura **21,23 MB/s** (20,7 con 240); 100 peticiones de 1 MiB, 0 fallbacks, 0 EIO, 3/3 sha256 OK. Confirma la hipótesis de 19.1: la escritura dependía del número de peticiones (875 → 100).
- Prueba real: copia de 206 MB de archivos variados, `drop_caches`, `diff -r`: idéntica.

### 20.2 Valor por defecto: 240 en el código, 2048 desde `modprobe.d`
El código conserva `max_blk_count = 240` (el del driver original; comportamiento por defecto sin cambios para quien cargue el módulo sin opciones). El 2048 se activa con `dkms/modprobe-alcor-fix.conf` (`options alcor use_dma=1 max_blk_count=2048`), que lleva en comentarios las cifras medidas y cómo volver a 240 o a PIO. 2048 sigue siendo el **tope** aceptado por el módulo: no hay evidencia del ancho de MMIO 0x6c por encima, y las peticiones mayores no darían más velocidad (la lectura ya está en el techo de High Speed).

### 20.3 DKMS 0.3 (`alcor-fix-0.3`)
`ALCOR_FIX_VERSION` = `alcor-fix-0.3` (ABI sin cambios: `alcor-fix-abi-2`). `dkms/alcor-au6625-0.3/` sincronizado con `src/` (idéntico; compilado como lo hará DKMS en un directorio temporal: mismo `srcversion` que `src/`); `PACKAGE_VERSION="0.3"`; `dkms/sincronizar.sh` y los README apuntan a 0.3. El `README.md` incluye `max_blk_count`, las cifras con la EVO y cómo revertir.

### 20.4 `dma_prueba.sh`: sugerir una posición con datos
Con páginas de ceros en el bloque ya no solo aborta: busca hacia adelante, **solo leyendo por PIO**, una ventana de `TAMANO` bytes sin páginas de ceros (8 ventanas contiguas y luego saltos que se duplican; como mucho 24 candidatos y 120 s; sin pasar del final del dispositivo) y escribe el comando exacto (`sudo ./dma_prueba.sh TAMANO N`). Si no hay ninguna, lo dice y pide copiar archivos grandes a la tarjeta. El veredicto sigue siendo `DMA NO EJECUTADO` (no se hace el DMA en una posición distinta de la pedida sin que lo confirmes). Probado en seco con un archivo de 16 MiB (ceros hasta 9,5 MiB y datos después): sugiere N=2656 con 64 KiB y N=2560 con 1 MiB; con todo ceros no sugiere nada. `dma_prueba_escritura.sh` no lo necesita (la zona se elige a mano y se hace copia).

## Vigesimoprimera tanda: el initramfs SÍ lleva los módulos (corrección de la documentación)

### 21.1 Error mío y corrección
En 18.5 y en el `README.md` afirmé que `alcor` no estaba en el initramfs y que `dracut-rebuild` no hacía falta. **Era falso.** Lo deduje de `lsinitrd /boot/initramfs-linux.img | grep alcor` ejecutado **sin sudo**: el archivo no es legible para el usuario, `lsinitrd` da «Permission denied» y el `grep` no ve nada, que interpreté como «no está». Comprobado en el hardware por el usuario: tras instalar la 0.3, el primer reinicio cargó `alcor-fix-0.2` porque el `dracut-rebuild` hecho al instalar la 0.2 había metido en el initramfs los `alcor*.ko` de `updates/dkms` y `etc/modprobe.d/alcor-fix.conf`; el arranque cargó esos. Tras `sudo dracut-rebuild`, `sudo lsinitrd` muestra `updates/dkms/alcor*.ko.zst` y `etc/modprobe.d/alcor-fix.conf` y carga la 0.3 con `use_dma=1` y `max_blk_count=2048`.
**Regla:** `lsinitrd` sobre `/boot/initramfs-*.img` solo vale con sudo; una salida vacía sin sudo no demuestra nada.
### 21.2 Cambios en la documentación
`README.md` y `dkms/README.md`: `sudo dracut-rebuild` es **obligatorio** (no opcional) tras `dkms install`, tras `dkms remove`/desinstalar, tras instalar o cambiar `/etc/modprobe.d/alcor-fix.conf` y al volver a PIO o a 240 bloques; se explica por qué y se añade la verificación `sudo lsinitrd /boot/initramfs-linux.img | grep alcor` (con sudo). El mismo aviso va en un comentario de `dkms/modprobe-alcor-fix.conf`. Solo documentación: ningún cambio de código ni de versión.

## Vigesimosegunda tanda (rama `uhs`): UHS-I (SDR50), experimental, `uhs=0` por defecto

Fuente: `NOTAS.md` §8 (análisis de `AmPeStorU.sys`, del análisis local (no incluido)) y el código de Linux. `dkms/` **no se toca** hasta probar en hardware (sigue en 0.3).

### 22.1 Qué se hizo (un commit por punto, en el orden de §8.7)
1. **Conmutación a 1,8 V** (`alcor_signal_voltage_switch`, `alcor_card_busy`; NOTAS 8.1). El núcleo ya hace: CMD11 → `card_busy` → parar reloj → `start_signal_voltage_switch` → 10 ms → reloj → `card_busy`. Aquí: al enviar CMD11 se arma una comprobación (`vchk`): la primera llamada a `card_busy` exige **CMD y DAT0-3 en bajo** (bit 15 de 0x84, que es el bit 7 del byte 0x85, y bits 3:0 de 0x84); el cambio hace pads Sdr100 (0x43/0x04/0x00), `0x83=0`, 1 ms, **`0x85=0x01`** (byte completo), 1 ms, `0x83=0x80`; la segunda llamada exige **todo en alto**. Cualquier fallo devuelve «ocupado»/`-EAGAIN` o `-EIO`, y el núcleo hace el **ciclo de alimentación** (`power_on_6625` pone OPT=0 = 3,3 V) y repite sin 1,8 V. Los pads vuelven a la banda Sdr25 al reanudar el reloj de identificación (`set_clock` reescribe pads porque `last_sel=0`). Sin CMD11 (`uhs=0`) `card_busy` es el de siempre.
   - **Diferencia con Windows [HIPÓTESIS que tolera el chip]:** los pads Sdr100 se escriben dentro del cambio, no antes de CMD11 (Linux no tiene gancho ahí), y Windows deja el reloj parado ~2 ms y lo reanuda 10 ms antes de comprobar; el núcleo lo deja parado 10 ms y comprueba 1 ms después de reanudarlo.
2. **Reloj y pads de SDR50** (NOTAS 8.3): no hizo falta código nuevo; `alcor_set_clock_6625` ya da para 100 MHz `0x72=0x0333`, `0x88=0`, PLL 400 (0x5e35/0x40) y pads 0x22/0x02/0x00. `set_timing`: con UHS activo, a ≤ 25 MHz (SDR12) se borran los bits de flanco de 0x86 como hace Windows (con `uhs=0` no cambia nada).
3. **`execute_tuning`** (NOTAS 8.5): solo con reloj > 50 MHz. `0x69=0x0c`; para cada fase 0-15 escribe `0x86 = (0x86 & 0xF0) | fase` y hace **una** prueba `mmc_send_tuning()` (CMD19, 64 bytes, patrón estándar); elige el centro `(inicio+fin)>>1` del tramo bueno más largo (empates: el primero, sin dar la vuelta); restaura `0x69`. Timeout de comando 1 s durante el barrido (Windows: `timeout del tuning`). **`dev_info`:** `alcor-fix: UHS: tuning CMD19: fases buenas 0x0ff0 [----XXXXXXXX----] (0..15), tramo 4-11, elegida 7`. Comprobado en seco con un programa en C que contiene el mismo bucle: 11 máscaras (todo bueno, nada, tramos separados, bordes, empates).
   - No hay la segunda pasada de Windows con ACMD13 (PROBABLE, 8.5 paso 3) ni re-tuning periódico (Windows no lo tiene); el núcleo sí puede pedir re-tuning tras un error CRC.
4. **Vuelta atrás** (NOTAS 8.3.1 y 8.5): si **ninguna fase** pasa, se quitan los caps UHS y se devuelve `-EIO`; el núcleo apaga y reintenta **sin S18R**, así que la tarjeta acaba en High Speed a 3,3 V. Si hay un **error de E/S** en SDR50 con reloj > 50 MHz (no durante el tuning): se quitan los caps UHS y el **reloj se limita a 50 MHz sin reiniciar la tarjeta** (SDR50 a 50 MHz es válido y no desmonta el sistema de ficheros; `mmc_claim_host` y `mmc_hw_reset` no están al alcance de un driver de host). Es la «reducción de reloj» de Windows, **no** un regreso a 3,3 V: para eso hace falta sacar y meter la tarjeta o recargar el módulo. Al quitar la tarjeta (`cd_work`) los caps UHS se restauran; un encendido nuevo quita el límite de reloj.
5. **Parámetro `uhs`** (int, 0444, **def. 0**): `50` = SDR12/SDR25/SDR50; `104` = de momento igual que 50 (con aviso); otro valor = desactivado (con aviso). DDR50 y SDR104 siguen fuera de los caps.
6. **`probar.sh` y `bench.sh`**: muestran el «modo de bus final»: mensajes `new … card` y `alcor-fix: UHS` del journal y, si se puede leer (root), `/sys/kernel/debug/mmc*/ios` (reloj, timing spec, tensión, ancho). `bench.sh` cuenta como error del kernel «UHS desactivado» y «FALLO».

### 22.2 Comprobado en seco (sin cargar módulos, sin sudo)
- `make` sin avisos tras cada commit; `modinfo` muestra `uhs`; con `uhs` sin definir el único cambio observable en tiempo de ejecución es el `execute_tuning` del ops (el núcleo solo lo llama en modos UHS) y el armado de `vchk` en CMD11 (que el núcleo no envía sin caps UHS).
- Bucle de selección de fase en un programa de prueba aparte (ver 22.1.3). `bench.sh` en un directorio temporal con `BENCH_FORCE=1` (muestra «modo de bus»); `bash -n` de ambos scripts; fragmento de `probar.sh` con un log falso.
- **No probado:** nada de esto se ha ejecutado contra el chip.

### 22.3 Procedimiento de pruebas (de menos a más riesgo; todo con la EVO, que tiene copia)
Ver el mensaje final de la sesión (comandos en orden). Resumen: (1) `probar.sh` con `uhs=50`, use_dma=0 (solo PIO): ¿se detecta «ultra high speed SDR50» y salen las líneas `lineas … correcto` y `tuning`? (2) leer algo pequeño por PIO y comparar; (3) `dma_prueba.sh` con `uhs=50`; (4) `bench.sh`. Si algo falla: volver a `uhs=0`.
**Tarjeta colgada tras CMD11:** el núcleo ya hace un ciclo de alimentación completo en cada fallo (OPT=0, VDD fuera 100 ms). Si aun así no responde: sacar y meter la tarjeta (el rescan reenciende); si no, `rmmod alcor` (`hw_uninit` corta VDD y pone OPT=0) y cargar de nuevo con `uhs=0`; el reinicio solo si el chip entero no responde (AER/DPC, como en `logs/20261219-130229.txt`).

## Vigesimotercera tanda (rama `uhs`): diagnóstico del fallo «lineas en alto» (log 160734)

Resultado en hardware (EVO, `uhs=50`): CMD11 responde bien (resp0 `0x00000320`) y «en bajo tras CMD11: correcto», pero «en alto tras el cambio»: **FALLO en los 12 intentos**; el núcleo dice «Skipping voltage switch» y monta en High Speed a 3,3 V sin errores ni reinicios. El fallback funciona. Hipótesis del usuario: A) el host no pasó a 1,8 V (¿`Aux18vEn`?), B) se comprueba demasiado pronto, C) 0x84 no tiene los bits donde creemos (si siempre fueran 0, «en bajo» pasaría siempre).

### 23.1 Parámetros nuevos (todos solo con `uhs=50`; los diagnósticos apagados por defecto)
- **`uhs_diag`** (bool, 0644, def. 0): `dev_info` con 0x84 crudo (16 bits, con CMD y DAT3-0 desglosados), 0x85, 0xf1 y 0xeb: en reposo antes de CMD11, justo tras CMD11, a +1/+5/+10/+20 ms del cambio y en la comprobación final. Añade ~20 ms al cambio. Distingue C (en reposo a 3,3 V las líneas deben leer alto: 0x800F) de A/B.
- **`uhs_check_ms`** (uint, 0644, **def. 10**, como Windows): espera dentro de `card_busy()` antes de la comprobación «en alto». El núcleo no deja controlarlo (espera 1 ms tras reanudar el reloj), pero llama a `card_busy()` justo en ese punto y en contexto que puede dormir. 0 = sin espera extra.
- **`uhs_aux18v`** (bool, 0444, def. 0, experimental, solo variante B): pone `0xf1` bit 4 antes del cambio y lo quita al volver a 3,3 V, en cada encendido/apagado y al descargar (solo si lo puso él).
- **`uhs_tries`** (uint, 0644, def. 3; 0 = el del núcleo): tras N cambios fallidos en la misma tarjeta no se envía CMD11 y se devuelve `-EOPNOTSUPP`. El núcleo reintenta mientras el error sea `-EAGAIN` (10 veces, ~0,5 s cada una = ~5 s); con otro error deja de pedir S18R. [PROBABLE: lo recuerdo del código de `mmc_sd_get_cid`, no he podido verlo aquí; el log dirá si funciona.] El contador se pone a 0 al conseguir un cambio y al quitar la tarjeta.

### 23.2 Qué dice NOTAS de `Aux18vEn` y riesgo de escribirlo
§2.10: en la variante B, 0xf1 bits 4-7 se copian de 0xeb (bit 3→4); §8.2: la clave `opción de chip: 1,8 V auxiliar` solo alimenta 0xf1 bit 4 (con su bit 7 = «usar mi valor») y **Windows no la consulta para decidir UHS**. Que signifique «1,8 V auxiliar» es **HIPÓTESIS** (solo el nombre). Con 0xeb = 0x00 el bit 4 vale 0 por configuración del chip/firmware. **No hay ningún riesgo conocido** porque nadie lo ha probado a 1; el riesgo desconocido es que 0xeb=0 signifique «la placa no tiene ese suministro» y activarlo lo habilite sin nada conectado (en el peor caso, 1,8 V sin regulación en un pin o ningún efecto). Por eso es de solo-carga (0444), vuelve a 0 y no se usa por defecto.

## Vigesimocuarta tanda (rama `uhs`): descartar el reloj (hipótesis D) y comparar con Windows

### 24.1 Resultado del diagnóstico (log 161156, 3 intentos idénticos)
Reposo `0x84=0x80ff` (mapeo correcto: descarta C); tras CMD11 `0x00f0` (correcto); a +1/+5/+10/+20 ms y en la comprobación final `0x01f0` (CMD y DAT0-3 bajos, no cambia con el tiempo: descarta B). `uhs_tries=3` funcionó. Matiz: 0x85 es el byte alto de la lectura de 16 bits de 0x84, así que su bit 0 no demuestra el 1,8 V del host; y las muestras de +N ms se tomaban con el reloj parado por el núcleo (`0x72=0`).

### 24.2 Cambios (un commit cada uno; `dkms/` sin tocar; por defecto nada cambia)
1. **`uhs_diag` ampliado** (`alcor_pci.c` + `alcor.c`, **ABI `alcor-fix-abi-3`**: `probar.sh` carga los dos de `src/`, DKMS sigue en abi-2): registro en un anillo de **todos** los accesos MMIO (lecturas y escrituras, ancho, tiempo en µs y delta) desde que se envía CMD11 hasta la comprobación final o el primer fallo; se vuelca de una vez al final (sin printk durante la captura, para no distorsionar tiempos). Además un volcado `UHS clk` con 0x83, 0x72, 0x88, 0x86, 0x69, 0x70, 0x7a, 0x82, pads y PLL (0x1a5, 0x1a6, 0x1a8, 0x1aa) a +20 ms y en la comprobación final.
2. **`uhs_win` bit 0** (uint, 0644, def. 0): justo tras `0x83=0x80` del cambio, reprogramar el reloj de identificación (Windows nunca deja 0x72 a 0).
3. **`uhs_win` bit 1**: pads Sdr100 (0x43/0x04/0x00) **antes** de enviar CMD11, no durante el cambio.
4. **NOTAS.md 8.9**: tabla paso a paso Windows (desensamblado) frente a Linux, anchos de acceso y respuestas a las preguntas (no hay registro legible de «1,8 V del host» distinto de las líneas; Windows no relee 0x85; escribe 0x85 con 8 bits, igual que Linux).

### 24.3 Diferencias que quedan sin tocar
Orden 0x72/0x88 (Linux escribe 0x72 y luego 0x88; Windows al revés; mismo valor en 400 kHz y 100 MHz) y 0x83=0x80 antes de cada comando sin datos (Linux no). `uhs_aux18v` sin probar, a petición.

## Vigesimoquinta tanda (rama `uhs`): volcado de Windows en SDR104, 0xF1 y diff automático

### 25.1 Dato nuevo (volcado de BAR0 con el driver de Windows, tarjeta en SDR104, 85/76 MB/s)
Guardado en `docs/windows-mmio-sdr104-20261219.txt`. Confirma 0x72=0x01B3, 0x88=0x01, pads 43/04/00, 0x86=0xCB. En Windows `0x84/0x85 = FF 81` (líneas en alto, 0x85 bit 0 = 1,8 V), `0x83 = 0x00` en reposo, `0x52 = 0x10`, **`0xF1 = 0x07` (Linux 0x05)**, `0xF8 = 0xEC`.

### 25.2 Análisis de 0xF0/0xF1/0xF8 (NOTAS 8.10)
Una única escritura a 0xF1 en todo el driver, en la rutina de ajuste inicial de 0xF1, en el arranque y la reanudación (antes de tocar la tarjeta; nunca más). El bit 1 sale de las claves RTD3 `NewDevUseNewPolling`/`OldPolling` (def. OldPolling=1), las mismas que deciden 0xF8=0xEC al entrar en D3: **PROBABLE** que sea la política de RTD3 y no una opción de UHS; que haga falta para UHS es HIPÓTESIS. 0xF0 no se escribe nunca.

### 25.3 Cambios (`dkms/` sin tocar; por defecto nada cambia)
- **`uhs_f1`** (uint, 0444, def. 0; ej. `0x02`): máscara OR para 0xF1 (solo variante B, nunca otros registros), aplicada en `hw_init` (arranque/reanudación = el punto de Windows). Se restaura el valor original al descargar y cuando `uhs_tries` agota los intentos de 1,8 V; se vuelve a aplicar al quitar la tarjeta. Aviso: Windows nunca lo restaura (el cambio es estático); la restauración la pidió el usuario.
- **`uhs_diag`**: tras el intento de cambio (o el primer fallo) vuelca 0x10-0xFF con el formato del volcado de Windows y un **diff automático** (`UHS diff 0xNN: linux=… windows=… (xor …)`). **0x00-0x0F no se leen** (punteros/estado de DMA y el FIFO de datos en 0x08). **Nunca se escribe 0x0C**. Comprobado en seco con un programa de prueba que contiene la misma función: formato idéntico, 4 diferencias detectadas en un caso simulado. Diferencias esperables aun sin fallo: 0x52 (Linux 0x04, Windows 0x10), 0xF1, y todo lo que dependa del estado de la tarjeta.

## Vigesimosexta tanda (rama `uhs`): diff de registros frente a Windows (log 164512)

`uhs_f1=0x02` no arregló el cambio a 1,8 V (descartado). Análisis en `NOTAS.md` 8.11: ninguna de las diferencias de configuración es un registro de señalización UHS; las escrituras de Windows que Linux no hace son 0x51 (LED), 0x52 bit 4, 0x53 y 0x54/0x56 (LTR) y 0xB4 (interrupciones de Memory Stick). 0x80 no lo escribe Windows (registro de estado); 0x82 no se toca en el cambio y Windows lo pone a 0x20 solo tras ACMD6 (sin discrepancia); 0x6C/0x6E son por petición.

Nuevos bits de `uhs_win` (todos aplicados en `hw_init`, variante B, restaurados al descargar y al agotar `uhs_tries`, reaplicados al quitar la tarjeta; por defecto 0):
- **bit 2 (4)**: `0x52 |= 0x10` (Windows escribe 0x14; el bit 2 es un pulso que se borra solo, como lo demuestra que Linux escriba 0x04 y lea 0x00).
- **bit 3 (8)**: LTR (`0x54=0x9008`, `0x56=0x9005`, config `0x104=0x90059008` si la capacidad LTR está en 0x100, `0x53=0x01`), solo con `DevCtl2.LTR_EN` como Windows.
- **bit 4 (16)**: `0x51 = 0x03` (LED).
No se replica 0xB4 (Memory Stick: sin manejador, riesgo de IRQ compartida desatendida). **Nunca se escribe 0x0C.** Combinación más fiel: `uhs=50 uhs_diag=1 uhs_check_ms=10 uhs_f1=0x02 uhs_win=31` (bits 0-4).

Nota: con `uhs_diag` el reloj sigue parado ~+20 ms más por las muestras; con `uhs_win` bit 0 se reprograma justo después de `0x83=0x80`, así que esas muestras ya ven el reloj en marcha. `uhs_win` bit 0 aún no se había probado en hardware cuando se hizo el diff.

## Vigesimoseptima tanda (rama `uhs`): MMIO > 0xFF y configuracion PCI en AmPeStorU.sys

`uhs_win=23` (reloj reprogramado al instante, pads antes de CMD11, 0x52, 0x51), `uhs_f1=0x02` y `uhs_check_ms=10` siguen fallando (log 165254): descartados reloj, tiempos, 0xF1, 0x51, 0x52 y LTR. Hipotesis del usuario: regulador de los pads en 0x100-0x1FF.
- Analisis (NOTAS 8.12): barrido del desensamblado completo: **las unicas escrituras de Windows a MMIO > 0xFF son 0x1a5/0x1a6/0x1a8/0x1aa (PLL) y no lee nada > 0xFF**; ninguna es candidata a regulador, asi que **no se anade `uhs_win` bit 5**. Las escrituras de Windows al espacio de configuracion PCI son LTR/L1 Substates/ASPM y ocurren en arranque, reanudacion y D3, **no en el camino del cambio a 1,8 V**.
- **`uhs_diag`** (ahora `int`): `1` vuelca ademas el bloque del PLL 0x1A0-0x1AF tras el intento de cambio (el resto de 0x100-0x1FF sale como `xx`); `2` lee todo 0x100-0x1FF. Motivo: Windows nunca lee esa zona, asi que no se puede garantizar que leerla sea inocua. Probado en seco (programa de prueba con la misma funcion: 16 lecturas con `uhs_diag=1`, 256 con 2). Nunca se escribe 0x0C.

## Vigesimoctava tanda (rama `uhs`): `uhs_win` bit 5, ignorar la comprobacion «en alto»

Diagnostico experimental (def. 0): con `uhs_win` bit 5 (32), si tras el cambio a 1,8 V las lineas leen bajo, `card_busy()` registra 0x84 (`UHS: uhs_win bit5: lineas en BAJO (0x84=0x....)... se IGNORA`) y devuelve exito, asi que el nucleo sigue con la inicializacion UHS (SDR50, CMD19/tuning). Sirve para saber si la lectura de 0x84 a 1,8 V es fiable o si el cambio en realidad funciona. No cuenta como fallo de `uhs_tries`. Si la tarjeta de verdad no conmuto, el tuning (16 fases) o la E/S fallaran y actua el fallback normal (caps UHS fuera, el nucleo apaga y reintenta sin S18R a 3,3 V). La comprobacion «en bajo» tras CMD11 no se toca.

## Vigesimonovena tanda (rama `uhs`): UHS funciona (SDR50); la comprobacion de lineas a 1,8 V deja de decidir

**Resultado en hardware** (`uhs=50 uhs_win=55`, log `20261219-202055.txt`): la EVO entra en SDR50 a 1,8 V; tuning `0xfff3`, elegida 9; `bench.sh` 100 MB: **lectura 39,08 MB/s, escritura 32,46 MB/s** (antes ~21/~17), 3/3 sha256 OK, 0 errores; lectura de 206 MB verificada con `diff`, `fsck` limpio. Conclusion (NOTAS 8.13): el cambio de tension siempre funciono; 0x84 no refleja las lineas a 1,8 V en este chip y nuestra comprobacion abortaba un cambio bueno.
- `card_busy()`: tras el cambio a 1,8 V ya no se decide con 0x84 (se registra como informativo si lee bajo); valida el tuning y, si falla, el fallback de siempre (caps UHS fuera, 3,3 V). Se mantiene la comprobacion «todo en bajo» tras CMD11. Windows si comprueba `0x84 & 0x800F == 0x800F` a los 10 ms; por que en Linux lee distinto queda como pregunta abierta.
- `uhs_win`: bit 5 obsoleto (aceptado), **bit 6 (64)** = comprobacion estricta de antes (solo para comparar). Los bits 2-4 solo activan la configuracion de arranque (antes cualquier bit > 3 lo hacia).
- Por defecto (sin `uhs`) nada cambia.

## Trigesima tanda (rama `uhs`): `uhs=104` (SDR104, experimental)

`uhs=104` anade `MMC_CAP_UHS_SDR104`; reloj 208 MHz, pads, PLL 416, 0x88 y 0x86[7:6] ya los programaban `set_clock`/`set_timing` (NOTAS 8.3). `uhs_mode` (fallback por errores de E/S a 50 MHz) cubre SDR50 y SDR104. Si el tuning de SDR104 no halla fase buena se quita solo el cap SDR104 (el nucleo reinicia la tarjeta y negocia SDR50; `host->no104`, se rearma al quitar la tarjeta). Compila sin avisos; **sin probar en hardware**. No se escribe 0x0C.

## Trigesimoprimera tanda (rama `uhs`): SDR104 validado en hardware

`uhs=104 use_dma=1 max_blk_count=2048`, sin `uhs_f1` ni bits de `uhs_win`, EVO Select U3: tuning `0xfe47` (elegida 12; reproducible al reinsertar; tras resume `0xfe4f`, 12); `bench.sh` 100 MB x6: **lectura 60,0-61,5 MB/s, escritura 46,0-46,4 MB/s**, 18/18 sha256, 0 errores del kernel; copia de 206 MB + `diff` identica; reinsercion y suspend/resume correctos (sigue en SDR104 a 1,8 V). SDR50 minimo (solo `uhs=50`): 39/32 MB/s. Progreso (NOTAS 8.14): PIO 1,35/3,76 -> 0.3 21,2/17,0 -> SDR50 39/32 -> SDR104 60/46; Windows 83/74.

## Trigesimosegunda tanda (rama `uhs`): limpieza para fusionar

Se eliminan `uhs_f1`, `uhs_aux18v` y los bits 2-5 de `uhs_win` (0x52, LTR, 0x51 y la comprobacion ignorada), junto con sus campos y funciones (~200 lineas): no hicieron falta. `uhs_win` queda como diagnostico con los bits 0 (reloj de identificacion justo tras 0x83=0x80), 1 (pads Sdr100 antes de CMD11) y 6 (comprobacion estricta de 0x84). Se mantienen `uhs` (def. 0), `uhs_diag` (def. 0), `uhs_check_ms`, `uhs_tries`. Comportamiento por defecto (uhs=0) sin cambios. Los analisis de NOTAS 8.9-8.12 quedan como documentacion de Windows.

## Trigesimotercera tanda (master): fusion de `uhs` y paquete DKMS 0.4

Se fusiona la rama `uhs` en `master` (alcor-fix-0.4). Nuevo paquete `dkms/alcor-au6625-0.4` (el 0.3 se conserva en el repositorio), con ABI `alcor-fix-abi-3` (cambia la interfaz entre modulos: `alcor_pci` exporta el grabador de accesos MMIO que usa `uhs_diag`; **hay que instalar los dos modulos juntos**, como siempre). `modprobe-alcor-fix.conf`: `options alcor use_dma=1 max_blk_count=2048 uhs=104`. Valor por defecto del modulo sin el .conf: `uhs=0`, sin cambios. README: como desactivar UHS (`uhs=0`); UPSTREAM.md: punto 9 (parche UHS-I). srcversion de `alcor.ko` compilado en este equipo: `FC10AF2E60FA7D17D7727D3`.

## Trigesimocuarta tanda (master, 2026-12-20): alcor-fix-0.5, `dma_mode=2`

**Fecha: 2026-12-20. Versión `alcor-fix-0.5`, paquete DKMS `alcor-au6625` 0.5, etiqueta `v0.5`.** Instalada por DKMS y verificada tras reiniciar en el equipo de pruebas (`dma_mode=2`, 256 páginas por tramo, escrituras por tramos, SDR104).

Nuevo paquete `dkms/alcor-au6625-0.5` (el 0.4 se conserva en el repositorio); `ALCOR_FIX_VERSION` = `alcor-fix-0.5`, ABI sin cambios (`alcor-fix-abi-3`). Contenido respecto a la 0.4, todo en `alcor.c` (detalle en `NOTAS.md` §10.8-10.10, `docs/plan-dma-adma.md` y `docs/escalera-dma-mode2.md`):
- **`dma_mode=2`** (parámetro `0444`, def. 0): el chip recibe tramos de hasta `dma_seg_max_pages` páginas contiguas (def. 1, tope 4096; 256 = 1 MiB) con el contador de páginas (MMIO 0x05) y la dirección (MMIO 0x00), sin tocar MMIO 0x0c: una IRQ `DMA_END` por tramo en lugar de una por página. `dma_mode2_writes` (def. 0) lo extiende a las escrituras. Solo con `use_dma != 0`, familia 6625 e IOMMU de traducción; si no, avisa y usa `dma_mode=0`.
- Con `dma_mode=2`, `mmc->max_seg_size` = `max_blk_count` × 512 (el núcleo MMC lo copia al límite de segmento del PCI y el IOMMU fusiona las páginas); con `dma_mode=0` sigue en 4 KiB.
- Red de seguridad: lectura de vuelta del contador y del puntero tras cada armado, comprobación de alineación a 4 KiB y de 32 bits de cada segmento mapeado, y ante cualquier anomalía o error en un tramo largo: `-EIO` y modo 0 hasta recargar el módulo.
- Medición: `dma_timing` (tiempos por página, re-armado, CMD12/CMD13, huecos), `dma_map_dbg`, contadores de tramos y segmentos; `bench.sh`, `dma2_lectura.sh`, `dma2_escritura.sh`, `dma2_vigilante.sh`.
- **Valores por defecto del módulo sin cambios** (`use_dma=0`, `dma_mode=0`, `uhs=0`). `dkms/modprobe-alcor-fix.conf` pasa a activar `use_dma=1 max_blk_count=2048 uhs=104 dma_mode=2 dma_seg_max_pages=256 dma_mode2_writes=1`; el de la 0.4 queda como `dkms/modprobe-alcor-fix-0.4.conf`. `dkms/sincronizar.sh` copia ahora al árbol 0.5.
- Medido con `fio` (O_DIRECT, 1 MiB, cola 1; Samsung EVO Select U3, SDR104): **0.5 lectura 86,8 MB/s, escritura 62,8 MB/s**; `dma_mode=0` (como la 0.4) lectura 70,5 MB/s y escritura ~45 MB/s; Windows 83 / 74 (una sola captura de CrystalDiskMark). Estabilidad verificada en hardware: copia de 56 ficheros + 1 GiB con remontado y sha256 (`dma2_estabilidad.sh`), reinserción de la tarjeta y suspender/reanudar, todo correcto.
- **Corrección (falso positivo de anomalía):** con la tarjeta ya desmontada, al sacarla el núcleo envía CMD13, que falla con `-ENOMEDIUM`; el driver lo contó como «anomalía» de `dma_mode=2` y pasó a modo 0. Causa: `dma_used` y `dma_run_max` solo se ponían a cero al preparar una petición **con datos**, y un CMD13 heredaba los de la última. Ahora `alcor_request()` los pone a cero al empezar cada petición, y la detección exige que la petición lleve datos, que no sea `-ENOMEDIUM` y que la tarjeta siga presente. El vigilante no cambia (sigue vigilando el mensaje de anomalía, que ya no sale en una extracción).
- **Corrección (`probar.sh`, «insmod: File exists»):** el bloqueo de udev (`/run/modprobe.d`) no impidió dos veces que se cargara el `alcor` de DKMS 0.4. Ningún commit anterior había cambiado el orden ni el bloqueo; hipótesis: el `libkmod` de `systemd-udevd` solo relee la configuración cuando cambia un directorio que ya existía al arrancar y `/run/modprobe.d` no existía entonces. Ahora, si el `insmod` falla y lo cargado no es el de `src/` (comparando `srcversion`), se descarga con `timeout 120 rmmod alcor` y se reintenta hasta 3 veces; si no se puede, aborta sin cargar nada raro.

## Trigesimoquinta tanda (master, 2026-12-20): alcor-fix-0.6, peticiones de 2 y 4 MiB con `dma_mode=2`

**Fecha: 2026-12-20. Versión `alcor-fix-0.6`, paquete DKMS `alcor-au6625` 0.6, etiqueta `v0.6`.** Verificada en hardware (lecturas A1-A4 con sha256, escritura con REMOUNT, estabilidad: copia + 1 GiB, reinserción y suspender).
- Con `dma_mode=2`, `max_blk_count` admite hasta 8192 bloques (4 MiB); con `dma_mode=0` el tope sigue en 2048. `mmc->max_segs`, `max_seg_size`, `max_req_size` y los límites DMA del PCI siguen a `max_blk_count`; si `dma_mode=2` no se puede activar el tope vuelve a 2048. Si `dma_seg_max_pages` es menor que las páginas de la petición se arman varios tramos por petición.
- Watchdog de DMA con margen por página del tramo, solo con tramos de varias páginas (1 ms por página en lectura, 4 ms en escritura).
- `bench.sh` / `dma2_*.sh`: bytes por petición y CMD12 por MB. `dma2_comun.sh`: patrón único de alertas del journal, limitado al tiempo de la prueba y sin las líneas normales de arranque (`AER: enabled`, `DPC: enabled`, DMAR, PME, `_OSC`); lo usan también el vigilante y `dma2_estabilidad.sh` (antes contaba 20 «alertas» que eran inicialización).
- `dkms/alcor-au6625-0.6` (la 0.5 se conserva); `dkms/modprobe-alcor-fix.conf` = `use_dma=1 max_blk_count=8192 uhs=104 dma_mode=2 dma_seg_max_pages=1024 dma_mode2_writes=1`, el de la 0.5 queda como `modprobe-alcor-fix-0.5.conf`; `dkms/sincronizar.sh` copia al árbol 0.6. **Valores por defecto del módulo sin cambios.**
- Medido (`fio`, SDR104, Samsung EVO Select U3, sha256 correcto): lectura 87,9-89,5 MB/s con `dma2_lectura.sh` (A1-A4), 93,0 MB/s con `fio` bs=4M cola 8; escritura 72,5 MB/s verificada con REMOUNT y 74,8 / 75,5 MB/s con `fio` bs=4M cola 1 / 8. CMD12: 27 × 3,0 ms = 82 ms por 100 MB (con 1 MiB por petición: 102 × 3,3 ms = 339 ms).

## Trigesimosexta tanda (rama v0.7-exp, 2026-12-20, NO publicada): `dma_bounce`, DMA con bufer intermedio

**Versión `alcor-fix-0.7-exp` (solo `src/`; los paquetes DKMS 0.5 y 0.6 y las etiquetas no se tocan). Sin probar en hardware.**
- `alcor.c`: parámetro `dma_bounce` (0444; 0 = no, defecto, igual que la 0.6; 1 = siempre, también con IOMMU; 2 = solo sin IOMMU de traducción). Bufer contiguo reservado una vez (`GFP_DMA32`, `dma_map_single`; `max_blk_count*512`, si no 1 MiB, si no ninguno), escritura = copia antes del comando, lectura = copia en un trabajo (proceso) antes de completar, con `dma_sync_single_*`. Sin IOMMU de traducción el DMA solo va por el bufer; si no se reservó, PIO. `dma_mode=2` se permite sin IOMMU solo con bufer. `pre_req` no mapea en este modo.
- Contadores `stat_bnc_reqs/bytes/ns/pio`; `bench.sh` y `dma2_*.sh` imprimen la línea «bounce» (ms por MiB y % de la pared). `dma2_comun.sh`: también `BUG:`/`Oops`/`Bad page`/`general protection` como alertas.
- `probar.sh`: con `dma_bounce` no exige IOMMU de traducción y aborta si el bufer no se reservó o el parámetro no quedó como se pidió.
- `NOTAS.md` §11 (motivos de seguridad vigentes y no vigentes, diseño, coste), `docs/escalera-dma-mode2.md` §9 (escalera A/B/C con los pasos de GRUB).

## Trigesimoséptima tanda (2026-12-20): alcor-fix-0.7, DMA sin IOMMU y valores por defecto automáticos

**Versión `alcor-fix-0.7`, paquete DKMS `alcor-au6625` 0.7.** Verificada en hardware con la IOMMU puesta (`dma_bounce=1`) y **sin IOMMU** (arranque sin `intel_iommu=on`, sin grupo IOMMU): sha256 correcto, 0 EIO / contador / puntero, 0 alertas; lectura 88,4-88,5 MB/s, escritura verificada 72,7-72,9 MB/s, `fio` bs=4M escritura 74,2-74,3 y lectura cola 8 92,0; estabilidad (57 archivos + 1 GiB, `diff` limpio). Copia del búfer 0,14 ms/MiB (1,2 %).
- `dma_bounce` (0/1/2) y búfer intermedio contiguo por debajo de 4 GiB (de la rama `v0.7-exp`; `NOTAS.md` §11.1-11.6). Sin IOMMU de traducción el DMA solo va por el búfer; si no se reserva, PIO.
- **Valores por defecto automáticos por familia de chip** (`NOTAS.md` §11.7): `use_dma`, `uhs`, `dma_mode`, `dma_bounce`, `max_blk_count`, `dma_seg_max_pages`, `dma_mode2_writes` valen «automático» y en la 6625 se resuelven a `1 / 104 / 2 / 2 / 8192 / 1024 / 1`; en otro chip, PIO sin UHS. Lo explícito manda; las salvaguardas no cambian. El módulo imprime `alcor-fix: parametros efectivos …`. `dma_mode2_writes` pasa de bool a int (acepta `-1`, `0`, `1`).
- `dkms/alcor-au6625-0.7` (0.6 se conserva), `dkms/modprobe-alcor-fix.conf` pasa a ser solo un ejemplo (el de la 0.6 queda como `modprobe-alcor-fix-0.6.conf`), `dkms/sincronizar.sh` copia a 0.7.
- `README.md` (en/es): `intel_iommu=on` ya no hace falta, búfer, coste medido y menor protección sin IOMMU, instalar = solo DKMS. `probar.sh` asume los valores automáticos al comprobar la IOMMU. `docs/escalera-dma-mode2.md` §9: `iommu=pt` solo en Arch deja el IOMMU apagado; §9.D quita `intel_iommu=on` de GRUB.
- Verificación final del paquete DKMS 0.7 instalado, sin IOMMU y sin `/etc/modprobe.d` (`NOTAS.md` §11.8): `fio` bs=4M escritura 72,9 / lectura cola 8 91,8 MB/s; 500 MB con `cp` + remontaje + sha256 correctos; lectura tras suspender y tras reinsertar 88,4 MB/s, sha256 correcto, 0 alertas. Corregido `dma2_escritura.sh`/`dma2_estabilidad.sh`: `dma_mode2_writes` se acepta como `Y` o `1`.
- Segunda tarjeta verificada con la 0.7 (`NOTAS.md` §11.9): Kingston SDHC 8 GB clase 4, exFAT sin tabla de particiones, High Speed 50 MHz 3,3 V (sin UHS, correcto); `fio` bs=4M lectura cola 8 22,3 MB/s (89 % del bus), escritura 5,0 MB/s (límite de la tarjeta); 300 MB con `cp` + remontaje + sha256 correctos; 0 errores. `dma2_*.sh` y `bench.sh`: el punto de montaje por defecto es el `mmcblk` montado (con o sin particiones, cualquier etiqueta).

## Trigesimoctava tanda (2026-12-20): paquete AUR `alcor-au6625-dkms` 0.7 (preparado, sin publicar)

- `aur/`: `PKGBUILD` (arch=any, depends=dkms, `GPL-2.0-or-later` como en los ficheros originales, fuente = tarball del tag `v0.7` con sha256 real, instala `dkms/alcor-au6625-0.7` en `/usr/src/alcor-au6625-0.7`, comprueba que `PACKAGE_VERSION` coincide con `pkgver`), `alcor-au6625-dkms.install` (mensajes; no reconstruye nada), `.SRCINFO`.
- Comprobado el comportamiento de los hooks estándar: los de mkinitcpio y eos-dracut se disparan con `usr/src/*/dkms.conf` y corren después del de DKMS, así que regeneran el initramfs solos; no se incluye ningún hook propio.
- README (en/es): instalación por AUR como método principal y la manual como alternativa.
- Paquete probado en hardware (2026-12-20): `pacman -U alcor-au6625-dkms-0.7-1` ejecutó el hook de DKMS y el de dracut, el initramfs lleva los módulos nuevos y, tras reiniciar, `alcor-fix-0.7` con la tarjeta funcionando; `/usr/src/alcor-au6625-0.7/dkms.conf` pertenece al paquete. `namcap`: solo el falso positivo habitual de los paquetes DKMS. **Publicación en el AUR pendiente** (el registro de cuentas está cerrado temporalmente): mientras tanto el método principal es `git clone … && cd alcor-fix/aur && makepkg -si` (`aur/README.md` y README actualizados).

