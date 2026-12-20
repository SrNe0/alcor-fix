# alcor-fix: Linux fix for the Alcor Micro AU6625 SD card reader (PCI 1aea:6625)

**English summary** (the full documentation is in Spanish below).

## What this is

Modified versions of the `alcor_pci` and `alcor` kernel modules that make the Alcor Micro **AU6625** card
reader work well on Linux: reliable detection and initialization, **DMA** transfers, requests of up to 1 MiB,
and **UHS-I (SDR50 / SDR104)** with 1.8 V signalling and tuning. Internal version `alcor-fix-0.6`, DKMS package
`alcor-au6625` 0.6. Developed and tested on Linux 7.3.9 (EndeavourOS) with an AU6625 (CHIP 0x25, REV 0xb8) in an
HP Pavilion Gaming Laptop 15-cx0xxx and one Samsung EVO Select U3 (239 GB SDXC) card.

| Stage | Bus mode | Read | Write |
|---|---|---|---|
| alcor-fix, PIO (`use_dma=0`) * | High Speed, 50 MHz, 3.3 V | 1.35 MB/s | 3.76 MB/s |
| alcor-fix 0.3 (`use_dma=1 max_blk_count=2048`) | High Speed, 50 MHz, 3.3 V | 21.2 MB/s | 17.0 MB/s |
| + `uhs=50` | SDR50, 100 MHz, 1.8 V | 39 MB/s | 32 MB/s |
| + `uhs=104` (alcor-fix 0.4, `dma_mode=0`, one 4 KiB page per interrupt) | **SDR104, 208 MHz, 1.8 V** | **70.5 MB/s** (`fio`; 60-61.5 with `bench.sh`, which includes the hash) | **~45 MB/s** |
| alcor-fix 0.5 (`dma_mode=2`, 256 pages per interrupt, 1 MiB requests) ** | SDR104, 208 MHz, 1.8 V | 86.8 MB/s | 62.8 MB/s |
| **alcor-fix 0.6** (`dma_mode=2`, 1024 pages per interrupt, **4 MiB requests**) ** | SDR104, 208 MHz, 1.8 V | **93.0 MB/s** | **74.8-75.5 MB/s** |
| Windows (official driver, same card and laptop) *** | SDR104 | 83 MB/s | 74 MB/s |

\* Measured with a Kingston microSDHC class 4 card; the in-tree driver does not work on this machine (AER/DPC when the card is enumerated).

\*\* `fio`, O_DIRECT, 100 MB, queue depth 1: 0.4 and 0.5 with 1 MiB blocks (0.5 with queue depth 8: 88.6 / 62.3 MB/s); **0.6 with 4 MiB blocks** (`bs=4M`: writes 74.8 queue depth 1 / 75.5 queue depth 8, reads 93.0 queue depth 8; `dd` reads and a verified `dma2_escritura.sh` write give 87.9-89.5 / 72.5 MB/s), sha256 verified, no kernel errors. `dma_mode=2` makes the chip transfer up to 1 MiB (0.5) or 4 MiB (0.6) per interrupt instead of one 4 KiB page; 4 MiB requests need 4x fewer stop commands (CMD12: 27 x 3.0 ms instead of 102 x 3.3 ms per 100 MB) (details: `docs/escalera-dma-mode2.md`, `NOTAS.md` §10). Method: `fio` is the reference; the older `bench.sh` figures use `dd | sha256sum`, which does not overlap reading and hashing (~0.2 s of hash per 100 MiB on this CPU) and therefore understate reads. Reads are now at the bus/card limit; writes are limited by the card and by the stop command after each request (~2.9 ms per MiB), not by DMA.

\*\*\* The Windows figures come from **a single CrystalDiskMark capture** (test profile and queue depth not recorded), not from a repeated measurement: treat them as an orientation, not as a benchmark.

**Fair comparison with Windows:** CrystalDiskMark uses 1 MiB blocks, which reach this driver as 1 MiB requests; with `fio` `bs=1M` and O_DIRECT the 0.6 write speed will be lower than the `bs=4M` figure above (about the 0.5 value, since the request size is what changed). The 74.8 / 75.5 MB/s are therefore **not** a like-for-like comparison with the 74 MB/s of Windows; the 0.6 mainly helps large sequential copies (file managers, `cp`, `dd`).

**Module defaults stay conservative** (no options = PIO, High Speed 3.3 V, `dma_mode=0`); the speed comes from the options in `dkms/modprobe-alcor-fix.conf`. If the driver sees an anomaly in a multi-page transfer it falls back to `dma_mode=0` by itself until the module is reloaded.

100 MB with `bench.sh`, sha256 verified, no kernel errors; a 206 MB copy was verified with `diff`; card
re-insertion and suspend/resume work (the card stays in SDR104 at 1.8 V).

## Install (DKMS)

```
sudo dkms remove alcor-au6625/0.5 --all        # only if an older version (0.4 or 0.5) is installed: use its version number
sudo dkms add ~/alcor-fix/dkms/alcor-au6625-0.6
sudo dkms build alcor-au6625/0.6
sudo dkms install alcor-au6625/0.6
sudo install -m 644 ~/alcor-fix/dkms/modprobe-alcor-fix.conf /etc/modprobe.d/alcor-fix.conf
# regenerate the initramfs (dracut on the test system; use your distribution's tool), then reboot
```
The 0.6 `.conf` sets `options alcor use_dma=1 max_blk_count=8192 uhs=104 dma_mode=2 dma_seg_max_pages=1024 dma_mode2_writes=1`.
The default of the module itself (no options) is PIO, High Speed, 3.3 V.

**Going back** (edit `/etc/modprobe.d/alcor-fix.conf`, regenerate the initramfs, reload the module or reboot):
- 0.5 behaviour (1 MiB requests): `max_blk_count=2048 dma_seg_max_pages=256` (or install `dkms/modprobe-alcor-fix-0.5.conf`);
- writes as in 0.4, fast reads: remove `dma_mode2_writes=1`;
- exactly 0.4 behaviour: remove `dma_mode=2 dma_seg_max_pages=… dma_mode2_writes=1` (or install `dkms/modprobe-alcor-fix-0.4.conf`);
- a card that misbehaves with UHS: `uhs=0`; plain PIO: `use_dma=0`;
- the previous package: `sudo dkms remove alcor-au6625/0.6 --all` and install `alcor-au6625-0.5` (or `-0.4`) as above.

## Warning: experimental

This is **out-of-tree, experimental** code, tested with a single reader model/revision and one card. Use it at
your own risk and keep backups of the card contents.
- **DMA needs a translating IOMMU** (`intel_iommu=on` on Intel). Without it the module falls back to PIO by itself.
- UHS-I is opt-in (`uhs=50` / `uhs=104`); if tuning or I/O fails the module falls back to SDR50, then to High
  Speed at 3.3 V.

## Other HP laptops: please test and report

The AU6625 (PCI `1aea:6625`) reportedly appears on about two dozen HP boards (PCI subsystem vendor `103c`), for example
the Pavilion Gaming 15-cx, Pavilion 15-dk and ENVY 13-ad families. This code has only been tested on **one** laptop (Pavilion Gaming 15-cx0xxx) with one
reader revision and one card, so reports from other machines are very welcome, working or not. If you have one:
1. `lspci -nn -d 1aea:` and `sudo lspci -nnvv -d 1aea:6625` (subsystem IDs, link state), `cat /sys/class/dmi/id/product_name`, `uname -r`, the card model.
2. Try first with the **safe defaults** (install as in "Install" but without the `.conf`: PIO, no UHS), then add options one step at a time (`use_dma=1`, then `uhs=50`/`104`, last `dma_mode=2`). DMA needs a translating IOMMU.
3. Open an issue with the output of `journalctl -k -b | grep -Ei 'alcor|mmc0|aer'`, what worked, what did not, and speeds (`fio` or `./bench.sh`). Do not post private data from the card.

## Upstream

The first upstream patch (fixing the order of `remove`, which made `rmmod` take 41 s with a card inserted) was
sent to the linux-mmc list: https://lore.kernel.org/all/20261220031231.7594-1-diegosistemas29@gmail.com/
Further candidate patches are listed in `UPSTREAM.md`.

## Method

The chip behaviour was obtained by **reverse engineering the behaviour** of the vendor's Windows driver (static
analysis of the binary, plus register dumps read with RW-Everything) and from the Linux source. **No vendor code
is included**: `NOTAS.md` describes registers and sequences in my own words (vendor configuration names are
replaced by neutral descriptions) and the Linux changes were written from those descriptions. The analysis
files themselves (decompiler output, binaries, INF) are not part of this repository.

## License

GPL-2.0 (see `LICENSE`). The modules derive from the kernel's Alcor drivers (SPDX `GPL-2.0+`, Copyright (C) 2018
Oleksij Rempel); the original headers are kept.

---

## Español

# alcor-fix: lector SD Alcor AU6625 (PCI 1aea:6625) en Linux

Versión de los módulos `alcor_pci` y `alcor` con soporte del AU6625, hecha a partir de `NOTAS.md`
(comportamiento del hardware) y del código de Linux 7.3.9. Versión interna **`alcor-fix-0.6`**, paquete
DKMS **`alcor-au6625` 0.6**. Detalle de cada cambio y su sección de NOTAS en `CAMBIOS.md`.

| Modo | Lectura | Escritura |
|---|---|---|
| PIO (`use_dma=0`, el defecto del módulo) | 1,35 MB/s | 3,76 MB/s |
| DMA (`use_dma=1`), peticiones de 240 bloques | 16,3 MB/s | 4,25 MB/s |

Cifras medidas con una **Kingston microSDHC clase 4** (la tarjeta de pruebas inicial). El driver del árbol no funciona en este equipo (AER/DPC al enumerar la tarjeta), así que no hay comparación con él.

Con una **Samsung EVO Select U3 de 239 GB** (SDXC, High Speed a 50 MHz), `use_dma=1`, 100 MB con `bench.sh`
(sha256 correcto, 0 fallbacks, 0 EIO):

| `max_blk_count` | Lectura | Escritura | Peticiones de 100 MB |
|---|---|---|---|
| 240 (defecto del módulo) | 20,7 MB/s | 11,0 MB/s | 875 (117 KiB) |
| **2048** (el de `modprobe-alcor-fix.conf`) | **21,2 MB/s** | **17,0 MB/s** | 100 (1 MiB) |

La lectura ya está en el techo práctico de High Speed (~25 MB/s teóricos); la escritura mejoraba por tener
menos peticiones (cada una cuesta un CMD12 y la espera de ocupado de la tarjeta). Además se copiaron 206 MB de
archivos variados a la tarjeta con `max_blk_count=2048` y, tras `drop_caches`, `diff -r` los dio idénticos.

### UHS-I (SDR50 / SDR104)

Con `uhs=104` (en `modprobe-alcor-fix.conf`) la tarjeta se negocia a **1,8 V**: SDR104 a 208 MHz con tuning de 16 fases.
Medido con la misma Samsung EVO Select U3 (100 MB con `bench.sh`, sha256 correcto, 0 errores; copia de 206 MB + `diff`
idéntica; reinserción y suspend/resume correctos):

| `uhs` | Modo | Lectura | Escritura |
|---|---|---|---|
| 0 (defecto del módulo) | High Speed, 50 MHz, 3,3 V | 21,2 MB/s | 17,0 MB/s |
| 50 | SDR50, 100 MHz, 1,8 V | 39 MB/s | 32 MB/s |
| **104** | **SDR104, 208 MHz, 1,8 V** | **60-61,5 MB/s** | **46 MB/s** |

(Windows con la misma tarjeta: 83 / 74 MB/s, CrystalDiskMark.) Si el tuning de SDR104 no halla fase buena, el módulo reintenta en SDR50; si
tampoco, o si hay un error de E/S, vuelve a High Speed a 3,3 V (o limita el reloj a 50 MHz) y lo anota en el journal
(`alcor-fix: UHS …`). El modo final: `journalctl -k -b | grep -E 'new .*card|alcor-fix: UHS'` y
`sudo cat /sys/kernel/debug/mmc0/ios`.

#### `dma_mode=2` (0.5 y 0.6: lo activa el `.conf`; el defecto del módulo sigue en `dma_mode=0`)

Con `dma_mode=2` el chip mueve **tramos de hasta `dma_seg_max_pages` páginas (0.5: 256 = 1 MiB; 0.6: 1024 = 4 MiB) por cada interrupción** y, en la 0.6, peticiones de hasta 4 MiB (`max_blk_count=8192`): cuatro veces menos CMD12 (27 × 3,0 ms en vez de 102 × 3,3 ms por 100 MB), en lugar de una página de 4 KiB por interrupción. Medido con **`fio`** (O_DIRECT, bloques de 1 MiB, cola 1, SDR104, la misma Samsung EVO Select U3, 100 MB, sha256 correcto, 0 errores, journal limpio):

| | Lectura | Escritura |
|---|---|---|
| 0.4, `uhs=104`, `dma_mode=0` (una página por interrupción) | 70,5 MB/s | ~45 MB/s |
| 0.5, `dma_mode=2`, 256 páginas por tramo, peticiones de 1 MiB (`fio` bs=1M) | 86,8 MB/s | 62,8 MB/s |
| **0.6, `dma_mode=2`, 1024 páginas por tramo, peticiones de 4 MiB** (`fio` bs=4M, cola 1; lectura con cola 8) | **93,0 MB/s** | **74,8 MB/s** (cola 8: 75,5) |
| Windows (misma tarjeta y portátil) | 83 MB/s | 74 MB/s |

(0.5 con cola 8: 88,6 / 62,3 MB/s; 0.6 con `dd` a `/dev/null` 87,9-89,5 MB/s y escritura verificada con REMOUNT 72,5 MB/s. Cifras de `bench.sh` con `dma_mode=0`: 60-61,5 / 46 MB/s, pero incluyen el hash.) **La cifra de Windows sale de una sola captura de CrystalDiskMark** (no se anotó el perfil de la prueba ni la profundidad de cola): es una referencia orientativa, no una medida repetida. **Comparación justa con Windows:** CrystalDiskMark usa bloques de 1 MiB, que llegan al driver como peticiones de 1 MiB; con `fio` `bs=1M` y O_DIRECT la escritura de la 0.6 saldrá **menor** que la cifra de `bs=4M` (≈ la de la 0.5, porque lo que cambió es el tamaño de la petición). Los 74,8-75,5 MB/s no son por tanto una comparación directa con los 74 de Windows; la 0.6 mejora sobre todo las copias secuenciales grandes (gestor de ficheros, `cp`, `dd`).

**Sobre el método.** `fio` es la referencia. `bench.sh` lee con `dd | sha256sum`, que **no solapa la lectura y el hash**: `dd` no pide el bloque siguiente hasta que el hash ha consumido el anterior. En este procesador (sin extensiones SHA) el hash de 100 MiB cuesta ≈ 0,2 s, así que sus cifras de lectura subestiman la velocidad real. La lectura ya está en el límite del bus y de la tarjeta; la escritura, limitada por la tarjeta y por el CMD12 de cada petición (≈ 2,9 ms por MiB), no por el DMA (plan de mejora: `docs/plan-cmd23-peticiones.md`).

**Los valores por defecto del módulo siguen siendo los seguros** (sin opciones: PIO, `dma_mode=0`, `uhs=0`); el `.conf` de la 0.6 activa `use_dma=1 max_blk_count=8192 uhs=104 dma_mode=2 dma_seg_max_pages=1024 dma_mode2_writes=1`. Si el driver detecta una anomalía en un tramo de varias páginas vuelve solo al modo 0 hasta recargar el módulo. Para volver atrás, ver «Volver a PIO» más abajo.

**Si una tarjeta da problemas con UHS** (errores de E/S, no la detecta, cuelgues): desactívalo con `uhs=0` (vuelve a
High Speed a 3,3 V, ~21/17 MB/s) sin perder el DMA:

```
sudo sed -i '/^options alcor/{s/ uhs=[0-9]*//;s/$/ uhs=0/}' /etc/modprobe.d/alcor-fix.conf   # o edita a mano: options alcor use_dma=1 max_blk_count=2048 uhs=0
sudo dracut-rebuild                                                          # obligatorio
sudo rmmod alcor alcor_pci && sudo modprobe alcor                            # con la tarjeta desmontada, o reinicia
```
Parámetros de diagnóstico (todos con valor por defecto que no hace nada): `uhs_diag=1` (traza y volcados del cambio de
tensión), `uhs_tries` (fallos del cambio a 1,8 V antes de rendirse, def. 3), `uhs_check_ms`, `uhs_win` (bits 0, 1 y 6).
Detalle y análisis en `NOTAS.md` §8 y `CAMBIOS.md`.

### `max_blk_count`
Bloques de 512 B máximos por petición (parámetro del módulo `alcor`, solo al cargar). **Por defecto en el código:
240** (conservador, el valor del driver original del fabricante; no es un límite medido del chip). El archivo
`modprobe-alcor-fix.conf` de la 0.6 lo sube a **8192** (4 MiB; con `dma_mode=2`, que es la única forma de pasar de 2048 = 1 MiB). El registro de longitud (MMIO 0x6c) se ha probado hasta 4 MiB; más no. Si el chip terminase una transferencia
antes de lo programado, el módulo lo detecta (`-EIO`, contador `stat_dma_eio`). Para volver a 240: quitar
`max_blk_count=2048` del archivo de `modprobe.d` y recargar el módulo (ver «Volver a PIO»).

## Requisito: IOMMU de traducción

El DMA solo se activa si el lector está en un dominio IOMMU que traduce direcciones. Sin él, un DMA con una
dirección equivocada podría escribir en RAM, así que el módulo **fuerza `use_dma=0` al cargar** y lo anota en
el journal (se puede saltar con `dma_sin_iommu=1`, bajo tu responsabilidad). En este equipo hace falta
`intel_iommu=on` en la línea del kernel (en AMD suele venir activa por defecto).

Comprobar:
```
cat /proc/cmdline | tr ' ' '\n' | grep -i iommu        # debe salir intel_iommu=on
ls /sys/class/iommu                                   # dmar0 dmar1 ...
cat /sys/bus/pci/devices/0000:02:00.0/iommu_group/type   # DMA o DMA-FQ (si sale identity o no existe, no hay DMA)
```
Si falta, añade `intel_iommu=on` a `GRUB_CMDLINE_LINUX_DEFAULT` en `/etc/default/grub`, ejecuta
`sudo grub-mkconfig -o /boot/grub/grub.cfg` y reinicia.

## Instalar (DKMS; lo ejecutas tú, con sudo)

Requiere `dkms` y `linux-headers` del kernel en uso. Los módulos de DKMS van a `updates/dkms` y tienen
prioridad sobre los del kernel (que no se tocan). Se recompilan solos con cada kernel nuevo.

```
sudo dkms remove alcor-au6625/0.5 --all          # solo si tenias la 0.5 (o la 0.4) instalada: pon su numero
sudo dkms add ~/alcor-fix/dkms/alcor-au6625-0.6
sudo dkms build alcor-au6625/0.6
sudo dkms install alcor-au6625/0.6
sudo install -m 644 ~/alcor-fix/dkms/modprobe-alcor-fix.conf /etc/modprobe.d/alcor-fix.conf
sudo dracut-rebuild                              # OBLIGATORIO (ver abajo)
sudo lsinitrd /boot/initramfs-linux.img | grep alcor
```
Aplicar sin reiniciar (con la tarjeta desmontada: `umount` y ningún `mmcblk*` montado):
```
sudo rmmod alcor alcor_pci
sudo modprobe alcor
```
**Regenerar el initramfs es obligatorio** (`sudo dracut-rebuild`) después de `dkms install` y cada vez que cambies
`/etc/modprobe.d/alcor-fix.conf`. Este sistema (dracut) mete en el initramfs los módulos `alcor*.ko` de
`updates/dkms` y el `modprobe.d`, y el arranque carga **esos**: si no se regenera, tras el reinicio sigue cargando la
versión y las opciones antiguas (comprobado: tras instalar la 0.3 arrancó la 0.2 hasta ejecutar `dracut-rebuild`).
Para verlo (necesita sudo; sin él `lsinitrd` da «Permission denied» sobre `/boot/initramfs-linux.img` y no muestra nada):
```
sudo lsinitrd /boot/initramfs-linux.img | grep alcor    # debe salir updates/dkms/alcor*.ko.zst y etc/modprobe.d/alcor-fix.conf
```

## Verificar

```
sudo lsinitrd /boot/initramfs-linux.img | grep alcor    # updates/dkms/alcor*.ko.zst y etc/modprobe.d/alcor-fix.conf (sin sudo no muestra nada)
dkms status                                          # alcor-au6625/0.6 ... installed
modinfo -n alcor alcor_pci                           # .../updates/dkms/...
cat /sys/module/alcor/version                        # alcor-fix-0.6
cat /sys/module/alcor/parameters/use_dma             # 1 (si sale 0, mira el journal: ¿sin IOMMU?)
grep . /sys/module/alcor/parameters/{max_blk_count,dma_mode,dma_seg_max_pages,dma_mode2_writes}   # 8192, 2, 1024, Y (con el .conf de la 0.6)
journalctl -k -b | grep -E 'alcor|mmc0'              # 2-3 lineas: CHIP/REV, "IOMMU en traduccion", "new ... card"
```
Prueba de velocidad e integridad (sin sudo, tarjeta montada, escribe y borra un archivo temporal en ella):
`./bench.sh`. Cada fase muestra los contadores DMA; deben salir `fallbacks 0`, `puntero!=esperado 0`,
`contador!=1 0`, `EIO 0` y sha256 correcto. Los contadores globales también están en
`/sys/module/alcor/parameters/stat_dma_*`.

## Volver atrás (sin desinstalar)

Con `/etc/modprobe.d/alcor-fix.conf` editado (y siempre `sudo dracut-rebuild` + recargar el módulo o reiniciar):
- comportamiento de la 0.5 (peticiones de 1 MiB): `max_blk_count=2048 dma_seg_max_pages=256` (o instalar `dkms/modprobe-alcor-fix-0.5.conf`);
- escrituras como en la 0.4 y lecturas rápidas: quitar `dma_mode2_writes=1`;
- comportamiento exacto de la 0.4: quitar `dma_mode=2 dma_seg_max_pages=… dma_mode2_writes=1` (o `sudo install -m 644 ~/alcor-fix/dkms/modprobe-alcor-fix-0.4.conf /etc/modprobe.d/alcor-fix.conf`);
- paquete anterior: `sudo dkms remove alcor-au6625/0.6 --all` y instalar `alcor-au6625-0.5` (o `-0.4`) como arriba.

## Volver a PIO (sin desinstalar)

```
sudo sed -i 's/use_dma=1/use_dma=0/' /etc/modprobe.d/alcor-fix.conf     # o: sudo rm /etc/modprobe.d/alcor-fix.conf
# solo volver a peticiones de 240 bloques (sin tocar el DMA): quitar "max_blk_count=2048" del mismo archivo
sudo dracut-rebuild                                                    # obligatorio: el initramfs lleva copia del modprobe.d
sudo rmmod alcor alcor_pci && sudo modprobe alcor                      # con la tarjeta desmontada
cat /sys/module/alcor/parameters/use_dma                               # 0
```
Con `use_dma=2` se hace DMA solo en lecturas (escrituras por PIO).

## Desinstalar

```
sudo dkms remove alcor-au6625/0.6 --all
sudo rm -f /etc/modprobe.d/alcor-fix.conf
sudo dracut-rebuild                                  # obligatorio: si no, el initramfs sigue llevando los módulos y el conf
sudo rmmod alcor alcor_pci; sudo modprobe alcor      # vuelven los del kernel
modinfo -n alcor                                     # .../kernel/drivers/mmc/host/alcor.ko.zst
```
Más detalle (prioridad de módulos, arranque con un módulo malo con `module_blacklist=alcor,alcor_pci`):
`dkms/README.md`.

## Ajustes de uso diario

Los valores por defecto ya son los de uso diario: `trace=0`, `pio_stats=0`, sin `dev_info` por petición (los
mensajes por petición son `dev_dbg` o solo del modo de diagnóstico armado), `pwr_off_ms=100`,
`pwr_settle_ms=50`, `detect_delay_ms=200`. Al arrancar con DMA salen solo `alcor-fix: CHIP=… REV=… variante …`,
`alcor-fix: IOMMU en traduccion … DMA permitido` y los de `mmc0` del núcleo. Parámetros de diagnóstico
(`dma_arm*`, `dma_solo_armado`, `dma_ptr_strict`, `dma_max_pages`) y, con el valor por defecto 240, `max_blk_count` y los scripts `probar.sh`, `bench.sh`,
`dma_prueba.sh`, `dma_prueba_escritura.sh` (esta última **escribe en la tarjeta**) solo hacen falta para depurar.

## Otros portátiles HP: ¿puedes probarlo?

El AU6625 (PCI `1aea:6625`) aparece, según se cree, en unas dos docenas de placas de HP (subsistema PCI con fabricante `103c`), por ejemplo las familias Pavilion Gaming 15-cx, Pavilion 15-dk y ENVY 13-ad. Este código solo se ha probado en **un** portátil (Pavilion Gaming 15-cx0xxx), con una revisión del lector y una tarjeta, así que cualquier reporte de otros equipos es bienvenido, funcione o no. Si tienes uno:
1. `lspci -nn -d 1aea:` y `sudo lspci -nnvv -d 1aea:6625` (subsistema y estado del enlace), `cat /sys/class/dmi/id/product_name`, `uname -r` y el modelo de la tarjeta.
2. Prueba primero con los **valores por defecto seguros** (instala como arriba pero sin el `.conf`: PIO, sin UHS) y ve añadiendo opciones de una en una (`use_dma=1`, luego `uhs=50`/`104`, y por último `dma_mode=2`). El DMA exige IOMMU de traducción.
3. Abre un issue con la salida de `journalctl -k -b | grep -Ei 'alcor|mmc0|aer'`, qué funcionó y qué no, y las velocidades (`fio` o `./bench.sh`). No publiques datos privados de la tarjeta.

## Contenido

`src/` fuentes (`make`); `dkms/` paquete DKMS; `NOTAS.md` hardware; `CAMBIOS.md` historial de cambios;
`UPSTREAM.md` cambios candidatos a parches para el kernel; (las fuentes originales de Linux 7.3.9 de referencia no se incluyen: están en kernel.org).
