# Escalera de pruebas de dma_mode=2 (solo lectura)

Para ejecutar **tú**, en el orden indicado. Nada de esto se ha ejecutado en hardware. Si algún escalón falla, se
**detiene la escalera**: no se sube al siguiente ni se relaja ninguna comprobación (los fallos del driver se estudian,
no se desactivan). Comportamiento del modo en NOTAS.md §10.8; plan general en `docs/plan-dma-adma.md`.

## 0. Antes de empezar

1. Arranque limpio (si se pudiera, con `iommu.strict=1` en la línea del núcleo: con vaciado perezoso, un destino
   equivocado podría caer en una página ya reutilizada). Ninguna tarjeta montada.
2. IOMMU en traducción: `ls /sys/bus/pci/devices/0000:02:00.0/iommu_group` existe y
   `cat /sys/kernel/iommu_groups/$(basename $(readlink /sys/bus/pci/devices/0000:02:00.0/iommu_group))/type` dice
   `DMA` o `DMA-FQ`.
3. `cd src && make` sin avisos; el lector responde: `setpci -s 02:00.0 VENDOR_ID` = `1aea`. No existe
   `ABORTADO-REQUIERE-APAGADO.txt` en la raíz del repo.
4. **Terminal 2, vigilante, encendido durante todo lo que sigue:** `sudo ./dma2_vigilante.sh`. Mira el journal del
   núcleo y el lector cada segundo (AER, DPC, TLP mal formado, fallo de DMA de la IOMMU, `not ready`, `CHIP 0xff`,
   `INT_STATUS=0xffffffff` y las anomalías de alcor-fix). Si salta, crea `ABORTADO-REQUIERE-APAGADO.txt`, y
   `dma2_lectura.sh` se niega a leer mientras exista.

## 1. Escalón 0: referencia en modo 0 (escribe un fichero de 100 MiB; es lo único que se escribe)

```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=2048 uhs=104 pio_stats=1 dma_timing=1 dma_mode=0" ./probar.sh
# esperar el montaje automático (comprobar que es /run/media/$USER/SDCARD o pasar el punto como argumento)
./dma2_lectura.sh crear
./dma2_lectura.sh leer          # lectura de referencia: sha256 OK, MB/s, tiempos por página
```
Criterio: `crear` termina con `referencia OK` (se relee en modo 0 con el mismo sha256) y `leer` da `lecturas
correctas`, `fallbacks a PIO 0`, `EIO 0`. El hash queda en `logs/dma2-ref.sha256` (local, ignorado por git).
Desmontar antes del siguiente escalón: `umount /run/media/$USER/SDCARD` (o `udisksctl unmount -b /dev/mmcblk0p1`).

## 1b. Escalón 1: dma_mode=2 con `dma_seg_max_pages=1` (comprueba la fusión sin cambiar lo que ve el chip)

En modo 0 el driver limita el segmento de DMA del PCI a 4 KiB a propósito, así que el escalón 0 **no puede** mostrar
fusión (`no fusiona ... a proposito`): no es un fallo. Con `dma_mode=2` el límite sube a 1 MiB y, con
`dma_seg_max_pages=1`, el driver parte cada segmento en tramos de **una** página y escribe 0x05 = 1 y 0x00 = dirección
de cada página, exactamente lo que hace hoy; solo cambia que las direcciones salen de segmentos fusionados.

```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=2048 uhs=104 pio_stats=1 dma_timing=1 dma_mode=2 dma_seg_max_pages=1" ./probar.sh
./dma2_lectura.sh leer
```
**Repetir el escalón 1 (diagnóstico del mapeo).** La primera vez no fusionó porque el núcleo MMC volvía a poner el
límite de segmento a 4 KiB al crear la cola de la tarjeta (NOTAS.md §10.8, «Corrección»). Con el módulo corregido y
`dma_map_dbg=3`, las 3 primeras peticiones imprimen en el dmesg el mapeo real:

```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=2048 uhs=104 pio_stats=1 dma_timing=1 dma_mode=2 dma_seg_max_pages=1 dma_map_dbg=3" ./probar.sh
./dma2_lectura.sh leer
journalctl -k | grep 'dma_map_sg'      # (o dmesg | grep dma_map_sg)
```
Esperado: `nents=256 devuelto=1 max_seg=1048576 boundary=0xffffffff` y `[0] dma=0x... len=1048576`. Si `max_seg` sale
4096, algo más lo está pisando; si `max_seg=1048576` pero `devuelto=256`, el camino es otro (swiotlb/untrusted, o el
dispositivo no usa `iommu_dma_map_sg`): pásame esas líneas. `dma_seg_max_pages=1` hace que el chip siga viendo una
página por armado, como hoy.

Criterio: sha256 OK; línea `segmentos DMA mapeados: 1.0 por peticion (el IOMMU fusiona)` con casi todos los segmentos en
`>=256`; `tramos: 256 por peticion, 1.0 paginas por tramo`; 0 fallbacks, 0 EIO; en el dmesg
`dma_mode=2: segmento DMA maximo 1048576 B, limite de segmento 0xffffffff`. **Si dice `NO FUSIONA`, para aquí**: el
modo 2 no sirve en este equipo tal cual y hay que mirar por qué antes de subir N.

## 2. Escalones 2-6: `dma_seg_max_pages` = 2, 4, 16, 64 y 256

256 es el máximo útil con `max_blk_count=2048` (1 MiB = 256 páginas por petición); el tope duro del driver (4096,
lo que usa Windows) solo importaría con peticiones mayores. Para cada N:

```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=2048 uhs=104 pio_stats=1 dma_timing=1 dma_mode=2 dma_seg_max_pages=N" ./probar.sh
# esperar el montaje
./dma2_lectura.sh leer            # REPS=2 lecturas de 100 MiB con iflag=direct, comparadas con la referencia del escalón 0
umount /run/media/$USER/SDCARD
```
(`dma_seg_max_pages` también se puede cambiar en caliente con `echo N | sudo tee /sys/module/alcor/parameters/dma_seg_max_pages`
entre escalones limpios; recargar con `probar.sh` es lo riguroso porque repite la inicialización.)

**Criterio de cada escalón** (todos, no uno): 
- `RESULTADO: lecturas correctas` y `sha256 OK` en las dos lecturas;
- línea `DMA:` con `fallbacks a PIO 0`, `puntero!=esperado 0`, `contador!=escrito 0`, `EIO 0`;
- línea `tramos:` con ≈ 256/N tramos por petición (2 → 128, 4 → 64, 16 → 16, 64 → 4, 256 → 1) y ≈ N páginas por tramo;
  las IRQ `DMA_END` por petición igual a los tramos por petición;
- línea `segmentos DMA mapeados:` — **si dice `NO fusiona`** el IOMMU no junta páginas, los tramos seguirán siendo de
  una página y el escalón no prueba nada: **para** y avísame (habría que ver el tipo de dominio y su tamaño de
  segmento máximo);
- el vigilante no dijo nada; no hay `alcor-fix: dma_mode=2: anomalia` en `journalctl -k`;
- el dmesg del escalón muestra `alcor-fix: dma_mode=2 (EXPERIMENTAL): tramos de hasta N paginas; lecturas solamente`
  (si dice `uso dma_mode=0`, el modo no se activó: esa lectura es del modo 0).

Anotar por escalón: MB/s, µs por página del ciclo y del re-armado, y huecos. Esperable (hipótesis): el re-armado por
página baja a ~16/N µs y la lectura se acerca a 95-100 MB/s; si no sube, el cuello está en otro sitio (huecos
entre peticiones, 20 %).

## 3. Si salta el vigilante

**Dura** (AER, DPC, `MalfTLP`, `Malformed`, fallo de DMA de la IOMMU, `not ready`, `can't recover`, `D3cold`,
`CHIP 0xff`, `INT_STATUS=0xffffffff`, `VENDOR_ID` distinto de `1aea`):
1. **No toques nada**: no `rmmod`, no `modprobe`, no sacar la tarjeta, no `probar.sh` (con el enlace caído un `rmmod`
   se queda colgado y puede dejar el sistema inestable).
2. Guarda el journal: `sudo journalctl -k -b > ~/dma2-fallo.txt` (**no lo subas al repositorio**).
3. **Apagado completo** (`shutdown`, no reinicio), arrancar, borrar `ABORTADO-REQUIERE-APAGADO.txt`.
4. Volver al escalón 0 (`dma_mode=0`) y comprobar que `leer` da lo de siempre antes de intentar nada más.
   La tarjeta no corre riesgo en un escalón de lectura (el fichero de referencia solo se lee).

**Blanda** (el vigilante marca `alcor-fix: dma_mode=2: anomalia (...)` o `alcor-fix: DMA: ...`, pero `VENDOR_ID` sigue en
`1aea`, sin AER/DPC/IOMMU): el driver ya abortó la petición con `-EIO`, el núcleo la repitió en modo 0 y el
módulo queda en modo 0 hasta recargarlo.
1. Mira el `dev_err` de la anomalía y las líneas `alcor-fix: DMA: contador ... esperado N` / `puntero MMIO 0x00 = ...
   esperado ...`: dicen **qué valor devolvió el chip**; es el dato que hace falta (por ejemplo, si 0x05 devuelve un
   valor truncado, es que no admite N páginas; si el puntero queda en otro sitio, hay que cambiar la comprobación,
   no quitarla).
2. Comprueba que el chip vive: `setpci -s 02:00.0 VENDOR_ID`; `umount`, `sudo rmmod alcor` y volver a cargar con
   `probar.sh ... dma_mode=0`; `./dma2_lectura.sh leer` debe dar sha256 OK. Solo entonces borrar el marcador.
3. No pasar al siguiente escalón: pásame el `dev_err`, las líneas anteriores y la salida de `leer`.

## 4. Al terminar (lectura)

Con la escalera completa y limpia: repetir el escalón con N=256 **dos veces más** (tres lecturas de 100 MiB en total
sin errores) y, después, probar `dma_mode2_writes=1` en una escalera aparte (con copia y restauración, como
`dma_prueba_escritura.sh`). No cambiar los valores por defecto del paquete DKMS hasta tener las tres tandas limpias.

## 5. Escalera de ESCRITURA (`dma_mode2_writes=1`)

**Solo después de la escalera de lectura completa** (hecha: N = 1 … 256 limpios) y con la tarjeta preparada así:
- **haz copia de lo que importe de la tarjeta**: el script solo crea y borra `.dma2-wtest.bin`, pero los metadatos del
  sistema de ficheros (FAT/exFAT, directorios) se escriben por el mismo camino de DMA;
- el fichero de referencia de lectura (`./dma2_lectura.sh crear`, con `dma_mode=0`) ya está en la tarjeta;
- vigilante encendido en la otra terminal (`sudo ./dma2_vigilante.sh`), igual que en lectura.

Escalones N = 2, 16 y 256 (ninguno se salta, en ese orden). Para cada N:
```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=2048 uhs=104 pio_stats=1 dma_timing=1 dma_mode=2 dma_mode2_writes=1 dma_seg_max_pages=N" ./probar.sh
# esperar el montaje
./dma2_escritura.sh                # REMOUNT=1 ./dma2_escritura.sh  para desmontar y volver a montar antes de releer
umount /run/media/$USER/SDCARD
```
(`use_dma=1` es obligatorio: con `use_dma=2` las escrituras van siempre por PIO.) Lo que hace `dma2_escritura.sh`, sin sudo:
1. relee el fichero de referencia en esta configuración y compara su sha256 (si falla, **no escribe nada**);
2. escribe un fichero aleatorio propio de 100 MiB (`dd oflag=direct conv=fsync`, `sync -f`);
3. lo relee con `iflag=direct` (O_DIRECT: no pasa por la caché de páginas, no hace falta vaciarla con sudo) y compara su
   sha256 con el del original local;
4. si todo coincide, lo borra. Si no, **lo conserva** y se niega a empezar otra vez hasta que lo borres a mano.

**Criterio de cada escalón** (todos): `RESULTADO: escritura correcta`; línea `DMA:` de la **escritura** con `fallbacks a PIO 0`,
`puntero!=esperado 0`, `contador!=escrito 0`, `EIO 0`; `tramos:` ≈ 256/N por petición y N páginas por tramo (si salen 256 por
petición con N > 1, las escrituras no están usando tramos: revisa `dma_mode2_writes`); el vigilante en silencio; ningún
`alcor-fix: dma_mode=2: anomalia` en el journal; y en el `dmesg` ningún `timeout` ni `-110`.

Particularidad de escritura: el chip puede estar ocupado (programación de la tarjeta) en mitad de un tramo. El watchdog
de escrituras (3 s sin progreso) se rearma por **tramo**, no por página: con N = 256 una petición de 1 MiB tiene que
terminar dentro de esos 3 s. A 45 MB/s son ≈ 23 ms, pero la primera escritura en una zona virgen de la tarjeta llegó a
tardar 720 ms por página en pruebas anteriores. Si sale un `timeout` en N=256 y no en N=16, es esto.
Anota MB/s de escritura, el reparto de `dma_timing` (ciclo, espera de busy de CMD12, CMD13) y compáralo con el modo 0
(45 MB/s). Esperable (hipótesis): la mejora es pequeña, porque el cuello de la escritura es la tarjeta.

**Si salta el vigilante o el script falla:** igual que en §3 (dura = apagado completo sin tocar nada; blanda = chip vivo,
el driver ya está en modo 0). Con un fallo de datos, el fichero malo queda en la tarjeta y su copia local se indica en la
salida: **no la borres hasta pasármela**. Tras un fallo de escritura, comprobar el sistema de ficheros antes de seguir
(sin montar, con sudo, solo lectura): `sudo fsck.exfat -n /dev/mmcblk0p1` o `sudo fsck.fat -n /dev/mmcblk0p1`.

## 6. Medición justa (tipo CrystalDiskMark) y de dónde salen los huecos entre peticiones

**Dónde salen los huecos.** (a) **Lectura: son el método de medida.** `dd | sha256sum` no solapa lectura y hash; en esta CPU
`sha256sum` de 100 MiB tarda 217 ms, y el hueco medido era de 220-380 ms (NOTAS.md §10.9). `bench.sh` imprime ahora el coste
del hash y la lectura descontándolo; `dma2_lectura.sh` hace una pasada **sin hash** (`dd of=/dev/null`) y otra con hash.
(b) **Núcleo MMC.** El bloque ya solapa la preparación de la petición siguiente: `mmc_blk_mq_issue_rw_rq()` hace `rw_prep`
y `pre_req` (nuestro `dma_map_sg`) mientras la anterior está en curso, luego espera a que acabe y arranca la siguiente. Lo
que queda entre una y otra es: el despertar del hilo que espera (o `queue_work` a `complete_wq`; este host no declara
`MMC_CAP_DONE_COMPLETE`, así que el cierre de cada petición pasa por un cambio de contexto, del orden de decenas de µs
por MiB: candidato a probar, no se ha tocado) y el envío de CMD18/CMD12. (c) **Escrituras:** tras cada petición el
núcleo consulta el estado (CMD13) hasta que la tarjeta deja de estar ocupada; esa espera depende de la tarjeta y va de
decenas a cientos de ms (`tm_c13_*` y la espera de busy de CMD12 en `dma_timing`). (d) **dd con `bs=4M`:** una lectura de
4 MiB se parte en 4 peticiones de 1 MiB que se envían juntas, pero entre una lectura de `dd` y la siguiente la cola se
vacía (no hay solapamiento) y toda la preparación de la siguiente queda en el hueco.

**Medición justa con `fio`** (no está instalado en este equipo y no lo he instalado: `sudo pacman -S fio` si quieres).
Solo lectura sobre el fichero de referencia (`--readonly` hace que fio rechace cualquier escritura), O_DIRECT, bloque de
1 MiB (una petición del MMC), sin hash y con la cola vista por el bloque de 1 y de 8 (CrystalDiskMark SEQ1M Q1T1 y Q8T1):
```
F=/run/media/$USER/SDCARD/.dma2-ref.bin
fio --name=seq1m-q1 --filename=$F --readonly --rw=read --bs=1M --direct=1 --ioengine=psync   --iodepth=1 --size=100M --time_based --runtime=10 --ramp_time=1
fio --name=seq1m-q8 --filename=$F --readonly --rw=read --bs=1M --direct=1 --ioengine=libaio --iodepth=8 --size=100M --time_based --runtime=10 --ramp_time=1
```
(`--time_based` relee el mismo fichero de 100 MiB durante 10 s; la tarjeta no tiene caché en el equipo, así que esto mide
la tarjeta y el camino de DMA.) Para ver qué hace el driver durante la medida, antes y después de cada `fio`
(las estadísticas son acumulativas): `cat /sys/module/alcor/parameters/stat_tm_{gap_n,gap_ns,reqs,req_ns}`; el hueco medio
entre peticiones es `gap_ns/gap_n`. Con Q8 se espera menos hueco (la siguiente petición ya está en cola) y con Q1
más; si Q1 ≈ Q8, el hueco es del driver o del núcleo MMC y no del método. La comparación con Windows debe hacerse con
CrystalDiskMark SEQ1M en el mismo equipo y tarjeta, que usa exactamente este patrón.

## 7. Estabilidad de `dma_mode=2`, N = 256, lecturas y escrituras (`dma2_estabilidad.sh`)

**Requisitos:** escaleras de lectura y de escritura completas (hecho: N = 2, 16 y 256 limpios); copia de seguridad de lo que importe de la
tarjeta; vigilante en otra terminal (`sudo ./dma2_vigilante.sh`). Configuración exacta de la prueba:
```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=2048 uhs=104 pio_stats=1 dma_timing=1 dma_mode=2 dma_mode2_writes=1 dma_seg_max_pages=256" ./probar.sh
```
(el script se niega a empezar con otra configuración, salvo `FORZAR=1`). Solo crea `.dma2-estab/` en la tarjeta (y el manifiesto
`logs/dma2-estab.manifest`, que no se sube); no toca nada más.

**Paso 1 — copia y 1 GB (sin sudo, ~5-10 min):**
```
./dma2_estabilidad.sh escribir
```
A) copia `~/Documents/sd` (206 MB, 56 ficheros) a la tarjeta, guardando el sha256 de cada original; los nombres no válidos para FAT/exFAT
fallan en `cp` y se anotan aparte (no son del driver). B) escribe 1 GiB aleatorio (`dd oflag=direct conv=fsync`, hash al vuelo, sin ocupar
disco local). C) desmonta y vuelve a montar con `udisksctl` (vacía la caché sin sudo; si no puede, lee con O_DIRECT), compara el sha256 de **todo**
y hace `diff -rq` del árbol. Criterios: `RESULTADO: escritura y verificacion CORRECTAS`, `fallos: 0`, ningún `AER/DPC/TLP/anomalia` en el
journal, vigilante en silencio, sin `ABORTADO-REQUIERE-APAGADO.txt`. Con un fallo de datos, **no borres nada y pásame la salida**.
Variables: `SRC=` otro origen, `GB_MIB=` otro tamaño de la parte B, `REMOUNT=0` para leer solo con O_DIRECT.

**Paso 2 — reinserción de la tarjeta (manual):**
1. `umount /run/media/$USER/SDCARD` (o `udisksctl unmount -b /dev/mmcblk0p1`); quitar la tarjeta; esperar 10 s; insertarla.
2. Comprobar el modo: `journalctl -k -b | grep -E 'alcor-fix: UHS|new .*card|dma_mode=2'` (debe volver a SDR104 a 1,8 V sin `anomalia`) y
   `grep . /sys/module/alcor/parameters/{dma_mode,dma_seg_max_pages,dma_mode2_writes}` (siguen igual: si el módulo cayó a modo 0 por una
   anomalía, `dma_mode` sigue en 2 pero el journal lo dice).
3. `./dma2_estabilidad.sh verificar`. Repetir el ciclo 3 veces.

**Paso 3 — suspender y reanudar (manual):**
1. **Para el vigilante antes** (`Ctrl-C` en su terminal): `setpci` cada segundo durante la suspensión puede dar falsos avisos; vuélvelo a arrancar al volver.
2. Con la tarjeta montada y sin escribir: `systemctl suspend`; reanudar con una tecla (≥ 10 s dormido).
3. `journalctl -k -b | tail -60`: sin AER/DPC/MalfTLP ni `alcor-fix: DMA` ni `anomalia`; el módulo debe haber vuelto a SDR104 (o dejar `alcor-fix: UHS` con la razón).
4. `./dma2_estabilidad.sh verificar`. Después escribir otra vez algo pequeño: `SIZE=104857600 ./dma2_escritura.sh`. Repetir 3 veces; una de ellas, suspender **justo después** de `escribir`.

**Paso 4 — limpiar:** `./dma2_estabilidad.sh limpiar` (verifica una última vez y solo entonces borra `.dma2-estab/`).
Si todo es correcto, ya se puede considerar la 0.5 (`docs/propuesta-0.5.md`).

## 8. Peticiones de 2 y 4 MiB (rama `v0.6-exp`, solo con `dma_mode=2`)

Objetivo: menos CMD12 por MB en escritura (NOTAS §10.12). **La 0.5 instalada no se toca**: `probar.sh` descarga el `alcor` de DKMS y carga `src/alcor.ko`
(compilado de esta rama con `make` en `src/`; reinicia después, o `rmmod`/`modprobe`, para volver a la 0.5). Vigilante en otra terminal (`sudo ./dma2_vigilante.sh`),
copia de la tarjeta hecha y, para lectura, el fichero de referencia de §2 (`./dma2_lectura.sh crear` con `dma_mode=0`) ya en la tarjeta.

**Parte A — lectura primero (sha256), nunca escritura hasta que esta salga limpia.** Carga con (sustituye `MB` y `N` según el escalón):
```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=MB uhs=104 pio_stats=1 dma_timing=1 dma_mode=2 dma_seg_max_pages=N" ./probar.sh
./dma2_lectura.sh leer
```
| Escalón | `MB` | `N` | Esperado en el informe |
|---|---|---|---|
| A1 | 4096 (2 MiB) | 256 | `bytes por peticion` = 2097152, 2 tramos por petición |
| A2 | 4096 | 512 | 2097152 B por petición, **1 tramo** de 512 páginas |
| A3 | 8192 (4 MiB) | 256 | 4194304 B por petición, 4 tramos |
| A4 | 8192 | 1024 | 4194304 B por petición, **1 tramo** de 1024 páginas (0x05 = 1024; 0x6c = 0x400000) |

Criterios de cada escalón: `sha256 OK` en las dos pasadas; `fallbacks a PIO 0`, `puntero!=esperado 0`, `contador!=escrito 0`, `EIO 0`; nada de `alcor-fix: dma_mode=2: anomalia`
en el journal; segmentos DMA mapeados ≈ 1 por petición (fusiona); vigilante en silencio. **Si en A1 (primera vez que 0x6c supera 1 MiB) salen `-EIO` o «segmentos DMA sin armar»,
0x6c no admite 2 MiB: no continuar, pasarme la salida** (el driver ya habrá vuelto solo a modo 0). Velocidad de lectura de cada escalón con `fio` (tamaño de bloque = tamaño de petición):
```
F=/run/media/$USER/SDCARD/.dma2-ref.bin
fio --name=r --filename=$F --readonly --rw=read --bs=4M --direct=1 --ioengine=psync --size=100M --time_based --runtime=10 --ramp_time=1
```

**Parte B — escritura, solo si A1-A4 salieron limpios.** Carga con `dma_mode2_writes=1` (y `use_dma=1`) y el mejor par de la parte A (propuesto: B1 = 4096/512, B2 = 8192/1024):
```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=MB uhs=104 pio_stats=1 dma_timing=1 dma_mode=2 dma_mode2_writes=1 dma_seg_max_pages=N" ./probar.sh
REMOUNT=1 ./dma2_escritura.sh                 # verificada: relee tras desmontar y montar; muestra bytes por petición y CMD12 por MB
```
Después, `fio` de escritura **sobre un fichero propio que no existe** (se crea y se borra; no toca nada más; `--end_fsync` fuerza el vaciado):
```
W=/run/media/$USER/SDCARD/.dma2-fio-write.bin; [ -e "$W" ] && echo "YA EXISTE $W: no sigas" || \
  fio --name=w --filename=$W --rw=write --bs=4M --direct=1 --ioengine=psync --size=200M --end_fsync=1 --create_on_open=1 --unlink=1
```
(`--unlink=1` borra el fichero al terminar.) Criterios: igual que en la escalera de escritura de §5 más `CMD12 por MB` ≈ 0,5 (2 MiB) y ≈ 0,25 (4 MiB) frente a ≈ 1 con 1 MiB, y la
velocidad comparada con la de la 0.5 (fio escritura Q1: 62,8 MB/s; `dma2_escritura.sh`: 59,1). **Hipótesis a contrastar:** si la espera de busy por CMD12 sigue en ≈ 3,3 ms,
con 4 MiB desaparecen unos 250 ms de cada 100 MB y la escritura sube a ≈ 68-70 MB/s; si la espera crece con el tamaño de la petición (la tarjeta programa más datos antes de
soltar el bus), la mejora será menor o nula. Watchdog de escritura: ahora 3 s + 4 ms por página del tramo; un `timeout` en B2 y no en B1 apunta a ese límite.
Si algo falla: vigilante duro = apagado completo; blando = el driver ya está en modo 0 (ver §3).


## 9. Escalera `dma_bounce` (rama `v0.7-exp`, sin IOMMU de traducción)

Qué se prueba: que el DMA funciona **con un bufer intermedio** (NOTAS §11): el chip solo ve un bufer contiguo propio por debajo de 4 GiB; las peticiones se copian a/desde él. Orden: primero **con la IOMMU puesta** (red de seguridad activa, A), después sin traducción (B, C). Mismos criterios que en §5-§8 más lo que se indica. El módulo se carga siempre con `probar.sh` (carga `src/`, versión `alcor-fix-0.7-exp`); la `.conf` de DKMS 0.6 no sabe nada de `dma_bounce` y no se toca. Si el DKMS 0.6 cargó `alcor` al arrancar, `probar.sh` lo descarga y carga el de `src/`.

Antes de empezar, `make -C src` debe haber compilado sin avisos y el vigilante (`sudo ./dma2_vigilante.sh`) estar en otra terminal. **Criterio de parada común**: un solo `sha256` distinto, `EIO`, `contador!=escrito`, `puntero!=esperado`, `fallbacks a PIO` ≠ 0 o una alerta del vigilante/`dma2_comun.sh` → parar y pasar la salida. Sin IOMMU, un `BUG:`/`Oops`/`Bad page state`/`general protection` en el journal = **apagado completo y no seguir**.

En la salida debe aparecer la línea `bounce: N peticiones por el bufer, X MiB copiados en Y ms (Z ms por MiB; W % de la pared)` y `peticiones no elegibles -> PIO` pequeño (solo las de 1 bloque / CMD17 del arranque). En el journal: `alcor-fix: bufer intermedio de 4096 KiB (dma 0x..., por debajo de 4 GiB)`.

### A. IOMMU activa y `dma_bounce=1` (como el arranque normal; solo cambia el camino de datos)
```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=8192 uhs=104 pio_stats=1 dma_timing=1 dma_mode=2 dma_seg_max_pages=1024 dma_mode2_writes=1 dma_bounce=1" ./probar.sh
./dma2_lectura.sh leer                   # sha256 contra la referencia (creada con dma_mode=0 en la 0.6)
REMOUNT=1 ./dma2_escritura.sh            # escritura verificada tras desmontar y montar
```
A1: lectura (dos pasadas, sha256). A2: escritura con REMOUNT. A3: `fio`, igual que en §8 (bs=4M, lectura Q1/Q8 y escritura Q1). Comparar con la 0.6 (lectura ≈ 88-93 MB/s, escritura ≈ 72-75 MB/s): la diferencia es el coste de la copia (esperado ≈ 2-3 %; si es mayor, mirar `ms por MiB`). Variante A0 más prudente, si se quiere: `dma_mode=0 max_blk_count=240 dma_bounce=1`.

### B. Un arranque con `iommu=pt` y `dma_bounce=2` (**en Arch esto deja el IOMMU apagado del todo, igual que la fase C**)
**Resultado real (2026-12-20):** en este equipo (Arch/EndeavourOS, kernel 7.3.9) `iommu=pt` **sin** `intel_iommu=on` no deja un dominio *identity*: el IOMMU de Intel no se activa, no hay grupo IOMMU para `0000:02:00.0` y `iommu_group` no existe. Es, por tanto, el caso «sin IOMMU» de verdad (lo que aquí se llamó fase C), y **no hace falta `intel_iommu=off`**. `iommu=pt` solo sirve de modo identity si `intel_iommu=on` sigue puesto.
No se toca `/etc/default/grub`: se edita **solo esta vez** la línea del menú.
1. Reiniciar; en el menú de GRUB, con la entrada de Linux seleccionada, pulsar **`e`**.
2. Bajar a la línea que empieza por `linux` (o `linuxefi`) y, al final de esa línea, **quitar `intel_iommu=on`** y añadir **`iommu=pt`** (si hay `iommu=` o `intel_iommu=` más, dejar solo `iommu=pt`).
3. **Ctrl-X** (o F10) para arrancar. El siguiente reinicio vuelve a la configuración normal.
4. Comprobar: `cat /proc/cmdline` sin `intel_iommu=on`; `ls /sys/bus/pci/devices/0000:02:00.0/iommu_group` falla (sin grupo; con `intel_iommu=on` e `iommu=pt` daría tipo `identity`).
5. Con DKMS 0.6 instalado el módulo se cargará solo en `use_dma=0`-forzado (PIO, esperado: sin IOMMU de traducción). Descargar y cargar el de `src/`:
```
sudo PARAMS_ALCOR="use_dma=1 max_blk_count=8192 uhs=104 pio_stats=1 dma_timing=1 dma_mode=2 dma_seg_max_pages=1024 dma_mode2_writes=1 dma_bounce=2" ./probar.sh
```
`probar.sh` aborta si el bufer no se reservó (sin él, en PIO, la prueba no valdría). Después igual que A: `./dma2_lectura.sh leer`, `REMOUNT=1 ./dma2_escritura.sh`, `fio`, y la estabilidad (`dma2_estabilidad.sh`). Una prueba negativa útil (opcional, solo de lectura): cargar con `dma_bounce=0` en este mismo arranque debe dejar `use_dma=0` y `stat_dma_reqs=0` (el DMA directo sigue prohibido sin IOMMU).

### C. (Opcional) `intel_iommu=off`
Igual que B pero añadiendo `intel_iommu=off`. En este equipo B ya es «sin IOMMU», así que C es redundante; se deja por si otro equipo/kernel sí activa un dominio *identity* con `iommu=pt` solo.

Si algo falla: vigilante duro = apagado completo; blando = el driver ya ha vuelto a `dma_mode` 0 (§3). Para volver a la configuración habitual basta reiniciar sin editar el menú.

### D. Quitar `intel_iommu=on` de forma permanente (EndeavourOS con GRUB)
Solo después de A-C limpias y con la 0.7 instalada (DKMS; sus valores por defecto ya usan el bufer sin IOMMU).
```
sudo cp -a /etc/default/grub /etc/default/grub.bak-iommu            # copia de seguridad
sudo sed -i "/^GRUB_CMDLINE_LINUX_DEFAULT=/s/ intel_iommu=on//" /etc/default/grub
grep CMDLINE /etc/default/grub                                     # ya sin intel_iommu=on (iommu=pt no hace falta; si lo quieres, no molesta)
sudo grub-mkconfig -o /boot/grub/grub.cfg
sudo reboot
```
Comprobar tras reiniciar: `cat /proc/cmdline` sin `intel_iommu=on`; `ls /sys/bus/pci/devices/0000:02:00.0/iommu_group` falla (sin IOMMU); `journalctl -k -b | grep 'alcor-fix: bufer intermedio'` (4096 KiB); `grep . /sys/module/alcor/parameters/{use_dma,dma_mode,dma_bounce}` = `1 2 2`; `dkms status`. Volver atrás: `sudo cp -a /etc/default/grub.bak-iommu /etc/default/grub && sudo grub-mkconfig -o /boot/grub/grub.cfg && sudo reboot` (la 0.7 sigue funcionando con IOMMU: va directo, sin copias).
