#!/usr/bin/env bash
# Escalon de ESCRITURA de dma_mode=2 (docs/escalera-dma-mode2.md, parte 5). NO necesita sudo.
#   ./dma2_escritura.sh [punto_de_montaje]
# Escribe UN fichero de prueba propio (.dma2-wtest.bin, SIZE bytes, def. 100 MiB, aleatorio) en la tarjeta y NUNCA
# toca otros ficheros: se niega a empezar si ya existe y solo lo borra si todo va bien. Pasos:
#   1. relee el fichero de referencia de la escalera de lectura (.dma2-ref.bin) en ESTA configuracion y compara su
#      sha256: si falla, la lectura de esta configuracion no es de fiar y no se escribe nada;
#   2. escribe el fichero con dd oflag=direct conv=fsync, sync -f;
#   3. lo relee con O_DIRECT (no pasa por la cache de paginas) y compara el sha256 con el del original local;
#      con REMOUNT=1 (y udisksctl) desmonta y vuelve a montar antes de releer;
#   4. muestra los tramos de la escritura y, con dma_timing=1, los tiempos y la espera de busy/CMD13.
# Aviso: los metadatos del sistema de ficheros (FAT/exFAT: tabla, directorios) tambien se escriben por este camino;
# haz copia de lo que importe de la tarjeta antes de empezar.
set -u
export LC_ALL=C
DIR="$(dirname "$(readlink -f "$0")")"
MNT="${1:-/run/media/$USER/SDCARD}"
PAR=/sys/module/alcor/parameters
REF="$DIR/logs/dma2-ref.sha256"
REFF="$MNT/.dma2-ref.bin"
FILE="$MNT/.dma2-wtest.bin"
SIZE="${SIZE:-104857600}"
REMOUNT="${REMOUNT:-0}"
die() { echo "ERROR: $*" >&2; echo "RESULTADO: NO EJECUTADO"; exit 2; }
p() { cat "$PAR/$1" 2>/dev/null || echo "?"; }
[ -e "$DIR/ABORTADO-REQUIERE-APAGADO.txt" ] && die "existe ABORTADO-REQUIERE-APAGADO.txt: apagado completo primero."
[ $((SIZE % 4096)) -eq 0 ] || die "SIZE debe ser multiplo de 4096."
mountpoint -q "$MNT" || die "$MNT no es un punto de montaje."
SRC_DEV="$(findmnt -no SOURCE -T "$MNT")"
case "$SRC_DEV" in /dev/mmcblk*) ;; *) die "$MNT no es un mmcblk." ;; esac
[ -w "$MNT" ] || die "$MNT no es escribible."
[ -e "$FILE" ] && die "ya existe $FILE (de una prueba fallida: se conserva para analizarla); borralo a mano si ya no hace falta."
[ -r "$REF" ] && [ -f "$REFF" ] || die "falta la referencia de lectura ($REF y $REFF): ejecuta './dma2_lectura.sh crear' con dma_mode=0."
[ "$(p use_dma)" = 1 ] || die "use_dma=$(p use_dma): las escrituras por DMA exigen use_dma=1."
[ "$(p dma_mode)" = 2 ] || die "dma_mode=$(p dma_mode): esto prueba dma_mode=2."
[ "$(p dma_mode2_writes)" = Y ] || die "dma_mode2_writes=$(p dma_mode2_writes): carga con dma_mode2_writes=1."
LIBRE=$(df --output=avail -B1 "$MNT" | tail -1)
[ "$LIBRE" -gt $((SIZE + SIZE / 5 + 1048576)) ] || die "poco espacio libre ($LIBRE B)."
NAMES="$(grep -o 'NAMES="[^"]*"' "$DIR/bench.sh" | head -1 | sed 's/NAMES="//;s/"//')"
snap() { local n; for n in $NAMES; do echo -n "$(cat "$PAR/stat_$n" 2>/dev/null || echo 0) "; done; echo; }
STATS=0; [ "$(p pio_stats)" = Y ] && STATS=1
TM=0; [ "$(p dma_timing)" = Y ] && TM=1
BUS_MHZ="${BUS_MHZ:-208}"; BUS_BITS="${BUS_BITS:-4}"
for f in informe informe_dma informe_tm informe_bytes_req; do eval "$(sed -n "/^$f() {/,/^}/p" "$DIR/bench.sh")"; done
ahora_us() { T="${EPOCHREALTIME/[.,]/}"; [[ "$T" =~ ^[0-9]+$ ]] || T=$(( $(date +%s%N) / 1000 )); T=$((10#$T)); }
mbs() { awk -v b="$1" -v us="$2" 'BEGIN{ if(us<=0) us=1; printf "%.2f", b/us }'; }
TMP="$(mktemp)"; trap 'rm -f "$TMP"' EXIT
echo "=== dma2_escritura $(date -Is) kernel $(uname -r) ==="
echo "alcor: use_dma=$(p use_dma) dma_mode=$(p dma_mode) dma_seg_max_pages=$(p dma_seg_max_pages) dma_mode2_writes=$(p dma_mode2_writes) pio_stats=$(p pio_stats) dma_timing=$(p dma_timing) max_blk_count=$(p max_blk_count) uhs=$(p uhs)"
echo "tarjeta $SRC_DEV en $MNT; fichero de prueba $FILE ($SIZE B)"

# 1. la lectura de esta configuracion debe reproducir la referencia
H0="$(cut -d' ' -f1 "$REF")"
HR="$(dd if="$REFF" bs=4M iflag=direct status=none 2>/dev/null | sha256sum | cut -d' ' -f1)"
[ "$HR" = "$H0" ] || { echo "*** la referencia leida con esta configuracion NO coincide (esperado $H0, leido $HR): no se escribe nada ***"; echo "RESULTADO: FALLO (lectura)"; exit 1; }
echo "referencia de lectura OK en esta configuracion"
[ -e "$DIR/ABORTADO-REQUIERE-APAGADO.txt" ] && die "el vigilante creo ABORTADO-REQUIERE-APAGADO.txt: paro."

# 2. escritura
head -c "$SIZE" /dev/urandom > "$TMP" || die "no puedo generar datos"
HW="$(sha256sum "$TMP" | cut -d' ' -f1)"
dd if="$REFF" of=/dev/null bs=1M count=1 iflag=direct status=none 2>/dev/null   # calentar: el primer hueco medido no debe incluir el urandom ni el hash
s0="$(snap)"; ahora_us; t0=$T
if ! dd if="$TMP" of="$FILE" bs=4M oflag=direct conv=fsync status=none 2>/dev/null; then
    echo "*** dd de escritura fallo; $FILE se conserva ***"; echo "RESULTADO: FALLO (escritura)"; exit 1
fi
sync -f "$MNT" 2>/dev/null || sync
ahora_us; t1=$T; s1="$(snap)"; us=$((t1 - t0))
echo "--- escritura: $(mbs "$SIZE" "$us") MB/s ($((us / 1000)) ms) ---"
informe escritura "$s0" "$s1" "$us"; informe_dma escritura "$s0" "$s1"; informe_bytes_req escritura "$s0" "$s1"; informe_tm escritura "$s0" "$s1" "$us"
[ -e "$DIR/ABORTADO-REQUIERE-APAGADO.txt" ] && { echo "*** el vigilante salto durante la escritura; $FILE se conserva ***"; echo "RESULTADO: FALLO (vigilante)"; exit 1; }

# 3. relectura sin cache
if [ "$REMOUNT" = 1 ]; then
    if command -v udisksctl > /dev/null; then
        udisksctl unmount -b "$SRC_DEV" > /dev/null && udisksctl mount -b "$SRC_DEV" > /dev/null || die "no pude desmontar/montar con udisksctl (el fichero se conserva)."
        MNT="$(findmnt -no TARGET "$SRC_DEV")"; FILE="$MNT/.dma2-wtest.bin"
        echo "remontado en $MNT"
    else
        echo "AVISO: REMOUNT=1 pero no hay udisksctl; se relee solo con O_DIRECT."
    fi
fi
ST="$(stat -c %s "$FILE" 2>/dev/null || echo 0)"
[ "$ST" = "$SIZE" ] || { echo "*** tamano en la tarjeta $ST != $SIZE; $FILE se conserva ***"; echo "RESULTADO: FALLO (tamano)"; exit 1; }
s0="$(snap)"; ahora_us; t0=$T
HB="$(dd if="$FILE" bs=4M iflag=direct status=none 2>/dev/null | sha256sum | cut -d' ' -f1)"
ahora_us; t1=$T; s1="$(snap)"; us=$((t1 - t0))
echo "--- relectura de verificacion (con hash): $(mbs "$SIZE" "$us") MB/s ---"
informe_dma lectura "$s0" "$s1"
if [ "$HB" != "$HW" ]; then
    echo "*** SHA256 DISTINTO ***  escrito $HW  leido $HB"
    echo "archivo conservado en la tarjeta: $FILE (original local: $TMP se borra al salir; guardalo: cp antes si hace falta)"
    trap - EXIT
    echo "RESULTADO: FALLO (datos distintos; copia local en $TMP)"; exit 1
fi
echo "sha256 OK"
rm -f "$FILE"; sync -f "$MNT" 2>/dev/null || sync
if J="$(journalctl -k --since "-3min" --no-pager -o short-monotonic 2>/dev/null)" && [ -n "$J" ]; then
    echo "journal (ultimos 3 min) con AER/DPC/TLP/DMAR/anomalia: $(echo "$J" | grep -Eci 'AER:|DPC|MalfTLP|DMAR.*fault|IO_PAGE_FAULT|alcor-fix: dma_mode=2: anomalia|alcor-fix: DMA: (puntero|contador|el chip)')"
else
    echo "(journalctl no legible sin sudo: lo mira el vigilante)"
fi
echo "RESULTADO: escritura correcta con dma_mode=2 dma_seg_max_pages=$(p dma_seg_max_pages)"
