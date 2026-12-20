#!/usr/bin/env bash
# bench.sh: velocidad e integridad de la tarjeta montada (NO necesita sudo).
#
# Uso:   ./bench.sh [punto_de_montaje]        (def.: el unico mmcblk montado, o /run/media/$USER/SDCARD)
#   SIZES="4096 1048576 104857600"  tamanos en bytes (multiplos de 4096; def. 4 KB, 1 MB, 100 MB)
#   REPS=1                          repeticiones por tamano (cada una con datos aleatorios nuevos)
#   BENCH_FORCE=1                   permitir un punto de montaje que no sea mmcblk (solo para probar el script)
#
# Por cada tamano y repeticion:
#   1. genera un archivo aleatorio LOCAL (en un directorio temporal) y su sha256,
#   2. lo escribe en la tarjeta con dd bs<=4M oflag=direct conv=fsync (tiempo = escritura real),
#   3. lo relee de la tarjeta con dd iflag=direct (no pasa por la cache de paginas) y calcula su sha256
#      en la misma pasada (el tiempo de lectura incluye ese hash, que es mucho mas rapido que la tarjeta),
#   4. compara: SE DETIENE AL PRIMER HASH DISTINTO (conserva el archivo malo en la tarjeta para analizarlo).
# Si el modulo alcor se cargo con pio_stats=1 (probar.sh: PARAMS_ALCOR="pio_stats=1 ..."), muestra tambien
# los contadores de /sys/module/alcor/parameters/stat_* de cada fase.
# Si ademas se cargo con dma_timing=1, desglosa cada fase DMA en tiempo de bus/IRQ por pagina, re-armado por
# software, espera de busy y huecos entre peticiones (ver NOTAS.md 10.4):
#   sudo PARAMS_ALCOR="use_dma=1 max_blk_count=2048 uhs=104 pio_stats=1 dma_timing=1" ./probar.sh
#   BUS_MHZ=208 BUS_BITS=4              reloj y ancho del bus para el tiempo ideal por pagina (def. 208 y 4;
#                                       si /sys/kernel/debug/mmc*/ios es legible se usa su reloj)
set -u
# Con LC_NUMERIC=es_* EPOCHREALTIME y awk usan coma decimal y la aritmetica se rompe.
export LC_ALL=C

# punto_montaje_tarjeta: punto de montaje del mmcblk montado (con o sin particiones: /dev/mmcblk0 o /dev/mmcblk0p1), cualquiera que
# sea la etiqueta del sistema de archivos. Imprime uno; si no hay ninguno, el valor por defecto de siempre; si hay varios, ERROR.
punto_montaje_tarjeta() {
    local l n
    l="$(findmnt -rn -o SOURCE,TARGET 2>/dev/null | awk '$1 ~ /^\/dev\/mmcblk[0-9]+(p[0-9]+)?$/ {print $2}' | sort -u)"
    n="$(printf '%s' "$l" | grep -c .)"
    if [ "$n" -eq 1 ]; then printf '%b\n' "$l"
    elif [ "$n" -eq 0 ]; then echo "/run/media/$USER/SDCARD"
    else echo "ERROR: hay $n tarjetas/particiones mmcblk montadas ($(printf '%s' "$l" | tr '\n' ' ')): pasa el punto de montaje como argumento" >&2; return 1
    fi
}
MNT="${1:-$(punto_montaje_tarjeta)}" || exit 2
SIZES="${SIZES:-4096 1048576 104857600}"
REPS="${REPS:-1}"
BENCH_FORCE="${BENCH_FORCE:-0}"
PAR=/sys/module/alcor/parameters
TMPD=""
FALLO=0
INICIO="$(date '+%Y-%m-%d %H:%M:%S')"

die() { echo "ERROR: $*" >&2; echo "RESULTADO: FALLO (no se pudo completar la prueba)"; exit 2; }

# Tiempo en microsegundos enteros -> variable global T (sin subshell). Acepta el
# separador decimal '.' o ',' y, si aun asi no es un entero, recurre a date +%s%N.
ahora_us() {
    T="${EPOCHREALTIME/[.,]/}"
    [[ "$T" =~ ^[0-9]+$ ]] || T=$(( $(date +%s%N) / 1000 ))
    T=$((10#$T))
}
cleanup() { [ -n "$TMPD" ] && rm -rf "$TMPD"; }
trap cleanup EXIT

# ---- comprobaciones previas ----
[ "$BENCH_FORCE" = 1 ] || mountpoint -q "$MNT" || die "$MNT no es un punto de montaje (tarjeta sin montar)."
[ -d "$MNT" ] || die "$MNT no existe"
SRC_DEV="$(findmnt -no SOURCE -T "$MNT" 2>/dev/null)"
FSTYPE="$(findmnt -no FSTYPE -T "$MNT" 2>/dev/null)"
case "$SRC_DEV" in
    /dev/mmcblk*) ;;
    *) [ "$BENCH_FORCE" = 1 ] || die "$MNT es $SRC_DEV, no un mmcblk (BENCH_FORCE=1 para forzarlo)." ;;
esac
[ -w "$MNT" ] || die "$MNT no es escribible por $USER."
MAX=0; for s in $SIZES; do [ $((s % 4096)) -eq 0 ] || die "tamano $s no multiplo de 4096"; [ "$s" -gt "$MAX" ] && MAX=$s; done
LIBRE=$(df --output=avail -B1 "$MNT" | tail -1)
[ "$LIBRE" -gt $((MAX + MAX / 5 + 1048576)) ] || die "poco espacio libre en $MNT ($LIBRE B) para $MAX B."
TMPD="$(mktemp -d)" || die "no puedo crear directorio temporal"

p() { cat "$PAR/$1" 2>/dev/null || echo "?"; }
# Modo de bus final: mensaje del nucleo ("new ultra high speed SDR50 SDXC card") y, si se puede
# leer (normalmente solo root), /sys/kernel/debug/mmc*/ios.
modo_bus() {
    echo "modo de bus (uhs=$(p uhs)):"
    journalctl -k --no-pager -o short-monotonic 2>/dev/null | grep -E 'mmc[0-9]+: new .*card|alcor-fix: UHS' | tail -n 6 | sed 's/^/    /' | grep . \
        || echo "    (journalctl no legible sin sudo: ejecuta 'journalctl -k | grep \"new .* card\"')"
    for ios in /sys/kernel/debug/mmc*/ios; do
        [ -r "$ios" ] || continue
        echo "    $ios: $(grep -E 'clock:|timing spec:|signal voltage:|bus width:' "$ios" | tr -s '\t ' ' ' | tr '\n' ';')"
    done
}
echo "=== bench.sh $(date -Is)  kernel $(uname -r) ==="
echo "tarjeta: $SRC_DEV ($FSTYPE) en $MNT; libre $((LIBRE / 1048576)) MiB"
modo_bus
# force_pio solo se consulta con use_dma=0 (alcor_pre_req y la mascara de DMA del probe): con use_dma != 0 el
# modulo lo ignora, asi que su valor por defecto (Y) no significa que se use PIO.
FP="$(p force_pio)"
case "$(p use_dma)" in
    0|"?") FP_TXT="force_pio=$FP" ;;
    *)     FP_TXT="force_pio=$FP(ignorado con use_dma=$(p use_dma))" ;;
esac
echo "alcor: version $(cat /sys/module/alcor/version 2>/dev/null || echo ?)  use_dma=$(p use_dma) $FP_TXT pio_stats=$(p pio_stats) dma_timing=$(p dma_timing) max_blk_count=$(p max_blk_count)" \
     "pwr_off_ms=$(p pwr_off_ms) pwr_settle_ms=$(p pwr_settle_ms) cmd_delay_us=$(p cmd_delay_us)"
if [ "$(p use_dma)" != 0 ] && [ "$(p use_dma)" != "?" ]; then
    if [ "$(p use_dma)" = 1 ]; then DMA_TXT="lecturas y escrituras por DMA"; else DMA_TXT="lecturas por DMA; las escrituras siguen por PIO"; fi
    echo "DMA: dma_solo_armado=$(p dma_solo_armado) dma_ptr_strict=$(p dma_ptr_strict) dma_sin_iommu=$(p dma_sin_iommu) ($DMA_TXT)"
    [ "$(p dma_solo_armado)" = Y ] && echo "AVISO: dma_solo_armado=Y: solo la peticion armada hace DMA; para medir la velocidad carga sin dma_solo_armado."
fi
if [ ! -d "$PAR" ] || [ ! -e "$PAR/use_dma" ]; then
    echo "AVISO: el alcor cargado no tiene use_dma/pio_stats: NO es el de src/ (¿DKMS 0.1 o del kernel?)."
    echo "       Usa probar.sh (verifica que se cargan los dos de src/) antes de medir."
fi
STATS=0; [ "$(p pio_stats)" = Y ] && STATS=1
TM=0; [ "$(p dma_timing)" = Y ] && TM=1
BUS_MHZ="${BUS_MHZ:-}"; BUS_BITS="${BUS_BITS:-4}"
if [ -z "$BUS_MHZ" ]; then
    for ios in /sys/kernel/debug/mmc*/ios; do
        [ -r "$ios" ] && BUS_MHZ="$(awk '/^clock:/{printf "%d", $2/1000000}' "$ios")"
    done
    [ -n "$BUS_MHZ" ] && [ "$BUS_MHZ" -gt 0 ] 2>/dev/null || BUS_MHZ=208
fi
[ "$STATS" = 1 ] || echo "(sin contadores: cargar alcor con pio_stats=1 para ver IRQ/tiempos por fase)"
echo "tamanos: $SIZES  repeticiones: $REPS"
echo

# ---- contadores ----
NAMES="irqs irq_ns irq_buf irq_dend irq_dmaend irq_cmd irq_wake thr_runs thr_ns rd_blocks rd_ns wr_blocks wr_ns data_reqs data_ns data_blocks dma_reqs dma_pages dma_same_addr dma_fallbacks dma_ptr_mismatch dma_cnt_mismatch dma_eio tm_reqs tm_req_ns tm_first_n tm_first_ns tm_cyc_n tm_cyc_ns tm_rearm_n tm_rearm_ns tm_dend_n tm_dend_ns tm_tail_n tm_tail_ns tm_stread_n tm_stread_ns tm_busy_n tm_busy_ns tm_c13_n tm_c13_ns tm_gap_n tm_gap_ns tm_h0 tm_h1 tm_h2 tm_h3 tm_h4 tm_h5 tm_h6 tm_h7 dma_runs dma_segs dma_seg_reqs dma_sgh0 dma_sgh1 dma_sgh2 dma_sgh3 dma_sgh4 dma_sgh5 tm_first_pg tm_cyc_pg tm_rearm_pg bnc_reqs bnc_bytes bnc_ns bnc_pio"
snap() { local n; for n in $NAMES; do echo -n "$(cat "$PAR/stat_$n" 2>/dev/null || echo 0) "; done; echo; }
# informe de una fase: $1 etiqueta, $2 snapshot antes, $3 despues, $4 us de pared
informe() {
    [ "$STATS" = 1 ] || return 0
    awk -v lab="$1" -v wall="$4" -v names="$NAMES" -v a="$2" -v b="$3" 'BEGIN{
        n=split(names,N," "); split(a,A," "); split(b,B," ");
        for(i=1;i<=n;i++) d[N[i]]=B[i]-A[i];
        blk=d["data_blocks"]; if(blk==0) blk=d["rd_blocks"]+d["wr_blocks"];   # bloques de 512 B de TODAS las peticiones (PIO y DMA)
        printf "    [%s] bloques=%d  reqs=%d (dma %d, %d paginas, misma-dir %d)\n", lab, blk, d["data_reqs"], d["dma_reqs"], d["dma_pages"], d["dma_same_addr"];
        if (d["irqs"]>0 && blk>0) printf "    [%s] IRQ=%d (%.2f/bloque: buf %d, data_end %d, dma_end %d, cmd %d; hilo %d)\n", lab, d["irqs"], d["irqs"]/blk, d["irq_buf"], d["irq_dend"], d["irq_dmaend"], d["irq_cmd"], d["irq_wake"];
        if (blk>0) {
            if (d["rd_blocks"]>0) printf "    [%s] ioread32_rep: %.1f us/bloque (%.1f%% del tiempo de pared)\n", lab, d["rd_ns"]/d["rd_blocks"]/1000, 100*d["rd_ns"]/1000/wall;
            if (d["wr_blocks"]>0) printf "    [%s] iowrite32_rep: %.1f us/bloque (%.1f%% del tiempo de pared)\n", lab, d["wr_ns"]/d["wr_blocks"]/1000, 100*d["wr_ns"]/1000/wall;
            printf "    [%s] handler IRQ: %.1f us/bloque; hilo: %.1f us/bloque; peticion (cmd->fin datos): %.1f us/bloque; pared total: %.1f us/bloque\n", lab, d["irq_ns"]/blk/1000, d["thr_ns"]/blk/1000, d["data_ns"]/blk/1000, wall/blk;
        }
    }'
}

# contadores DMA (siempre activos, no dependen de pio_stats): $1 etiqueta, $2 snapshot antes, $3 despues
# Con use_dma != 0 se imprime siempre (tambien "0 reqs": esa fase fue por PIO).
informe_dma() {
    awk -v lab="$1" -v names="$NAMES" -v a="$2" -v b="$3" -v ud="$(p use_dma)" -v dm="$(p dma_mode)" 'BEGIN{
        n=split(names,N," "); split(a,A," "); split(b,B," ");
        for(i=1;i<=n;i++) d[N[i]]=B[i]-A[i];
        if ((ud!="0" && ud!="?") || d["dma_reqs"]>0 || d["dma_pages"]>0 || d["dma_fallbacks"]>0 || d["dma_ptr_mismatch"]>0 || d["dma_cnt_mismatch"]>0 || d["dma_eio"]>0)
            printf "    [%s] DMA: %d reqs, %d paginas, fallbacks a PIO %d, puntero!=esperado %d, contador!=escrito %d, EIO %d%s\n", lab, d["dma_reqs"], d["dma_pages"], d["dma_fallbacks"], d["dma_ptr_mismatch"], d["dma_cnt_mismatch"], d["dma_eio"], (d["dma_ptr_mismatch"]+d["dma_cnt_mismatch"]+d["dma_eio"]>0 ? "   <-- REVISAR" : "");
        if (d["dma_runs"]>0 && d["dma_reqs"]>0) {
            printf "    [%s] tramos: %d (%.1f por peticion, %.1f paginas por tramo; IRQ DMA_END %d = %.1f por peticion)\n", lab, d["dma_runs"], d["dma_runs"]/d["dma_reqs"], d["dma_pages"]/d["dma_runs"], d["irq_dmaend"], d["irq_dmaend"]/d["dma_reqs"];
            if (d["dma_seg_reqs"]>0) printf "    [%s] segmentos DMA mapeados: %.1f por peticion (el IOMMU %s); longitud en paginas: 1: %d | 2-3: %d | 4-15: %d | 16-63: %d | 64-255: %d | >=256: %d\n", lab, d["dma_segs"]/d["dma_seg_reqs"], (dm!="2" ? (d["dma_segs"]/d["dma_seg_reqs"] < d["dma_pages"]/d["dma_reqs"] ? "fusiona" : "no fusiona: con dma_mode=" dm " el driver limita el segmento a 4 KiB a proposito") : (d["dma_segs"]/d["dma_seg_reqs"] < d["dma_pages"]/d["dma_reqs"] ? "fusiona" : "NO FUSIONA: dma_mode=2 no sirve asi")), d["dma_sgh0"], d["dma_sgh1"], d["dma_sgh2"], d["dma_sgh3"], d["dma_sgh4"], d["dma_sgh5"];
        }
    }'
}

# dma_timing=1: desglose de una fase DMA. $1 etiqueta, $2 snapshot antes, $3 despues, $4 us de pared.
# Por pagina de 4 KiB el motor pasa por: armada -> (bus + tarjeta + latencia de la IRQ) -> entrada de la IRQ ->
# (software: lectura de INT_STATUS, comprobaciones, escrituras de armado) -> pagina siguiente armada. El chip
# esta parado desde que acaba la pagina hasta el re-armado, asi que el periodo por pagina es ciclo + re-armado.
informe_tm() {
    [ "$TM" = 1 ] || return 0
    awk -v lab="$1" -v names="$NAMES" -v a="$2" -v b="$3" -v wall="$4" -v mhz="$BUS_MHZ" -v bits="$BUS_BITS" 'function us(ns,n){ return n>0 ? ns/n/1000 : 0 }
    BEGIN{
        n=split(names,N," "); split(a,A," "); split(b,B," ");
        for(i=1;i<=n;i++) d[N[i]]=B[i]-A[i];
        if (d["tm_reqs"]==0) { printf "    [%s] dma_timing: sin peticiones DMA en esta fase\n", lab; exit }
        ideal = 4096/(mhz*bits/8);      # us por pagina a mhz MHz con bits lineas (sin CRC ni pausas)
        cyc=us(d["tm_cyc_ns"],d["tm_cyc_pg"]>0 ? d["tm_cyc_pg"] : d["tm_cyc_n"]); rea=us(d["tm_rearm_ns"],d["tm_rearm_pg"]>0 ? d["tm_rearm_pg"] : d["tm_rearm_n"]);
        ppt = (d["tm_cyc_n"]>0 && d["tm_cyc_pg"]>0) ? d["tm_cyc_pg"]/d["tm_cyc_n"] : 1;
        fst=us(d["tm_first_ns"],d["tm_first_n"]); per=cyc+rea;
        printf "    [%s] TIEMPOS (dma_timing; %d peticiones, %d tramos de %.1f paginas de media; bus %d MHz x %d bits: ideal %.1f us/pagina = %.1f MB/s)\n", lab, d["tm_reqs"], d["tm_first_n"]+d["tm_cyc_n"], ppt, mhz, bits, ideal, 4096/ideal;
        printf "    [%s]   armada -> IRQ de los tramos 2..N: %.1f us POR PAGINA (bus + tarjeta + latencia IRQ; exceso sobre el ideal %.1f us)\n", lab, cyc, cyc-ideal;
        printf "    [%s]   IRQ -> tramo siguiente armado:  %.1f us POR PAGINA (%.1f us por tramo; la lectura de INT_STATUS sola: %.1f us)\n", lab, rea, us(d["tm_rearm_ns"],d["tm_rearm_n"]), us(d["tm_stread_ns"],d["tm_stread_n"]);
        if (per>0) printf "    [%s]   periodo por pagina = %.1f us -> %.1f MB/s en regimen; con re-armado 0: %.1f MB/s; con ciclo = ideal: %.1f MB/s\n", lab, per, 4096/per, (cyc>0?4096/cyc:0), 4096/(ideal+rea);
        printf "    [%s]   histograma del ciclo armada->IRQ por pagina (tramos 2..N; un tramo cuenta tantas veces como paginas): <=40us %d | <=48 %d | <=56 %d | <=64 %d | <=80 %d | <=128 %d | <=512 %d | >512us %d\n", lab, d["tm_h0"],d["tm_h1"],d["tm_h2"],d["tm_h3"],d["tm_h4"],d["tm_h5"],d["tm_h6"],d["tm_h7"];
        r=d["tm_reqs"];
        printf "    [%s]   por peticion (%.1f tramos de media): primer tramo (armada -> IRQ, incluye latencia de la tarjeta) %.1f us; ultimo DMA_END -> DATA_END %.1f us; ultimo DMA_END -> fin de datos %.1f us\n", lab, (d["tm_first_n"]+d["tm_cyc_n"])/r, fst, us(d["tm_dend_ns"],r), us(d["tm_tail_ns"],r);
        sum = d["tm_first_ns"]+d["tm_cyc_ns"]+d["tm_rearm_ns"]+d["tm_tail_ns"];
        printf "    [%s]   pared de la peticion (alcor_request -> fin) %.1f us de media: datos %.1f us (%.0f%%) + resto %.1f us (CMD18/25, respuesta, CMD12, armado inicial)\n", lab, d["tm_req_ns"]/r/1000, sum/r/1000, 100*sum/d["tm_req_ns"], (d["tm_req_ns"]-sum)/r/1000;
        if (d["tm_busy_n"]>0) printf "    [%s]   comandos R1b (CMD12 con busy): %d, espera media envio -> CMD_END %.1f us, total %.1f ms (%.1f%% de la pared); %.2f CMD12 por MB (%.1f KiB por CMD12)\n", lab, d["tm_busy_n"], us(d["tm_busy_ns"],d["tm_busy_n"]), d["tm_busy_ns"]/1e6, 100*d["tm_busy_ns"]/1000/wall, (d["dma_pages"]>0 ? d["tm_busy_n"]/(d["dma_pages"]*4096/1e6) : 0), (d["tm_busy_n"]>0 ? d["dma_pages"]*4/d["tm_busy_n"] : 0);
        if (d["tm_c13_n"]>0) printf "    [%s]   CMD13 (consulta de estado): %d, %.1f us cada uno, %.1f ms en total\n", lab, d["tm_c13_n"], us(d["tm_c13_ns"],d["tm_c13_n"]), d["tm_c13_ns"]/1e6;
        if (d["tm_gap_n"]>0) printf "    [%s]   hueco entre peticiones de datos (fin de una -> inicio de la siguiente; incluye CMD13, nucleo MMC y dd): %d, %.1f us de media, %.1f ms en total (%.1f%% de la pared)\n", lab, d["tm_gap_n"], us(d["tm_gap_ns"],d["tm_gap_n"]), d["tm_gap_ns"]/1e6, 100*d["tm_gap_ns"]/1000/wall;
        printf "    [%s]   reparto de la pared (%.0f ms): paginas en el chip %.1f ms | re-armado software %.1f ms | resto de las peticiones %.1f ms | huecos %.1f ms\n", lab, wall/1000, (d["tm_first_ns"]+d["tm_cyc_ns"]+d["tm_tail_ns"])/1e6, d["tm_rearm_ns"]/1e6, (d["tm_req_ns"]-sum)/1e6, d["tm_gap_ns"]/1e6;
        dif = (d["tm_req_ns"]+d["tm_gap_ns"])/1e6 - wall/1000;
        printf "    [%s]   cuenta: peticiones DMA %.1f + huecos %.1f = %.1f ms frente a pared %.1f ms (diferencia %+.1f ms; %s)\n", lab, d["tm_req_ns"]/1e6, d["tm_gap_ns"]/1e6, (d["tm_req_ns"]+d["tm_gap_ns"])/1e6, wall/1000, dif, (dif > 50 ? "SOBRAN ms: el primer hueco incluye tiempo anterior a la fase; los huecos de arriba estan inflados" : (dif < -50 ? "FALTAN ms: tiempo fuera de las peticiones DMA (fsync, sync, dd, peticiones PIO, huecos de mas de 1 s)" : "cuadra"));
    }'
}

# Media de bytes por peticion de una fase (para ver que las peticiones crecen con max_blk_count).
# Con DMA: paginas*4096/reqs (siempre disponible). Con pio_stats=1 tambien: data_blocks*512/data_reqs
# (todas las peticiones con datos, DMA o PIO). $1 etiqueta, $2 snapshot antes, $3 despues.
# dma_bounce: bytes copiados al/del bufer intermedio y lo que cuesta la copia. $1 etiqueta, $2/$3 snapshots, $4 us de pared.
informe_bounce() {
    awk -v lab="$1" -v names="$NAMES" -v a="$2" -v b="$3" -v wall="$4" 'BEGIN{
        n=split(names,N," "); split(a,A," "); split(b,B," ");
        for(i=1;i<=n;i++) d[N[i]]=B[i]-A[i];
        if (d["bnc_reqs"]==0 && d["bnc_pio"]==0) exit;
        mib=d["bnc_bytes"]/1048576;
        printf "    [%s] bounce: %d peticiones por el bufer, %.1f MiB copiados en %.1f ms (%.2f ms por MiB%s), %d peticiones no elegibles -> PIO\n", lab, d["bnc_reqs"], mib, d["bnc_ns"]/1e6, (mib>0 ? d["bnc_ns"]/1e6/mib : 0), (wall>0 ? sprintf("; %.1f%% de la pared", 100*d["bnc_ns"]/1000/wall) : ""), d["bnc_pio"];
    }'
}

informe_bytes_req() {
    awk -v lab="$1" -v names="$NAMES" -v a="$2" -v b="$3" 'BEGIN{
        n=split(names,N," "); split(a,A," "); split(b,B," ");
        for(i=1;i<=n;i++) d[N[i]]=B[i]-A[i];
        out="";
        if (d["data_reqs"]>0) out=sprintf("%.0f B/peticion (%d peticiones con datos, %.1f KiB)", d["data_blocks"]*512/d["data_reqs"], d["data_reqs"], d["data_blocks"]*512/d["data_reqs"]/1024);
        if (d["dma_reqs"]>0) out=out sprintf("%sDMA: %.0f B/peticion (%d pet., %d paginas, %.1f KiB)", (out=="" ? "" : "; "), d["dma_pages"]*4096/d["dma_reqs"], d["dma_reqs"], d["dma_pages"], d["dma_pages"]*4/d["dma_reqs"]);
        if (out=="") out="n/d (sin peticiones DMA; con pio_stats=1 tambien se cuentan las PIO)";
        printf "    [%s] bytes por peticion: %s\n", lab, out;
    }'
}

mbs() { awk -v b="$1" -v us="$2" 'BEGIN{ if(us<=0) us=1; printf "%.2f", b/us }'; }   # B/us = MB/s

RES=""
ESPERADAS=0; COMPLETADAS=0
for s_ in $SIZES; do ESPERADAS=$((ESPERADAS + REPS)); done
# Marca un fallo de la prueba (fase que no termina, error de dd...), lo anota en el
# resumen y sale de los bucles: nunca puede acabar en "todos los hashes coinciden".
fallo() { echo "    *** FALLO: $* ***"; RES+="$(printf '%12d  %6s  %12s  %12s  FALLO (%s)\n' "$size" "$rep" "${wmb:--}" "${rmb:--}" "$*")"$'\n'; FALLO=1; }

for size in $SIZES; do
  for rep in $(seq 1 "$REPS"); do
    src="$TMPD/src.$size.$rep"
    dst="$MNT/.bench-alcor.$size.$rep"
    bs=$(( size < 4194304 ? size : 4194304 ))
    head -c "$size" /dev/urandom > "$src" || die "no puedo generar datos aleatorios"
    h0="$(sha256sum "$src" | cut -d' ' -f1)"
    echo "--- $size B (rep $rep), bs=$bs ---"

    wmb=""; rmb=""
    # escritura
    # "calentar": el primer hueco medido es el tiempo desde la ultima peticion de datos anterior (< 1 s). Sin esto incluiria
    # lo que se tardo en generar y hashear los datos (cientos de ms) y que no es parte de la fase: una peticion de 1 MiB
    # justo antes de tomar la instantanea deja ese primer hueco en milisegundos (el dd siguiente trunca el fichero).
    dd if="$src" of="$dst" bs=1M count=1 oflag=direct status=none 2>/dev/null
    s0="$(snap)"; ahora_us; t0=$T
    if ! dd if="$src" of="$dst" bs=$bs oflag=direct conv=fsync status=none 2>"$TMPD/dd.err"; then
        echo "    dd con oflag=direct fallo ($(head -1 "$TMPD/dd.err")); reintento sin direct"
        if ! dd if="$src" of="$dst" bs=$bs conv=fsync status=none 2>"$TMPD/dd.err"; then
            fallo "escritura: $(head -1 "$TMPD/dd.err")"; break 2
        fi
    fi
    ahora_us; t1=$T; s1="$(snap)"
    wus=$((t1 - t0)); [ "$wus" -gt 0 ] || { fallo "tiempo de escritura invalido ($wus us)"; break 2; }
    wmb=$(mbs "$size" "$wus")
    echo "    escritura: ${wmb} MB/s  ($((wus / 1000)) ms)"
    informe escritura "$s0" "$s1" "$wus"; informe_dma escritura "$s0" "$s1"; informe_bytes_req escritura "$s0" "$s1"; informe_bounce escritura "$s0" "$s1" "$wus"; informe_tm escritura "$s0" "$s1" "$wus"
    sync -f "$MNT" 2>/dev/null || sync

    # lectura + hash (iflag=direct: lee de la tarjeta, no de la cache)
    dd if="$dst" of=/dev/null bs=1M count=1 iflag=direct status=none 2>/dev/null   # calentar (ver arriba)
    s0="$(snap)"; ahora_us; t0=$T
    h1="$(dd if="$dst" bs=$bs iflag=direct status=none 2>"$TMPD/dd.err" | sha256sum | cut -d' ' -f1)"
    if [ -s "$TMPD/dd.err" ]; then
        echo "    dd con iflag=direct fallo ($(head -1 "$TMPD/dd.err")); reintento sin direct (puede leer de la cache!)"
        ahora_us; t0=$T
        h1="$(dd if="$dst" bs=$bs iflag=nocache status=none 2>"$TMPD/dd.err" | sha256sum | cut -d' ' -f1)"
        [ -s "$TMPD/dd.err" ] && { fallo "lectura: $(head -1 "$TMPD/dd.err")"; break 2; }
    fi
    ahora_us; t1=$T; s1="$(snap)"
    rus=$((t1 - t0)); [ "$rus" -gt 0 ] || { fallo "tiempo de lectura invalido ($rus us)"; break 2; }
    rmb=$(mbs "$size" "$rus")
    echo "    lectura:   ${rmb} MB/s  ($((rus / 1000)) ms)"
    # el tiempo de lectura incluye el hash (dd | sha256sum no solapa lectura y hash): se estima su coste con el archivo local
    ahora_us; hh0=$T; sha256sum "$src" > /dev/null 2>&1; ahora_us; hus=$((T - hh0))
    if [ "$hus" -gt 0 ] && [ "$rus" -gt "$hus" ]; then
        echo "    (el hash de este tamano cuesta ~$((hus / 1000)) ms en esta CPU: lectura descontandolo ~$(mbs "$size" $((rus - hus))) MB/s)"
    fi
    informe lectura "$s0" "$s1" "$rus"; informe_dma lectura "$s0" "$s1"; informe_bytes_req lectura "$s0" "$s1"; informe_bounce lectura "$s0" "$s1" "$rus"; informe_tm lectura "$s0" "$s1" "$rus"

    if [ "$h0" = "$h1" ]; then
        echo "    sha256 OK  ${h0:0:16}…"
        RES+="$(printf '%12d  %6s  %12s  %12s  OK\n' "$size" "$rep" "$wmb" "$rmb")"$'\n'
        COMPLETADAS=$((COMPLETADAS + 1))
        rm -f "$dst"
    else
        echo "    *** SHA256 DISTINTO ***  esperado $h0"
        echo "                              leido    $h1"
        echo "    archivo conservado en la tarjeta: $dst   (original: $src)"
        RES+="$(printf '%12d  %6s  %12s  %12s  FALLO\n' "$size" "$rep" "$wmb" "$rmb")"$'\n'
        FALLO=1
        TMPD=""   # conservar tambien el original local para compararlo (no se borra)
        break 2
    fi
    rm -f "$src"
  done
done

echo
echo "=================== RESUMEN ==================="
modo_bus
printf '%12s  %6s  %12s  %12s  %s\n' "bytes" "rep" "escr. MB/s" "lect. MB/s" "sha256"
printf '%s' "$RES"
# errores del kernel durante la prueba (si journalctl lo permite sin sudo)
if J="$(journalctl -k --since "$INICIO" --no-pager -o short-monotonic 2>/dev/null)"; then
    E="$(echo "$J" | grep -Ei 'alcor|mmc' | grep -Ei 'timeout|error|I/O|-110|-84|-5\b|stuck|UHS desactivado|FALLO' || true)"
    echo "mensajes de error del kernel durante la prueba: $(echo -n "$E" | grep -c . || true)"
    [ -n "$E" ] && echo "$E" | head -10
fi
echo "fases completadas con hash correcto: $COMPLETADAS de $ESPERADAS"
if [ "$FALLO" = 1 ]; then echo "RESULTADO: FALLO"; exit 1; fi
if [ "$COMPLETADAS" -ne "$ESPERADAS" ]; then
    echo "RESULTADO: FALLO (prueba incompleta: $COMPLETADAS de $ESPERADAS)"; exit 1
fi
echo "RESULTADO: todos los hashes coinciden ($COMPLETADAS de $ESPERADAS)"
