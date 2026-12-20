# alcor-fix: Linux fix for the Alcor Micro AU6625 SD card reader (PCI 1aea:6625)

**What it is:** modified `alcor_pci` / `alcor` kernel modules (DKMS) that make the Alcor Micro **AU6625** SD card reader (PCI `1aea:6625`, reportedly used in several HP laptops) work well on Linux: reliable detection, **DMA** (with or without an IOMMU, through a bounce buffer) and **UHS-I SDR104**. The in-tree driver does not work on the test laptop.

| Linux, alcor-fix 0.7 vs Windows (same laptop and card) | Read | Write |
|---|---|---|
| **alcor-fix 0.7** (`fio`, O_DIRECT, 4 MiB blocks, SDR104) | **92 MB/s** | **74 MB/s** |
| Windows (official driver) \* | 83 MB/s | 74 MB/s |

\* The Windows figures are **a single CrystalDiskMark capture** (profile and queue depth not recorded): an orientation, not a benchmark. CrystalDiskMark uses 1 MiB blocks, so this is not a like-for-like comparison (see "History / measurements").

**Install** (Arch and derivatives; on other distributions see "Install" below): `git clone https://github.com/SrNe0/alcor-fix.git && cd alcor-fix/aur && makepkg -si`

Experimental, out-of-tree code verified on **one laptop** (HP Pavilion Gaming 15-cx0xxx) and two cards; without an IOMMU the DMA has less protection (see "Warning: experimental").

---

**English summary** (the full documentation is in Spanish below).

## What this is

Modified versions of the `alcor_pci` and `alcor` kernel modules that make the Alcor Micro **AU6625** card
reader work well on Linux: reliable detection and initialization, **DMA** transfers (**with or without an IOMMU**),
requests of up to 4 MiB, and **UHS-I (SDR50 / SDR104)** with 1.8 V signalling and tuning. Internal version `alcor-fix-0.7`, DKMS package
`alcor-au6625` 0.7: **installing the package is all you need** (no `/etc/modprobe.d` file, no `intel_iommu=on`). Developed and tested on Linux 7.3.9 (EndeavourOS) with an AU6625 (CHIP 0x25, REV 0xb8) in an
HP Pavilion Gaming Laptop 15-cx0xxx and two cards (Samsung EVO Select U3 239 GB SDXC; Kingston SDHC 8 GB class 4).

**Since 0.7 the module defaults are the fast ones, chosen per chip family**: on an AU6625-family chip (CHIP 0x25) they are `use_dma=1 uhs=104 dma_mode=2 dma_bounce=2 max_blk_count=8192 dma_seg_max_pages=1024 dma_mode2_writes=1`; on any other Alcor chip the module stays in PIO without UHS as before. Anything you set by hand (`/etc/modprobe.d`, kernel command line) overrides the automatic value; `dkms/modprobe-alcor-fix.conf` is only an *example* to change or disable things. The effective values are printed in the journal (`alcor-fix: parametros efectivos`) and visible in `/sys/module/alcor/parameters/`. If the driver sees an anomaly in a multi-page transfer it falls back to `dma_mode=0` by itself until the module is reloaded. Risks of changing the defaults (only one laptop/card verified) and what a kernel patch would do differently: `NOTAS.md` §11.7.

## Install

### Arch package from this repository (recommended on Arch and derivatives)

```
git clone https://github.com/SrNe0/alcor-fix.git && cd alcor-fix/aur && makepkg -si
```
This builds and installs the same package that will be published in the AUR (**AUR: coming soon**; until then use this). Remove it with `sudo pacman -R alcor-au6625-dkms`. It needs `dkms` and the headers of your kernel (`linux-headers`, `linux-lts-headers`…). The package installs the DKMS tree in `/usr/src/alcor-au6625-0.7`; the pacman hooks build the modules for every installed kernel and the standard initramfs hooks (mkinitcpio, EndeavourOS's dracut) rebuild the initramfs by themselves. No `/etc/modprobe.d` file and no `intel_iommu=on` are needed. Check afterwards:
```
cat /sys/module/alcor/version                         # alcor-fix-0.7 (after a reboot, or: sudo rmmod alcor alcor_pci && sudo modprobe alcor with the card unmounted)
lsinitcpio /boot/initramfs-linux.img | grep alcor     # mkinitcpio; with dracut: sudo lsinitrd /boot/initramfs-linux.img | grep alcor
```
If the initramfs does not contain the new modules, rebuild it (`mkinitcpio -P`, or `dracut-rebuild` on EndeavourOS). Only tested on an AU6625 in an HP laptop; any other Alcor chip stays in PIO. Remove with `sudo pacman -Rns alcor-au6625-dkms` (the kernel's own modules come back). If you installed the modules by hand with `dkms add` first, remove them before (`sudo dkms remove alcor-au6625/0.7 --all` and delete the `/usr/src/alcor-au6625-0.7` symlink), otherwise pacman reports a file conflict.

### Manual (DKMS from this repository)

```
sudo dkms remove alcor-au6625/0.6 --all        # only if an older version (0.4, 0.5, 0.6) is installed: use its version number
sudo dkms add ~/alcor-fix/dkms/alcor-au6625-0.7
sudo dkms build alcor-au6625/0.7
sudo dkms install alcor-au6625/0.7
# regenerate the initramfs (dracut on the test system; use your distribution's tool), then reboot
```
That is all: **no `/etc/modprobe.d` file and no `intel_iommu=on`** are needed (if you still have an `alcor-fix.conf` from 0.4-0.6 you can delete it: `sudo rm /etc/modprobe.d/alcor-fix.conf`; if you keep it, its values win).

**Going back** (create `/etc/modprobe.d/alcor-fix.conf`, e.g. from `dkms/modprobe-alcor-fix.conf`, with the lines you want; regenerate the initramfs; reload the module or reboot):
- no bounce buffer (0.6 behaviour; without a translating IOMMU the module then uses PIO): `options alcor dma_bounce=0`;
- 0.5 behaviour (1 MiB requests): `max_blk_count=2048 dma_seg_max_pages=256`;
- writes as in 0.4, fast reads: `dma_mode2_writes=0`; exactly 0.4 behaviour: `dma_mode=0`;
- a card that misbehaves with UHS: `uhs=0`; plain PIO: `use_dma=0`;
- the previous package: `sudo dkms remove alcor-au6625/0.7 --all` and install `alcor-au6625-0.6` (or `-0.5`, `-0.4`) as above, with `dkms/modprobe-alcor-fix-0.6.conf` (or `-0.5`, `-0.4`) as `/etc/modprobe.d/alcor-fix.conf`.

## Warning: experimental

This is **out-of-tree, experimental** code, tested with a single reader model/revision and two cards. Use it at
your own risk and keep backups of the card contents.
- **DMA without an IOMMU goes through a bounce buffer, and that gives less protection.** A bus-master device writes to whatever address it is given. With a translating IOMMU (`intel_iommu=on`) a wrong address is blocked and logged. Without one, a wrong write would land in real RAM. Since 0.7, when there is no translating IOMMU (`dma_bounce=2`, the default) the chip is only ever given the address of **one private 4 MiB buffer below 4 GiB**, reserved once when the module loads (the same idea as `sdhci`'s bounce buffer): writes are copied into it before the command, reads are copied out of it afterwards. That removes any dependence on scattered pages and on the chip's 32-bit limit, and a stray or late transfer to an address the driver programmed can only land inside that buffer. It does **not** make the chip safe against an address the driver never programmed (only an IOMMU does that). Nothing like that has been seen: pointer and counter are read back after every transfer, and on a laptop with no IOMMU at all (`intel_iommu=on` removed) all tests ended with sha256 correct and no kernel alerts. If the buffer cannot be reserved, the module uses PIO. The measured price of the extra copy is 0.14 ms per MiB (1.2 %). To disable: `dma_bounce=0` (PIO without IOMMU) or `use_dma=0`. Details and the list of which security reasons still hold: `NOTAS.md` §11.
- With a translating IOMMU the default (`dma_bounce=2`) keeps the direct DMA path of 0.6 (no copy); `dma_bounce=1` forces the buffer even then.
- UHS-I (SDR104 by default on the AU6625 family); if tuning or I/O fails the module falls back to SDR50, then to High
  Speed at 3.3 V. `uhs=0` disables it.

## Other HP laptops: please test and report

The AU6625 (PCI `1aea:6625`) reportedly appears on about two dozen HP boards (PCI subsystem vendor `103c`), for example
the Pavilion Gaming 15-cx, Pavilion 15-dk and ENVY 13-ad families. This code has only been tested on **one** laptop (Pavilion Gaming 15-cx0xxx) with one
reader revision and two cards, so reports from other machines are very welcome, working or not. If you have one:
1. `lspci -nn -d 1aea:` and `sudo lspci -nnvv -d 1aea:6625` (subsystem IDs, link state), `cat /sys/class/dmi/id/product_name`, `uname -r`, the card model.
2. The 0.7 defaults are the fast ones. If you want to be careful, install as in "Install" and first load the module with `options alcor use_dma=0 uhs=0` (PIO, High Speed: slow but the most conservative), then remove options one step at a time (`uhs=0` first, then `use_dma=0`; `dma_mode=0` and `dma_bounce=0` are the other switches). No IOMMU setting is needed.
3. Open an issue with the output of `journalctl -k -b | grep -Ei 'alcor|mmc0|aer'`, what worked, what did not, and speeds (`fio` or `./bench.sh`). Do not post private data from the card.

## History / measurements

| Stage | Bus mode | Read | Write |
|---|---|---|---|
| alcor-fix, PIO (`use_dma=0`) * | High Speed, 50 MHz, 3.3 V | 1.35 MB/s | 3.76 MB/s |
| alcor-fix 0.3 (`use_dma=1 max_blk_count=2048`) | High Speed, 50 MHz, 3.3 V | 21.2 MB/s | 17.0 MB/s |
| + `uhs=50` | SDR50, 100 MHz, 1.8 V | 39 MB/s | 32 MB/s |
| + `uhs=104` (alcor-fix 0.4, `dma_mode=0`, one 4 KiB page per interrupt) | **SDR104, 208 MHz, 1.8 V** | **70.5 MB/s** (`fio`; 60-61.5 with `bench.sh`, which includes the hash) | **~45 MB/s** |
| alcor-fix 0.5 (`dma_mode=2`, 256 pages per interrupt, 1 MiB requests) ** | SDR104, 208 MHz, 1.8 V | 86.8 MB/s | 62.8 MB/s |
| **alcor-fix 0.6** (`dma_mode=2`, 1024 pages per interrupt, **4 MiB requests**) ** | SDR104, 208 MHz, 1.8 V | **93.0 MB/s** | **74.8-75.5 MB/s** |
| **alcor-fix 0.7**, defaults, **without IOMMU** (bounce buffer, `intel_iommu=on` removed) **** | SDR104, 208 MHz, 1.8 V | 88.4 MB/s (`dd`; `fio` queue depth 8: **91.8-92.0**) | 72.7 MB/s (verified, remount); `fio` `bs=4M`: **72.9-74.3** |
| alcor-fix 0.7 with a translating IOMMU and `dma_bounce=1` (test of the buffer with the IOMMU safety net on) **** | SDR104, 208 MHz, 1.8 V | 88.5 MB/s | 72.9 MB/s (verified); `fio`: 74.2 |
| alcor-fix 0.7, defaults, no IOMMU, **second card**: Kingston SDHC 8 GB class 4 (exFAT, no partition table) ***** | High Speed, 50 MHz, 3.3 V (the card has no UHS: correct) | 22.3 MB/s (`fio` bs=4M, queue depth 8; 89 % of the 25 MB/s bus limit) | 5.0 MB/s (card limit) |
| Windows (official driver, same card and laptop) *** | SDR104 | 83 MB/s | 74 MB/s |

\* Measured with a Kingston microSDHC class 4 card; the in-tree driver does not work on this machine (AER/DPC when the card is enumerated).

\*\* `fio`, O_DIRECT, 100 MB, queue depth 1: 0.4 and 0.5 with 1 MiB blocks (0.5 with queue depth 8: 88.6 / 62.3 MB/s); **0.6 with 4 MiB blocks** (`bs=4M`: writes 74.8 queue depth 1 / 75.5 queue depth 8, reads 93.0 queue depth 8; `dd` reads and a verified `dma2_escritura.sh` write give 87.9-89.5 / 72.5 MB/s), sha256 verified, no kernel errors. `dma_mode=2` makes the chip transfer up to 1 MiB (0.5) or 4 MiB (0.6) per interrupt instead of one 4 KiB page; 4 MiB requests need 4x fewer stop commands (CMD12: 27 x 3.0 ms instead of 102 x 3.3 ms per 100 MB) (details: `docs/escalera-dma-mode2.md`, `NOTAS.md` §10). Method: `fio` is the reference; the older `bench.sh` figures use `dd | sha256sum`, which does not overlap reading and hashing (~0.2 s of hash per 100 MiB on this CPU) and therefore understate reads. Reads are now at the bus/card limit; writes are limited by the card and by the stop command after each request (~2.9 ms per MiB), not by DMA.

\*\*\*\* 0.7 on the same laptop, card and request size as 0.6 (4 MiB), sha256 verified, 0 EIO, 0 pointer/counter mismatches, 0 kernel alerts, plus a stability run (57 files + 1 GiB copy, `diff` clean), and the **installed DKMS package with no `/etc/modprobe.d` file and `intel_iommu=on` removed from GRUB**: 500 MB of random data copied, unmounted/remounted and sha256 OK, reads unchanged after suspend/resume and after card re-insertion (88.4 MB/s, sha256 OK, no alerts). The extra memory copy of the bounce buffer costs about **0.14 ms per MiB (1.2 % of the transfer time)** and is invisible in the speed figures (see `NOTAS.md` §11).

\*\*\*\*\* A second, very different card checked with the 0.7 package installed (no IOMMU, no `.conf`): it is detected without UHS, 300 MB of random data copied, unmounted/remounted and sha256 OK, 0 errors in the journal. The write figure is the card's own limit, not the driver's.

\*\*\* The Windows figures come from **a single CrystalDiskMark capture** (test profile and queue depth not recorded), not from a repeated measurement: treat them as an orientation, not as a benchmark.

**Fair comparison with Windows:** CrystalDiskMark uses 1 MiB blocks, which reach this driver as 1 MiB requests; with `fio` `bs=1M` and O_DIRECT the 0.6 write speed will be lower than the `bs=4M` figure above (about the 0.5 value, since the request size is what changed). The 74.8 / 75.5 MB/s are therefore **not** a like-for-like comparison with the 74 MB/s of Windows; the 0.6 mainly helps large sequential copies (file managers, `cp`, `dd`).

100 MB with `bench.sh`, sha256 verified, no kernel errors; a 206 MB copy was verified with `diff`; card
re-insertion and suspend/resume work (the card stays in SDR104 at 1.8 V).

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

**Qué es:** módulos `alcor_pci` / `alcor` modificados (DKMS) para que el lector SD Alcor Micro **AU6625** (PCI `1aea:6625`, según se cree, usado en varios portátiles HP) funcione bien en Linux: detección fiable, **DMA** (con o sin IOMMU, mediante un búfer intermedio) y **UHS-I SDR104**. El driver del kernel no funciona en el portátil de pruebas.

| Linux, alcor-fix 0.7 frente a Windows (mismo portátil y tarjeta) | Lectura | Escritura |
|---|---|---|
| **alcor-fix 0.7** (`fio`, O_DIRECT, bloques de 4 MiB, SDR104) | **92 MB/s** | **74 MB/s** |
| Windows (driver oficial) \* | 83 MB/s | 74 MB/s |

\* Las cifras de Windows salen de **una sola captura de CrystalDiskMark** (no se anotó el perfil ni la cola): son orientativas, no un benchmark. CrystalDiskMark usa bloques de 1 MiB, así que no es una comparación directa (ver «Historial de medidas y parámetros»).

**Instalar** (Arch y derivadas; en otras distribuciones, «Instalar» más abajo): `git clone https://github.com/SrNe0/alcor-fix.git && cd alcor-fix/aur && makepkg -si`

Código experimental, fuera del árbol del kernel, verificado en **un portátil** (HP Pavilion Gaming 15-cx0xxx) y dos tarjetas; sin IOMMU el DMA tiene menos protección (ver «IOMMU: ya no hace falta»).


# alcor-fix: lector SD Alcor AU6625 (PCI 1aea:6625) en Linux

Versión de los módulos `alcor_pci` y `alcor` con soporte del AU6625, hecha a partir de `NOTAS.md`
(comportamiento del hardware) y del código de Linux 7.3.9. Versión interna **`alcor-fix-0.7`**, paquete
DKMS **`alcor-au6625` 0.7**: **basta instalar el paquete** (sin archivo en `/etc/modprobe.d` y sin `intel_iommu=on`). Detalle de cada cambio y su sección de NOTAS en `CAMBIOS.md`.

## IOMMU: ya no hace falta (búfer intermedio, 0.7)

**Desde la 0.7 no necesitas `intel_iommu=on`** (puedes quitarlo de la línea del kernel). El DMA funciona con o sin IOMMU:

- **Con IOMMU de traducción** (`intel_iommu=on` en Intel; en AMD suele venir activa): el chip recibe direcciones de las propias páginas del bloque, como en la 0.6 (sin copias). Una dirección equivocada se bloquearía y quedaría registrada.
- **Sin IOMMU de traducción** (el caso de «cualquiera»; con `iommu=pt` solo, en Arch, el IOMMU de Intel queda apagado del todo): `dma_bounce=2` (el valor por defecto) activa un **búfer intermedio**. Se reserva **una vez** al cargar el módulo (4 MiB contiguos por debajo de 4 GiB; si no los encuentra prueba con 1 MiB y, si tampoco, usa PIO). El chip solo recibe la dirección de **ese** búfer: las escrituras se copian a él antes del comando y las lecturas se copian de él a las páginas del bloque al terminar (el mismo patrón que el búfer de `sdhci`). Coste medido de la copia: **0,14 ms por MiB (1,2 % del tiempo de transferencia)**, invisible en las velocidades de la tabla.
- **Menor protección sin IOMMU.** Un dispositivo con acceso directo a memoria escribe donde le digan. Con IOMMU, una dirección equivocada se bloquea y se anota; sin ella caería en RAM real. El búfer elimina la dependencia de páginas dispersas y del límite de 32 bits del chip, y un DMA tardío o repetido hacia una dirección que el driver programó solo puede caer dentro de ese búfer. **No** protege frente a una dirección que el driver nunca programó (eso solo lo hace la IOMMU). No se ha visto nada así: el puntero y el contador se releen tras cada transferencia y, en un portátil sin IOMMU (con `intel_iommu=on` quitado), todas las pruebas (lecturas y escrituras con sha256, copia de 57 archivos y 1 GiB con `diff`, 0 alertas del núcleo) salieron bien. El análisis completo de qué motivos de seguridad siguen vigentes está en `NOTAS.md` §11.
- Interruptores: `dma_bounce=0` (sin búfer: con IOMMU, como la 0.6; sin IOMMU, PIO), `dma_bounce=1` (siempre por el búfer, también con IOMMU), `use_dma=0` (solo PIO). `dma_sin_iommu=1` sigue permitiendo el DMA directo sin IOMMU y sin búfer, bajo tu responsabilidad (no recomendado).

Comprobar:
```
cat /proc/cmdline | tr ' ' '\n' | grep -i iommu        # ya no hace falta intel_iommu=on
journalctl -k -b | grep -E 'alcor-fix: (bufer intermedio|IOMMU|sin IOMMU|parametros efectivos)'
cat /sys/module/alcor/parameters/dma_bounce          # 2
```
Para quitar `intel_iommu=on` de GRUB (EndeavourOS): ver los pasos de `docs/escalera-dma-mode2.md` §9.

## Instalar

### Paquete de Arch desde este repositorio (recomendado en Arch y derivadas)

```
git clone https://github.com/SrNe0/alcor-fix.git && cd alcor-fix/aur && makepkg -si
```
Construye e instala el mismo paquete que se publicará en el AUR (**AUR: próximamente**; mientras tanto, usa este método). Se quita con `sudo pacman -R alcor-au6625-dkms`. Necesita `dkms` y las cabeceras del kernel que uses (`linux-headers`, `linux-lts-headers`…). El paquete instala el árbol DKMS en `/usr/src/alcor-au6625-0.7`; los hooks de pacman compilan los módulos para cada kernel instalado y los hooks estándar del initramfs (mkinitcpio, el dracut de EndeavourOS) lo regeneran solos. No hace falta archivo en `/etc/modprobe.d` ni `intel_iommu=on`. Comprobar después:
```
cat /sys/module/alcor/version                         # alcor-fix-0.7 (tras reiniciar, o: sudo rmmod alcor alcor_pci && sudo modprobe alcor con la tarjeta desmontada)
lsinitcpio /boot/initramfs-linux.img | grep alcor     # mkinitcpio; con dracut: sudo lsinitrd /boot/initramfs-linux.img | grep alcor
```
Si el initramfs no lleva los módulos nuevos, regenéralo (`mkinitcpio -P`, o `dracut-rebuild` en EndeavourOS). Solo probado en un AU6625 de un portátil HP; cualquier otro chip Alcor se queda en PIO. Quitar: `sudo pacman -Rns alcor-au6625-dkms` (vuelven los módulos del kernel). Si antes instalaste los módulos a mano con `dkms add`, quítalos primero (`sudo dkms remove alcor-au6625/0.7 --all` y borra el enlace `/usr/src/alcor-au6625-0.7`); si no, pacman da un conflicto de ficheros.

### Manual (DKMS desde este repositorio; lo ejecutas tú, con sudo)

Requiere `dkms` y `linux-headers` del kernel en uso. Los módulos de DKMS van a `updates/dkms` y tienen
prioridad sobre los del kernel (que no se tocan). Se recompilan solos con cada kernel nuevo.

```
sudo dkms remove alcor-au6625/0.6 --all          # solo si tenias otra version instalada (0.4, 0.5, 0.6): pon su numero
sudo dkms add ~/alcor-fix/dkms/alcor-au6625-0.7
sudo dkms build alcor-au6625/0.7
sudo dkms install alcor-au6625/0.7
sudo rm -f /etc/modprobe.d/alcor-fix.conf        # el .conf de la 0.4-0.6 ya no hace falta (si lo dejas, sus valores mandan)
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
dkms status                                          # alcor-au6625/0.7 ... installed
modinfo -n alcor alcor_pci                           # .../updates/dkms/...
cat /sys/module/alcor/version                        # alcor-fix-0.7
grep . /sys/module/alcor/parameters/{use_dma,uhs,dma_mode,dma_bounce,max_blk_count,dma_seg_max_pages,dma_mode2_writes}   # 1 104 2 2 8192 1024 1
journalctl -k -b | grep -E 'alcor|mmc0'              # CHIP/REV, "parametros efectivos", "bufer intermedio de 4096 KiB" (sin IOMMU) o "IOMMU en traduccion", "new ... card"
```
Prueba de velocidad e integridad (sin sudo, tarjeta montada, escribe y borra un archivo temporal en ella):
`./bench.sh`. Cada fase muestra los contadores DMA; deben salir `fallbacks 0`, `puntero!=esperado 0`,
`contador!=1 0`, `EIO 0` y sha256 correcto. Los contadores globales también están en
`/sys/module/alcor/parameters/stat_dma_*`.

## Volver atrás (sin desinstalar)

Creando `/etc/modprobe.d/alcor-fix.conf` (parte de `dkms/modprobe-alcor-fix.conf`, que lo trae todo comentado) con una línea `options alcor …` (y siempre `sudo dracut-rebuild` + recargar el módulo o reiniciar):
- sin búfer intermedio (como la 0.6; sin IOMMU de traducción el módulo usa entonces PIO): `dma_bounce=0`;
- comportamiento de la 0.5 (peticiones de 1 MiB): `max_blk_count=2048 dma_seg_max_pages=256`;
- escrituras como en la 0.4 y lecturas rápidas: `dma_mode2_writes=0`; comportamiento exacto de la 0.4: `dma_mode=0`;
- tarjeta con problemas con UHS: `uhs=0`; solo PIO: `use_dma=0`;
- paquete anterior: `sudo dkms remove alcor-au6625/0.7 --all`, instalar `alcor-au6625-0.6` (o `-0.5`, `-0.4`) como arriba y copiar `dkms/modprobe-alcor-fix-0.6.conf` (o `-0.5`, `-0.4`) a `/etc/modprobe.d/alcor-fix.conf`.

## Volver a PIO (sin desinstalar)

```
echo 'options alcor use_dma=0' | sudo tee /etc/modprobe.d/alcor-fix.conf   # PIO (en la 0.7 sin archivo el defecto es el DMA)
# solo volver a peticiones de 240 bloques (sin tocar el DMA): options alcor max_blk_count=240 dma_mode=0
sudo dracut-rebuild                                                    # obligatorio: el initramfs lleva copia del modprobe.d
sudo rmmod alcor alcor_pci && sudo modprobe alcor                      # con la tarjeta desmontada
cat /sys/module/alcor/parameters/use_dma                               # 0
```
(Para volver a lo automático: `sudo rm /etc/modprobe.d/alcor-fix.conf`, `sudo dracut-rebuild`, recargar.)
Con `use_dma=2` se hace DMA solo en lecturas (escrituras por PIO).

## Desinstalar

```
sudo dkms remove alcor-au6625/0.7 --all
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
`alcor-fix: parametros efectivos …`, `alcor-fix: bufer intermedio de 4096 KiB …` (sin IOMMU) o `alcor-fix: IOMMU en traduccion … DMA permitido`, y los de `mmc0` del núcleo. Parámetros de diagnóstico
(`dma_arm*`, `dma_solo_armado`, `dma_ptr_strict`, `dma_max_pages`) y, con el valor por defecto 240, `max_blk_count` y los scripts `probar.sh`, `bench.sh`,
`dma_prueba.sh`, `dma_prueba_escritura.sh` (esta última **escribe en la tarjeta**) solo hacen falta para depurar.

## Otros portátiles HP: ¿puedes probarlo?

El AU6625 (PCI `1aea:6625`) aparece, según se cree, en unas dos docenas de placas de HP (subsistema PCI con fabricante `103c`), por ejemplo las familias Pavilion Gaming 15-cx, Pavilion 15-dk y ENVY 13-ad. Este código solo se ha probado en **un** portátil (Pavilion Gaming 15-cx0xxx), con una revisión del lector y una tarjeta, así que cualquier reporte de otros equipos es bienvenido, funcione o no. Si tienes uno:
1. `lspci -nn -d 1aea:` y `sudo lspci -nnvv -d 1aea:6625` (subsistema y estado del enlace), `cat /sys/class/dmi/id/product_name`, `uname -r` y el modelo de la tarjeta.
2. Los valores por defecto de la 0.7 son los rápidos. Si quieres ir con cuidado, instala como arriba y carga primero el módulo con `options alcor use_dma=0 uhs=0` (PIO y High Speed: lento pero lo más conservador) y ve quitando opciones de una en una (primero `uhs=0`, luego `use_dma=0`; `dma_mode=0` y `dma_bounce=0` son los otros interruptores). No hace falta ningún ajuste de IOMMU.
3. Abre un issue con la salida de `journalctl -k -b | grep -Ei 'alcor|mmc0|aer'`, qué funcionó y qué no, y las velocidades (`fio` o `./bench.sh`). No publiques datos privados de la tarjeta.

## Historial de medidas y parámetros

| Modo | Lectura | Escritura |
|---|---|---|
| PIO (`use_dma=0`) | 1,35 MB/s | 3,76 MB/s |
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

#### `dma_mode=2` (desde la 0.7 es el valor por defecto en la familia 6625; en la 0.5 y la 0.6 lo activaba el `.conf`)

Con `dma_mode=2` el chip mueve **tramos de hasta `dma_seg_max_pages` páginas (0.5: 256 = 1 MiB; 0.6: 1024 = 4 MiB) por cada interrupción** y, en la 0.6, peticiones de hasta 4 MiB (`max_blk_count=8192`): cuatro veces menos CMD12 (27 × 3,0 ms en vez de 102 × 3,3 ms por 100 MB), en lugar de una página de 4 KiB por interrupción. Medido con **`fio`** (O_DIRECT, bloques de 1 MiB, cola 1, SDR104, la misma Samsung EVO Select U3, 100 MB, sha256 correcto, 0 errores, journal limpio):

| | Lectura | Escritura |
|---|---|---|
| 0.4, `uhs=104`, `dma_mode=0` (una página por interrupción) | 70,5 MB/s | ~45 MB/s |
| 0.5, `dma_mode=2`, 256 páginas por tramo, peticiones de 1 MiB (`fio` bs=1M) | 86,8 MB/s | 62,8 MB/s |
| **0.6, `dma_mode=2`, 1024 páginas por tramo, peticiones de 4 MiB** (`fio` bs=4M, cola 1; lectura con cola 8) | **93,0 MB/s** | **74,8 MB/s** (cola 8: 75,5) |
| **0.7, valores por defecto, SIN IOMMU** (búfer intermedio; `intel_iommu=on` quitado), peticiones de 4 MiB | 88,4 MB/s (`dd`); **91,8-92,0** (`fio`, cola 8) | 72,7 MB/s (verificada con remontaje); `fio` bs=4M: **72,9-74,3** |
| 0.7 con IOMMU de traducción y `dma_bounce=1` (prueba del búfer con la red de seguridad de la IOMMU) | 88,5 MB/s | 72,9 MB/s (verificada); `fio`: 74,2 |
| 0.7, valores por defecto, sin IOMMU, **segunda tarjeta**: Kingston SDHC 8 GB clase 4 (exFAT, sin tabla de particiones); High Speed 50 MHz 3,3 V (no admite UHS: correcto) | 22,3 MB/s (`fio` bs=4M, cola 8; 89 % de los 25 MB/s del bus) | 5,0 MB/s (límite de la tarjeta) |
| Windows (misma tarjeta y portátil) | 83 MB/s | 74 MB/s |

(Segunda tarjeta con la 0.7: se detecta sin UHS, 300 MB aleatorios copiados, desmontados/montados y con sha256 correcto, 0 errores en el journal; la escritura es el límite de la propia tarjeta.) (0.5 con cola 8: 88,6 / 62,3 MB/s; 0.6 con `dd` a `/dev/null` 87,9-89,5 MB/s y escritura verificada con REMOUNT 72,5 MB/s. Cifras de `bench.sh` con `dma_mode=0`: 60-61,5 / 46 MB/s, pero incluyen el hash.) **La cifra de Windows sale de una sola captura de CrystalDiskMark** (no se anotó el perfil de la prueba ni la profundidad de cola): es una referencia orientativa, no una medida repetida. **Comparación justa con Windows:** CrystalDiskMark usa bloques de 1 MiB, que llegan al driver como peticiones de 1 MiB; con `fio` `bs=1M` y O_DIRECT la escritura de la 0.6 saldrá **menor** que la cifra de `bs=4M` (≈ la de la 0.5, porque lo que cambió es el tamaño de la petición). Los 74,8-75,5 MB/s no son por tanto una comparación directa con los 74 de Windows; la 0.6 mejora sobre todo las copias secuenciales grandes (gestor de ficheros, `cp`, `dd`).

**Sobre el método.** `fio` es la referencia. `bench.sh` lee con `dd | sha256sum`, que **no solapa la lectura y el hash**: `dd` no pide el bloque siguiente hasta que el hash ha consumido el anterior. En este procesador (sin extensiones SHA) el hash de 100 MiB cuesta ≈ 0,2 s, así que sus cifras de lectura subestiman la velocidad real. La lectura ya está en el límite del bus y de la tarjeta; la escritura, limitada por la tarjeta y por el CMD12 de cada petición (≈ 2,9 ms por MiB), no por el DMA (plan de mejora: `docs/plan-cmd23-peticiones.md`).

**Desde la 0.7 los valores por defecto del módulo son los rápidos, elegidos según la familia del chip:** en un chip de la familia AU6625 (CHIP 0x25) son `use_dma=1 uhs=104 dma_mode=2 dma_bounce=2 max_blk_count=8192 dma_seg_max_pages=1024 dma_mode2_writes=1`; en cualquier otro chip Alcor el módulo sigue en PIO y sin UHS. Lo que pongas a mano (`/etc/modprobe.d`, línea del kernel) manda sobre el valor automático; `dkms/modprobe-alcor-fix.conf` es solo un *ejemplo* para cambiar o desactivar cosas. Los valores efectivos salen en el journal (`alcor-fix: parametros efectivos`) y en `/sys/module/alcor/parameters/`. Los riesgos de haber cambiado los defaults (solo hay un portátil y una tarjeta verificados) y qué haría distinto un parche para el kernel están en `NOTAS.md` §11.7. Si el driver detecta una anomalía en un tramo de varias páginas vuelve solo al modo 0 hasta recargar el módulo. Para volver atrás, ver «Volver a PIO» más abajo.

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
Bloques de 512 B máximos por petición (parámetro del módulo `alcor`, solo al cargar). **Por defecto (0.7): automático**,
**8192** (4 MiB) con `dma_mode=2` efectivo y **240** si no (240 era el valor del driver original del fabricante; no es un límite medido del chip). Con `dma_mode=2` es la única forma de pasar de 2048 = 1 MiB. El registro de longitud (MMIO 0x6c) se ha probado hasta 4 MiB; más no. Si el chip terminase una transferencia
antes de lo programado, el módulo lo detecta (`-EIO`, contador `stat_dma_eio`). Para volver a 240: quitar
`max_blk_count=…` del archivo de `modprobe.d` y recargar el módulo (ver «Volver a PIO»).

## Contenido

`src/` fuentes (`make`); `dkms/` paquete DKMS; `NOTAS.md` hardware; `CAMBIOS.md` historial de cambios;
`UPSTREAM.md` cambios candidatos a parches para el kernel; (las fuentes originales de Linux 7.3.9 de referencia no se incluyen: están en kernel.org).
