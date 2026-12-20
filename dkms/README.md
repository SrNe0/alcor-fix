# alcor-au6625 (DKMS)

Módulos `alcor_pci` y `alcor` modificados (versión interna `alcor-fix-0.7`, paquete DKMS `alcor-au6625` 0.7)
para el lector SD Alcor AU6625 (1aea:6625). Se recompilan solos con cada kernel nuevo y sustituyen
a los del kernel.

Contenido de `alcor-au6625-0.7/`: `dkms.conf`, `Kbuild`, `Makefile` (solo para compilar a mano) y las
fuentes `alcor.c`, `alcor_pci.c`, `alcor_pci.h`. Si cambias algo en `../src/`, ejecuta antes
`./sincronizar.sh` (copia las fuentes al árbol DKMS) y sube la versión si ya está instalada (ver al final).

## Cómo se priorizan sobre los módulos del kernel

- Los módulos del kernel están en `/usr/lib/modules/<kernel>/kernel/drivers/{misc/cardreader/alcor_pci,mmc/host/alcor}.ko.zst`.
  DKMS instala los suyos en `/usr/lib/modules/<kernel>/updates/dkms/` y **no toca ni borra** los del kernel.
- `depmod` decide cuál usar por nombre de módulo según el orden de búsqueda de `/usr/lib/depmod.d/search.conf`
  (verificado en este equipo): `search updates extramodules built-in`. Con dos módulos del mismo nombre
  (`alcor`, `alcor_pci`), gana el de `updates/`; en `modules.dep` y `modules.alias` solo queda ese. `modprobe`
  y udev (que cargan el módulo por el alias PCI al arrancar) usan por tanto los de DKMS.
- DKMS ejecuta `depmod` solo al instalar y desinstalar; el hook de pacman (`70-dkms-install`) reconstruye
  los módulos para el kernel nuevo tras cada actualización.
- Si la compilación falla con un kernel nuevo (cambio de API), DKMS no instala nada para ese kernel y este
  arranca con los módulos de serie: el fallo no deja el equipo sin lector sin avisar, simplemente vuelve al
  comportamiento original.
- El kernel de Arch no exige firma de módulos (`CONFIG_MODULE_SIG=y`, sin `SIG_FORCE`; ya cargas los tuyos con
  `insmod`). Con Secure Boot en modo estricto no se cargarían.

## Instalación (con sudo, la ejecutas tú)

Requiere `dkms` y `linux-headers` del kernel en uso (ambos instalados).

```
sudo dkms add ~/alcor-fix/dkms/alcor-au6625-0.7
sudo dkms build alcor-au6625/0.7
sudo dkms install alcor-au6625/0.7
sudo dracut-rebuild         # OBLIGATORIO: el arranque carga los módulos del initramfs, no los de /usr/lib/modules
dkms status
```

**`sudo dracut-rebuild` es obligatorio** después de `dkms install` (y de `dkms remove`) y cada vez que cambies
`/etc/modprobe.d/alcor-fix.conf`: dracut copia a `/boot/initramfs-linux.img` los `alcor*.ko` de `updates/dkms` y el
`modprobe.d`, y si no se regenera el reinicio sigue cargando la versión y las opciones antiguas (comprobado al pasar
de la 0.2 a la 0.3). Verificarlo (con sudo; sin él `lsinitrd` da «Permission denied» y no muestra nada):

```
sudo lsinitrd /boot/initramfs-linux.img | grep alcor    # updates/dkms/alcor*.ko.zst y etc/modprobe.d/alcor-fix.conf
```
Un kernel nuevo reconstruye el initramfs con su propio hook, pero tras instalar o quitar el paquete DKMS a mano
hay que hacerlo tú.

Para que se usen sin reiniciar (con la tarjeta desmontada: `umount` y sin `mmcblk*` montado):

```
sudo rmmod alcor alcor_pci      # si estaban cargados (también los de probar.sh)
sudo modprobe alcor
```

Comprobación (debe salir `updates/dkms` y `alcor-fix-0.7`):

```
modinfo -n alcor alcor_pci
modinfo -F version alcor alcor_pci
cat /sys/module/alcor/version
journalctl -k -b | grep -i 'alcor-fix: CHIP'
```

Desde la 0.7 **no hace falta ningún archivo en `/etc/modprobe.d`**: los valores por defecto del módulo son los buenos para la familia AU6625 (`NOTAS.md` §11.7); `modprobe-alcor-fix.conf` es solo un ejemplo para cambiar o desactivar cosas. Los parámetros (`pwr_off_ms`, `pwr_settle_ms`,
`cmd_delay_us`, `detect_delay_ms`, `force_pio`) pueden fijarse en `/etc/modprobe.d/alcor-au6625.conf`, por
ejemplo `options alcor pwr_off_ms=100`.

## Desinstalación / vuelta atrás

```
sudo dkms remove alcor-au6625/0.7 --all      # borra los .ko de updates/dkms y ejecuta depmod
sudo rm -rf /usr/src/alcor-au6625-0.7        # solo si dkms add dejó ahí una copia
sudo dracut-rebuild                          # obligatorio: quita los módulos del initramfs
sudo rmmod alcor alcor_pci
sudo modprobe alcor                          # vuelve a cargar los del kernel
modinfo -n alcor                             # debe salir .../kernel/drivers/mmc/host/alcor.ko.zst
```

Sin DKMS, equivalente manual para el kernel en uso:
`sudo rm /usr/lib/modules/$(uname -r)/updates/dkms/alcor*.ko* && sudo depmod -a $(uname -r)`.

Si un módulo malo impide arrancar o cuelga el sistema al cargarse: en GRUB/systemd-boot añade a la línea del
kernel `module_blacklist=alcor,alcor_pci` (el lector no hace falta para arrancar), y desinstala ya con el
sistema levantado.

## Actualizar a una versión nueva

Cambia `PACKAGE_VERSION` en `dkms.conf` (y el nombre del directorio, p. ej. `alcor-au6625-0.7`), ejecuta
`./sincronizar.sh` adaptado, y haz `dkms remove alcor-au6625/<versión vieja> --all` antes de `add/build/install` de la nueva y termina con
`sudo dracut-rebuild` + `sudo lsinitrd /boot/initramfs-linux.img | grep alcor`.

### De la 0.6 a la 0.7 (la 0.6 sigue instalada, con su `/etc/modprobe.d/alcor-fix.conf`)
La 0.7 añade el búfer intermedio (`dma_bounce`, `NOTAS.md` §11) y sus **valores por defecto son los rápidos** (en la familia 6625: `use_dma=1 uhs=104 dma_mode=2 dma_bounce=2 max_blk_count=8192 dma_seg_max_pages=1024 dma_mode2_writes=1`), así que el `.conf` sobra.
```
sudo dkms remove alcor-au6625/0.6 --all
sudo dkms add ~/alcor-fix/dkms/alcor-au6625-0.7
sudo dkms build alcor-au6625/0.7
sudo dkms install alcor-au6625/0.7
sudo rm -f /etc/modprobe.d/alcor-fix.conf
sudo dracut-rebuild
sudo lsinitrd /boot/initramfs-linux.img | grep alcor         # alcor*.ko.zst y SIN etc/modprobe.d/alcor-fix.conf
# reiniciar, o con la tarjeta desmontada: sudo rmmod alcor alcor_pci && sudo modprobe alcor
cat /sys/module/alcor/version                                # alcor-fix-0.7
grep . /sys/module/alcor/parameters/{use_dma,uhs,dma_mode,dma_bounce,max_blk_count,dma_seg_max_pages,dma_mode2_writes}   # 1 104 2 2 8192 1024 1
```
Volver a la 0.6: `sudo dkms remove alcor-au6625/0.7 --all`, `dkms add/build/install` de `alcor-au6625-0.6`, `sudo install -m 644 ~/alcor-fix/dkms/modprobe-alcor-fix-0.6.conf /etc/modprobe.d/alcor-fix.conf` y `sudo dracut-rebuild`.

### De la 0.5 a la 0.6 (la 0.5 sigue instalada)
La 0.6 añade peticiones de hasta 4 MiB con `dma_mode=2` (`NOTAS.md` §10.12). Sus **valores por defecto son los de siempre** (sin `modprobe-alcor-fix.conf`: PIO). El `.conf` nuevo
usa `max_blk_count=8192 dma_seg_max_pages=1024`; el de la 0.5 se conserva como `modprobe-alcor-fix-0.5.conf`.
```
sudo dkms remove alcor-au6625/0.5 --all
sudo dkms add ~/alcor-fix/dkms/alcor-au6625-0.6
sudo dkms build alcor-au6625/0.6
sudo dkms install alcor-au6625/0.6
sudo install -m 644 ~/alcor-fix/dkms/modprobe-alcor-fix.conf /etc/modprobe.d/alcor-fix.conf
sudo dracut-rebuild
sudo lsinitrd /boot/initramfs-linux.img | grep alcor         # alcor*.ko.zst y etc/modprobe.d/alcor-fix.conf
# reiniciar, o con la tarjeta desmontada: sudo rmmod alcor alcor_pci && sudo modprobe alcor
cat /sys/module/alcor/version                                # alcor-fix-0.6
grep . /sys/module/alcor/parameters/{use_dma,dma_mode,max_blk_count,dma_seg_max_pages,dma_mode2_writes,uhs}   # 1 2 8192 1024 Y 104
```
Volver a la 0.5: `sudo dkms remove alcor-au6625/0.6 --all`, `dkms add/build/install` de `alcor-au6625-0.5`,
`sudo install -m 644 ~/alcor-fix/dkms/modprobe-alcor-fix-0.5.conf /etc/modprobe.d/alcor-fix.conf` y `sudo dracut-rebuild`. Solo quitar las peticiones grandes
(sin cambiar de paquete): `max_blk_count=2048 dma_seg_max_pages=256` en el `.conf`.

### De la 0.4 a la 0.5 (la 0.4 sigue instalada)
La 0.5 trae `dma_mode=2` (ver `NOTAS.md` §10 y `docs/escalera-dma-mode2.md`). Sus **valores por defecto son los de la 0.4**: sin
`modprobe-alcor-fix.conf` el módulo sigue en PIO. El `.conf` nuevo activa `dma_mode=2 dma_seg_max_pages=256
dma_mode2_writes=1`; el de la 0.4 se conserva como `modprobe-alcor-fix-0.4.conf` por si quieres volver.
```
sudo dkms remove alcor-au6625/0.4 --all
sudo dkms add ~/alcor-fix/dkms/alcor-au6625-0.5
sudo dkms build alcor-au6625/0.5
sudo dkms install alcor-au6625/0.5
sudo install -m 644 ~/alcor-fix/dkms/modprobe-alcor-fix.conf /etc/modprobe.d/alcor-fix.conf
sudo dracut-rebuild
sudo lsinitrd /boot/initramfs-linux.img | grep alcor         # alcor*.ko.zst y etc/modprobe.d/alcor-fix.conf
# reiniciar, o con la tarjeta desmontada: sudo rmmod alcor alcor_pci && sudo modprobe alcor
cat /sys/module/alcor/version                                # alcor-fix-0.5
grep . /sys/module/alcor/parameters/{use_dma,dma_mode,dma_seg_max_pages,dma_mode2_writes,uhs}
```
Volver a la 0.4 con sus opciones: `sudo dkms remove alcor-au6625/0.5 --all`, `dkms add/build/install` de `alcor-au6625-0.4`,
`sudo install -m 644 ~/alcor-fix/dkms/modprobe-alcor-fix-0.4.conf /etc/modprobe.d/alcor-fix.conf` y `sudo dracut-rebuild`.
