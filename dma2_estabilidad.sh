#!/usr/bin/env bash
# Prueba de estabilidad de dma_mode=2 (N=256, lecturas y escrituras). NO necesita sudo.
#   ./dma2_estabilidad.sh escribir [punto_de_montaje]   copia ~/Documents/sd + 1 GB aleatorio y lo verifica
#   ./dma2_estabilidad.sh verificar [punto_de_montaje]  vuelve a verificar lo escrito (tras reinsertar la tarjeta, suspender...)
#   ./dma2_estabilidad.sh limpiar [punto_de_montaje]    borra SOLO lo que creo este script (si la verificacion fue correcta)
# Crea unicamente el directorio .dma2-estab/ en la tarjeta (se niega a empezar si ya existe) y el manifiesto
# logs/dma2-estab.manifest (logs/ no se sube). Nunca toca otros ficheros de la tarjeta.
# Variables: SRC (def. ~/Documents/sd), GB_MIB (def. 1024), REMOUNT=0 para no desmontar/montar (se lee con O_DIRECT).
set -u
export LC_ALL=C
DIR="$(dirname "$(readlink -f "$0")")"
MODO="${1:-}"; MNT="${2:-/run/media/$USER/SDCARD}"
SRC="${SRC:-$HOME/Documents/sd}"; GB_MIB="${GB_MIB:-1024}"; REMOUNT="${REMOUNT:-1}"
PAR=/sys/module/alcor/parameters; BASE="$MNT/.dma2-estab"; MAN="$DIR/logs/dma2-estab.manifest"
die() { echo "ERROR: $*" >&2; echo "RESULTADO: NO EJECUTADO"; exit 2; }
p() { cat "$PAR/$1" 2>/dev/null || echo "?"; }
[ -e "$DIR/ABORTADO-REQUIERE-APAGADO.txt" ] && die "existe ABORTADO-REQUIERE-APAGADO.txt: apagado completo primero."
case "$MODO" in escribir|verificar|limpiar) ;; *) die "uso: $0 escribir|verificar|limpiar [punto_de_montaje]" ;; esac
mountpoint -q "$MNT" || die "$MNT no es un punto de montaje."
DEV="$(findmnt -no SOURCE -T "$MNT")"; case "$DEV" in /dev/mmcblk*) ;; *) die "$MNT no es un mmcblk." ;; esac
[ -w "$MNT" ] || die "$MNT no es escribible."
mkdir -p "$DIR/logs"
estado() {
    echo "alcor: use_dma=$(p use_dma) dma_mode=$(p dma_mode) dma_seg_max_pages=$(p dma_seg_max_pages) dma_mode2_writes=$(p dma_mode2_writes) uhs=$(p uhs) max_blk_count=$(p max_blk_count)"
    [ "$(p use_dma)" = 1 ] && [ "$(p dma_mode)" = 2 ] && [ "$(p dma_mode2_writes)" = Y ] && [ "$(p dma_seg_max_pages)" -ge 256 ] 2>/dev/null \
        || { echo "AVISO: no es la configuracion de la prueba (use_dma=1 dma_mode=2 dma_seg_max_pages=256 dma_mode2_writes=1): los resultados no valen como prueba de dma_mode=2 N=256."; [ "${FORZAR:-0}" = 1 ] || die "ponla (probar.sh) o FORZAR=1."; }
}
remontar() {   # desmonta y vuelve a montar con udisksctl (vacia la cache de paginas sin sudo); si no, se leera con O_DIRECT
    DIRECT=1
    [ "$REMOUNT" = 1 ] && command -v udisksctl > /dev/null || { echo "(sin remontar: se lee con O_DIRECT)"; return 0; }
    sync -f "$MNT" 2>/dev/null || sync
    if udisksctl unmount -b "$DEV" > /dev/null && udisksctl mount -b "$DEV" > /dev/null; then
        MNT="$(findmnt -no TARGET "$DEV")"; BASE="$MNT/.dma2-estab"; DIRECT=0; echo "remontado en $MNT"
    else
        MNT="$(findmnt -no TARGET "$DEV" 2>/dev/null || echo "$MNT")"; BASE="$MNT/.dma2-estab"
        echo "AVISO: no pude remontar (¿aun montado?): se lee con O_DIRECT"
    fi
}
sha_de() {     # sha256 de un fichero de la tarjeta, sin cache: O_DIRECT, o lectura normal si ya se remonto
    if [ "$DIRECT" = 1 ]; then dd if="$1" bs=4M iflag=direct status=none 2>/dev/null | sha256sum | cut -d' ' -f1
    else sha256sum < "$1" | cut -d' ' -f1; fi
}
verificar() {  # compara todo lo del manifiesto con la tarjeta; imprime fallos
    local mal=0 n=0 tipo h ruta esp got
    while read -r tipo h ruta; do
        [ -e "$DIR/ABORTADO-REQUIERE-APAGADO.txt" ] && { echo "*** vigilante: paro ***"; return 1; }
        if [ ! -e "$BASE/$ruta" ]; then echo "FALTA: $ruta"; mal=$((mal + 1)); continue; fi
        got="$(sha_de "$BASE/$ruta")"; n=$((n + 1))
        if [ "$got" != "$h" ]; then echo "*** DISTINTO: $ruta (esperado $h, leido $got)"; mal=$((mal + 1)); fi
    done < "$MAN"
    echo "verificados $n ficheros; fallos: $mal"
    [ "$mal" = 0 ]
}
fin() { echo "journal (si es legible) con AER/DPC/TLP/DMAR/anomalia ultimos 20 min: $(journalctl -k --since '-20min' --no-pager 2>/dev/null | grep -Eci 'AER:|DPC|MalfTLP|DMAR.*fault|IO_PAGE_FAULT|dma_mode=2: anomalia|alcor-fix: DMA: (puntero|contador|el chip)')"; }

echo "=== dma2_estabilidad $MODO $(date -Is) kernel $(uname -r) ==="
case "$MODO" in
escribir)
    estado
    [ -d "$SRC" ] || die "no existe $SRC"
    [ -e "$BASE" ] && die "ya existe $BASE (de una prueba anterior): 'limpiar' tras verificar, o borralo a mano."
    NB=$(du -sb "$SRC" | cut -f1); NF=$(find "$SRC" -type f | wc -l)
    LIBRE=$(df --output=avail -B1 "$MNT" | tail -1)
    NEED=$((NB + GB_MIB * 1048576 + 200 * 1048576))
    [ "$LIBRE" -gt "$NEED" ] || die "espacio libre $LIBRE B < necesario $NEED B."
    echo "origen $SRC: $NF ficheros, $NB B; ademas $GB_MIB MiB aleatorios; tarjeta $DEV en $MNT"
    : > "$MAN"; DIRECT=1
    mkdir "$BASE" || die "no pude crear $BASE"
    # A. copia del arbol (cp: nombres no validos en FAT/exFAT fallaran: no es un fallo del driver, se anotan y se saltan)
    echo "--- A. copia de $SRC ---"
    FALLOS_CP=0
    while IFS= read -r -d '' f; do
        rel="${f#"$SRC"/}"; mkdir -p "$BASE/copia/$(dirname "$rel")" 2>/dev/null
        if cp --no-preserve=mode,ownership,timestamps "$f" "$BASE/copia/$rel" 2>/dev/null; then
            echo "copia $(sha256sum < "$f" | cut -d' ' -f1) copia/$rel" >> "$MAN"
        else echo "cp fallo (¿nombre no valido en el sistema de ficheros?): $rel"; FALLOS_CP=$((FALLOS_CP + 1)); rm -f "$BASE/copia/$rel"; fi
        [ -e "$DIR/ABORTADO-REQUIERE-APAGADO.txt" ] && die "el vigilante creo ABORTADO-REQUIERE-APAGADO.txt: paro."
    done < <(find "$SRC" -type f -print0)
    sync -f "$MNT" 2>/dev/null || sync
    echo "copia hecha; cp fallidos (no cuentan como error del driver): $FALLOS_CP"
    # B. 1 GB aleatorio, hash al vuelo (no hace falta espacio local)
    echo "--- B. $GB_MIB MiB aleatorios ---"
    HF="$(mktemp)"; trap 'rm -f "$HF"' EXIT
    t0=$(date +%s.%N)
    head -c $((GB_MIB * 1048576)) /dev/urandom | tee >(sha256sum | cut -d' ' -f1 > "$HF") | dd of="$BASE/grande.bin" bs=4M iflag=fullblock oflag=direct conv=fsync status=none 2>/dev/null
    RC=$?; for _ in $(seq 1 50); do [ -s "$HF" ] && break; sleep 0.2; done; t1=$(date +%s.%N)
    [ "$RC" = 0 ] || { echo "*** dd fallo (rc=$RC); lo escrito se conserva ***"; echo "RESULTADO: FALLO (escritura)"; exit 1; }
    echo "grande $(cat "$HF") grande.bin" >> "$MAN"
    echo "escrito en $(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.1f s = %.1f MB/s", b-a, '"$GB_MIB"'*1.048576/(b-a)}')"
    sync -f "$MNT" 2>/dev/null || sync
    # C. releer todo sin cache
    echo "--- C. verificacion (tras remontar) ---"
    remontar
    if verificar; then
        echo "diff -r de la copia (solo lectura):"
        if diff -rq "$SRC" "$BASE/copia" 2>&1 | grep -v "^Only in $SRC" | head -20 | grep . ; then echo "(diferencias arriba: los 'Only in' del origen son los ficheros que cp no pudo copiar)"; else echo "diff -r: sin diferencias"; fi
        fin; echo "RESULTADO: escritura y verificacion CORRECTAS. Siguiente: reinsercion y suspender (docs/escalera-dma-mode2.md, parte 7), luego './dma2_estabilidad.sh verificar'."
    else
        fin; echo "RESULTADO: FALLO DE DATOS. No borres nada de la tarjeta ni $MAN; pasame la salida."; exit 1
    fi ;;
verificar)
    [ -s "$MAN" ] || die "no hay manifiesto ($MAN): ¿se ejecuto 'escribir'?"
    [ -d "$BASE" ] || die "no existe $BASE en $MNT (¿otra tarjeta?)."
    estado; remontar
    if verificar; then fin; echo "RESULTADO: verificacion CORRECTA"; else fin; echo "RESULTADO: FALLO DE DATOS"; exit 1; fi ;;
limpiar)
    [ -d "$BASE" ] || die "no existe $BASE."
    [ -s "$MAN" ] || die "sin manifiesto: no borro nada."
    DIRECT=1; remontar
    verificar || die "la verificacion falla: no se borra nada (se conserva para analizarlo)."
    rm -rf "$BASE"; sync -f "$MNT" 2>/dev/null || sync; mv "$MAN" "$MAN.hecho"; echo "RESULTADO: borrado $BASE" ;;
esac
