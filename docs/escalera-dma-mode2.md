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

## 4. Al terminar

Con la escalera completa y limpia: repetir el escalón con N=256 **dos veces más** (tres lecturas de 100 MiB en total
sin errores) y, después, probar `dma_mode2_writes=1` en una escalera aparte (con copia y restauración, como
`dma_prueba_escritura.sh`). No cambiar los valores por defecto del paquete DKMS hasta tener las tres tandas limpias.
