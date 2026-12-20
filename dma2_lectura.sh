#!/usr/bin/env bash
# Lectura verificada para la escalera de dma_mode=2 (docs/escalera-dma-mode2.md). NO necesita sudo y NO escribe en
# la tarjeta salvo en "crear".
#   ./dma2_lectura.sh crear [punto_de_montaje]   con el modulo cargado en dma_mode=0: escribe un fichero aleatorio
#        de 100 MiB en la tarjeta (dd oflag=direct conv=fsync), lo relee y guarda su sha256 en logs/dma2-ref.sha256.
#   ./dma2_lectura.sh leer  [punto_de_montaje]   (REPS=2 veces) lee ese fichero con iflag=direct: una pasada SIN hash (dd a /dev/null: velocidad
#        real; aqui salen los tiempos) y otra con sha256 contra el de referencia (la comparable con bench.sh); muestra tramos, segmentos DMA, IRQ y (con dma_timing=1) los tiempos por pagina.
# Aborta si existe ABORTADO-REQUIERE-APAGADO.txt, si la tarjeta no esta montada o si los parametros no son los esperados.
set -u
export LC_ALL=C
DIR="$(dirname "$(readlink -f "$0")")"
ACC="${1:-}"; MNT="${2:-/run/media/$USER/SDCARD}"
PAR=/sys/module/alcor/parameters
REF="$DIR/logs/dma2-ref.sha256"
FILE="$MNT/.dma2-ref.bin"
SIZE=104857600
REPS="${REPS:-2}"
die() { echo "ERROR: $*" >&2; echo "RESULTADO: NO EJECUTADO"; exit 2; }
p() { cat "$PAR/$1" 2>/dev/null || echo "?"; }
[ -e "$DIR/ABORTADO-REQUIERE-APAGADO.txt" ] && die "existe ABORTADO-REQUIERE-APAGADO.txt: apagado completo primero."
case "$ACC" in crear|leer) ;; *) die "uso: $0 crear|leer [punto_de_montaje]" ;; esac
mountpoint -q "$MNT" || die "$MNT no es un punto de montaje."
case "$(findmnt -no SOURCE -T "$MNT")" in /dev/mmcblk*) ;; *) die "$MNT no es un mmcblk." ;; esac
mkdir -p "$DIR/logs"
[ "$(p use_dma)" = 1 ] || [ "$(p use_dma)" = 2 ] || die "use_dma=$(p use_dma): el modulo cargado no hace DMA."
ahora_us() { T="${EPOCHREALTIME/[.,]/}"; [[ "$T" =~ ^[0-9]+$ ]] || T=$(( $(date +%s%N) / 1000 )); T=$((10#$T)); }

if [ "$ACC" = crear ]; then
    [ "$(p dma_mode)" = 0 ] || die "crear exige dma_mode=0 (ahora $(p dma_mode)): el fichero de referencia debe escribirse en modo 0."
    TMP="$(mktemp)"; trap 'rm -f "$TMP"' EXIT
    head -c "$SIZE" /dev/urandom > "$TMP" || die "no puedo generar datos"
    H0="$(sha256sum "$TMP" | cut -d' ' -f1)"
    dd if="$TMP" of="$FILE" bs=4M oflag=direct conv=fsync status=none || die "fallo la escritura"
    sync -f "$MNT" 2>/dev/null || sync
    H1="$(dd if="$FILE" bs=4M iflag=direct status=none | sha256sum | cut -d' ' -f1)"
    [ "$H0" = "$H1" ] || die "el fichero escrito en modo 0 no se relee igual (sha $H0 / $H1): NO sigas con dma_mode=2."
    echo "$H0  $SIZE  $(date -Is)  dma_mode=0" > "$REF"
    echo "Referencia creada: $FILE ($SIZE B), sha256 $H0 -> $REF"
    echo "RESULTADO: referencia OK"; exit 0
fi

# ---- leer ----
[ -r "$REF" ] || die "falta $REF: ejecuta primero './dma2_lectura.sh crear' con dma_mode=0."
[ -f "$FILE" ] || die "falta $FILE en la tarjeta."
H0="$(cut -d' ' -f1 "$REF")"
echo "=== dma2_lectura $(date -Is) kernel $(uname -r) ==="
echo "alcor: use_dma=$(p use_dma) dma_mode=$(p dma_mode) dma_seg_max_pages=$(p dma_seg_max_pages) dma_mode2_writes=$(p dma_mode2_writes) pio_stats=$(p pio_stats) dma_timing=$(p dma_timing) max_blk_count=$(p max_blk_count) uhs=$(p uhs)"
[ "$(p dma_mode)" = 2 ] || echo "AVISO: dma_mode=$(p dma_mode): esto es una lectura en modo 0 (referencia de velocidad), no una prueba de tramos."
NAMES="$(grep -o 'NAMES="[^"]*"' "$DIR/bench.sh" | head -1 | sed 's/NAMES="//;s/"//')"
snap() { local n; for n in $NAMES; do echo -n "$(cat "$PAR/stat_$n" 2>/dev/null || echo 0) "; done; echo; }
STATS=0; [ "$(p pio_stats)" = Y ] && STATS=1
TM=0; [ "$(p dma_timing)" = Y ] && TM=1
BUS_MHZ="${BUS_MHZ:-208}"; BUS_BITS="${BUS_BITS:-4}"
for f in informe informe_dma informe_tm informe_bytes_req; do eval "$(sed -n "/^$f() {/,/^}/p" "$DIR/bench.sh")"; done
mbs() { awk -v b="$1" -v us="$2" 'BEGIN{ if(us<=0) us=1; printf "%.2f", b/us }'; }
FALLO=0
# Coste del hash en esta CPU (sha256sum de un fichero local de la misma longitud): en "dd | sha256sum" dd no empieza la
# siguiente lectura de 4 MiB hasta que el hash ha consumido la anterior, asi que ese tiempo se suma al de la tarjeta.
TMPH="$(mktemp)"; trap 'rm -f "$TMPH"' EXIT
head -c "$SIZE" /dev/zero > "$TMPH"
ahora_us; h0=$T; sha256sum "$TMPH" > /dev/null; ahora_us; HUS=$((T - h0))
echo "coste del hash de $SIZE B en esta CPU: $((HUS / 1000)) ms (si la lectura se mide con hash, se resta de la velocidad real)"
for r in $(seq 1 "$REPS"); do
    [ -e "$DIR/ABORTADO-REQUIERE-APAGADO.txt" ] && die "el vigilante creo ABORTADO-REQUIERE-APAGADO.txt: paro."
    # pasada A: velocidad SIN hash (dd a /dev/null, O_DIRECT); aqui se miden las estadisticas
    dd if="$FILE" of=/dev/null bs=1M count=1 iflag=direct status=none 2>/dev/null   # calentar: el primer hueco no debe incluir el hash anterior
    s0="$(snap)"; ahora_us; t0=$T
    dd if="$FILE" of=/dev/null bs=4M iflag=direct status=none 2>/dev/null || { echo "    *** dd fallo ***"; FALLO=1; break; }
    ahora_us; t1=$T; s1="$(snap)"
    us=$((t1 - t0))
    echo "--- lectura $r, sin hash: $(mbs "$SIZE" "$us") MB/s ($((us / 1000)) ms) ---"
    informe lectura "$s0" "$s1" "$us"; informe_dma lectura "$s0" "$s1"; informe_bytes_req lectura "$s0" "$s1"; informe_tm lectura "$s0" "$s1" "$us"
    # pasada B: verificacion por hash (esta es la lectura comparable con bench.sh)
    ahora_us; t0=$T
    H1="$(dd if="$FILE" bs=4M iflag=direct status=none 2>/dev/null | sha256sum | cut -d' ' -f1)"
    ahora_us; t1=$T
    us=$((t1 - t0))
    echo "--- lectura $r, con hash (como bench.sh): $(mbs "$SIZE" "$us") MB/s ($((us / 1000)) ms) ---"
    if [ "$H1" = "$H0" ]; then echo "    sha256 OK"; else echo "    *** SHA256 DISTINTO ***  esperado $H0  leido $H1"; FALLO=1; break; fi
done
if J="$(journalctl -k --since "-2min" --no-pager -o short-monotonic 2>/dev/null)" && [ -n "$J" ]; then
    echo "journal (ultimos 2 min) con AER/DPC/TLP/DMAR/anomalia: $(echo "$J" | grep -Eci 'AER:|DPC|MalfTLP|DMAR.*fault|IO_PAGE_FAULT|alcor-fix: dma_mode=2: anomalia|alcor-fix: DMA: (puntero|contador|el chip)' )"
else
    echo "(journalctl no legible sin sudo: el vigilante en la otra terminal es el que lo mira)"
fi
if [ "$FALLO" = 1 ]; then echo "RESULTADO: FALLO"; exit 1; fi
echo "RESULTADO: lecturas correctas ($REPS) con dma_mode=$(p dma_mode) dma_seg_max_pages=$(p dma_seg_max_pages)"
