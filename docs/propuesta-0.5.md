# Propuesta: alcor-fix-0.5

**Estado:** ficheros preparados y compilados (sin instalar). Los **valores por defecto del módulo siguen siendo los seguros**
(`use_dma=0`, `dma_mode=0`, `uhs=0`): lo rápido se activa solo con `/etc/modprobe.d/alcor-fix.conf`.

## Qué cambia respecto a la 0.4
- Código: `dma_mode=2` (ya en `src/alcor.c`) y la medición; `ALCOR_FIX_VERSION` = `alcor-fix-0.5`, ABI igual (`alcor-fix-abi-3`).
- `dkms/alcor-au6625-0.5/` (la 0.4 se conserva), `dkms/sincronizar.sh` apunta a la 0.5.
- `dkms/modprobe-alcor-fix.conf` (nuevo, para la 0.5): `options alcor use_dma=1 max_blk_count=2048 uhs=104 dma_mode=2 dma_seg_max_pages=256 dma_mode2_writes=1`; el anterior queda como `modprobe-alcor-fix-0.4.conf`.
- `dkms/README.md` (instalación y vuelta a la 0.4) y `CAMBIOS.md`.
- Medido (`fio`, SDR104): lectura 87-89 MB/s, escritura 60-62 MB/s (0.4: ~60 / 46 con `bench.sh`; Windows 83 / 74).

## Condiciones para publicarla como estable (ninguna cambia el código)
1. `dma2_estabilidad.sh` completo (copia + diff, 1 GB, 3 reinserciones, 3 suspender/reanudar) sin fallos. **Aún no se ha ejecutado.**
2. Repetir una escritura con el medidor corregido (huecos inflados, `NOTAS.md` §10.10) y una lectura de `dma_mode=0` con `fio` para tener la comparación justa.
3. Una semana de uso real con el vigilante apagado y `journalctl -k` sin `anomalia`.
4. Solo entonces: subir la versión en `README.md` (en/es) y quitar el aviso de «experimental»; el push, cuando lo revises.

## Red de seguridad que ya lleva
- `dma_mode=2` se rechaza solo (usa modo 0 y lo dice) sin `use_dma`, fuera de la familia 6625 o sin IOMMU de traducción.
- Lectura de vuelta del contador y del puntero en cada tramo; alineación a 4 KiB y 32 bits de cada segmento; cualquier anomalía → `-EIO` y modo 0 hasta recargar.
- Vuelta atrás gradual (en el propio `.conf`): quitar `dma_mode2_writes=1` → quitar `dma_mode=2 …` → `uhs=0` → `use_dma=0`; o reinstalar la 0.4.

## Comandos (los ejecutas tú; ver `dkms/README.md`, «De la 0.4 a la 0.5»)
```
sudo dkms remove alcor-au6625/0.4 --all
sudo dkms add ~/alcor-fix/dkms/alcor-au6625-0.5 && sudo dkms build alcor-au6625/0.5 && sudo dkms install alcor-au6625/0.5
sudo install -m 644 ~/alcor-fix/dkms/modprobe-alcor-fix.conf /etc/modprobe.d/alcor-fix.conf
sudo dracut-rebuild && sudo lsinitrd /boot/initramfs-linux.img | grep alcor
# reiniciar; después: cat /sys/module/alcor/version; grep . /sys/module/alcor/parameters/{use_dma,dma_mode,dma_seg_max_pages,dma_mode2_writes,uhs}
```
