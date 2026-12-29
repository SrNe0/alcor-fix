#!/usr/bin/env bash
# dma_prueba.sh: prueba controlada de UN DMA de lectura de 1 a N paginas (necesita sudo).
#
# Uso:   sudo ./dma_prueba.sh [TAMANO [N]]
#          TAMANO = bytes a leer, multiplo de 4096 y <= max_blk_count/8*4096 (def. 240 -> 122880; con
#                 max_blk_count=2048 hasta 1048576; def. 4096; tambien SIZE=...), p. ej. 4096, 65536, 524288
#          N      = posicion inicial en unidades de 4096 B (def. 2048 = sector 16384; tambien SKIP=N)
#        Si dma_max_pages < TAMANO/4096 el script lo sube durante la prueba y lo restaura al salir.
#
# Antes: sudo PARAMS_ALCOR="use_dma=2 dma_solo_armado=1 pio_stats=1" ./probar.sh 20
#        (dma_solo_armado=1 = modo de diagnostico: solo la peticion armada hace DMA; sin el, use_dma=2
#        hace DMA en todas las lecturas elegibles y esta prueba NO es valida)
#        (la IOMMU debe estar activa; probar.sh ya lo exige para use_dma != 0)
#
# Que hace (NO escribe nada en la tarjeta: solo 'dd if=/dev/mmcblk0', nunca 'of=' a ella):
#   1. Comprueba que los modulos cargados son los de src/, use_dma=2, dma_solo_armado=1 (o el obsoleto dma_verify_addr=0),
#      dma_arm=0 y que el grupo IOMMU de 02:00.0 es DMA o DMA-FQ. Si no, NO EJECUTADO.
#   2. Lee TAMANO bytes desde la posicion N por PIO (dd iflag=direct) dos veces y guarda el sha256
#      de cada pagina de 4 KiB (si difieren, o si alguna pagina es todo ceros, NO EJECUTADO y se sugiere otra posicion con datos).
#   3. Arma dma_arm=1, repite la lectura (esta vez por DMA) y compara el sha256.
#   4. Muestra stat_dma_armed_done y las lineas nuevas de journalctl -k con DMAR, AER, DPC,
#      fallos de pagina de la IOMMU o "alcor-fix".
#   5. Si hay un fallo DMAR/AER, extrae la direccion que uso el chip y la compara con la IOVA
#      (hipotesis "byte alto de la IOVA" frente a "offset de registro MMIO").
#   6. Termina con RESULTADO: DMA OK / DMA FALLO / DMA NO EJECUTADO (codigos de salida 0/1/2).
#
# Riesgo: si el chip emite un TLP mal formado, el puerto raiz hace DPC y el chip se reinicia
# (como en logs/20261219-130229.txt); la IOMMU no lo evita. La RAM no corre peligro: solo
# esta mapeada la pagina de la peticion. Tras un fallo, reinicia antes de otra prueba.
set -u
export LC_ALL=C

DIR="$(dirname "$(readlink -f "$0")")"
# alcor-fix hp15dk1-fixes: detect the reader instead of the author's 02:00.0 (override: BDF=bb:dd.f)
BDF="${BDF:-$(lspci -n -d 1aea:6625 2>/dev/null | awk 'NR==1{print $1}')}"
[ -n "$BDF" ] || { echo "ABORTO: no encuentro un AU6625 (1aea:6625) en lspci; pasa BDF=bb:dd.f" >&2; exit 1; }
PCI="0000:$BDF"
# expected BAR0 = address assigned by the kernel (sysfs) + the read-only type bits of the current value
# (was the author's fixed b4400004; override: BAR0_ESPERADO=xxxxxxxx)
bar0_esperado() {
    local start cur
    [ -n "${BAR0_ESPERADO:-}" ] && { echo "$BAR0_ESPERADO"; return; }
    start="$(awk 'NR==1{print $1}' "/sys/bus/pci/devices/$PCI/resource")"
    cur="$(setpci -s "$BDF" BASE_ADDRESS_0 2>/dev/null)"
    printf '%08x' $(( (start & 0xfffffff0) | (0x${cur:-0} & 0xf) ))
}
# SYSMOD, SYSPCI y DEV se pueden sustituir solo para probar el script en seco
SYSMOD="${SYSMOD:-/sys/module}"
SYSPCI="${SYSPCI:-/sys/bus/pci/devices}"
DEV="${DEV:-/dev/mmcblk0}"
P="$SYSMOD/alcor/parameters"
SIZE="${1:-${SIZE:-4096}}"
N="${2:-${SKIP:-2048}}"

# ---------------------------------------------------------------- funciones de analisis
# (aparte para poder probarlas en seco: DMA_PRUEBA_LIB=1 source ./dma_prueba.sh)

# decodifica una cabecera TLP "0xAAAAAAAA 0xBBBBBBBB 0xCCCCCCCC 0xDDDDDDDD"; deja la
# direccion en TLP_ADDR y escribe un resumen
decodifica_tlp() {
    local dw0=$(( $1 )) dw1=$(( $2 )) dw2=$(( $3 )) dw3=$(( $4 ))
    local fmt=$(( (dw0 >> 29) & 7 )) tipo=$(( (dw0 >> 24) & 0x1f )) len=$(( dw0 & 0x3ff ))
    local req=$(( dw1 >> 16 )) nombre="otro"
    [ "$len" -eq 0 ] && len=1024
    if [ "$tipo" -eq 0 ]; then
        case "$fmt" in 0|1) nombre="MRd";; 2|3) nombre="MWr";; esac
    fi
    if [ $(( fmt & 1 )) -eq 1 ]; then
        TLP_ADDR=$(( (dw2 << 32) | dw3 )); local cab="4DW"
    else
        TLP_ADDR=$dw2; local cab="3DW"
    fi
    printf 'TLP: %s %s, %d DW (%d B), requester %02x:%02x.%d, direccion 0x%x' \
        "$cab" "$nombre" "$len" $(( len * 4 )) $(( (req >> 8) & 0xff )) $(( (req >> 3) & 0x1f )) $(( req & 7 )) "$TLP_ADDR"
    if [ $(( TLP_ADDR & 3 )) -ne 0 ]; then
        printf ' (bits 1:0 = %d: direccion NO alineada a DW -> TLP mal formado)' $(( TLP_ADDR & 3 ))
    fi
    printf '\n'
}

# compara una direccion usada por el chip con la IOVA escrita; imprime la conclusion
analiza_dir() {
    local a=$(( $1 )) iova=$(( $2 )) k b coin="" alto=0
    if [ "$a" -eq "$iova" ]; then
        echo "  -> igual a la IOVA completa: el chip uso la direccion correcta (el fallo no es de direccion)"
        return
    fi
    for k in 3 2 1 0; do
        b=$(( (iova >> (8 * k)) & 0xff ))
        if [ "$a" -eq "$b" ]; then
            coin+=" byte$k(0x$(printf '%02x' "$b"))"
            [ "$k" -eq 3 ] && alto=1
        fi
    done
    if [ -n "$coin" ]; then
        printf '  -> 0x%x coincide con%s de la IOVA 0x%08x\n' "$a" "$coin" "$iova"
        if [ "$alto" -eq 1 ]; then
            echo "  -> HIPOTESIS BYTE ALTO: el chip uso solo el byte 3 de la direccion escrita (IOVA>>24)."
        else
            echo "  -> coincide con otro byte de la IOVA (no el alto): variante de la hipotesis de 'una parte de la direccion'."
        fi
        if [ "$a" -lt 512 ]; then
            echo "  -> AMBIGUA: ademas 0x$(printf '%x' "$a") es un offset MMIO valido (<0x200); repite con otra IOVA para distinguir."
        fi
    elif [ "$a" -lt 512 ]; then
        printf '  -> 0x%x NO coincide con ningun byte de la IOVA 0x%08x y es un offset MMIO (<0x200)\n' "$a" "$iova"
        echo "  -> HIPOTESIS OFFSET DE REGISTRO: el chip uso un offset de registro como direccion"
        case $(( a & ~3 )) in
            $((0x74))) echo "     (0x74 = INTERFACE_MODE_CTRL; 0x76 = DETECT_STATUS)";;
        esac
    else
        printf '  -> 0x%x no coincide con la IOVA 0x%08x ni con ninguno de sus bytes ni es un offset MMIO: otra causa\n' "$a" "$iova"
    fi
}

# analiza el texto del journal ($1): imprime TLP/DMAR y conclusion. Devuelve 0 si no
# hay ningun fallo de AER/DPC/DMAR, 1 si lo hay.
analiza_journal() {
    local jl="$1" iova linea fallos=0 h a
    iova="$(sed -n 's/.*DMA armado: .*IOVA 0x\([0-9a-fA-F]*\).*/\1/p' <<<"$jl" | head -n1)"
    [ -n "$iova" ] && echo "IOVA escrita en MMIO 0x00 (dev_info 'DMA armado'): 0x$iova"
    while IFS= read -r linea; do
        [ -z "$linea" ] && continue
        fallos=1
        h="$(sed -n 's/.*TLP Header: \(0x[0-9a-fA-F]*\) \(0x[0-9a-fA-F]*\) \(0x[0-9a-fA-F]*\) \(0x[0-9a-fA-F]*\).*/\1 \2 \3 \4/p' <<<"$linea")"
        echo "AER: cabecera TLP del error: $h"
        TLP_ADDR=0
        decodifica_tlp $h
        [ -n "$iova" ] && analiza_dir "$TLP_ADDR" "0x$iova"
    done < <(grep 'TLP Header:' <<<"$jl")
    while IFS= read -r linea; do
        [ -z "$linea" ] && continue
        fallos=1
        a="$(grep -oE '(fault addr|address=)[ ]*0x[0-9a-fA-F]+' <<<"$linea" | head -n1 | grep -oE '0x[0-9a-fA-F]+')"
        echo "IOMMU: ${linea#*kernel: }"
        if [ -n "$a" ]; then
            echo "  direccion que uso el chip: $a"
            [ -n "$iova" ] && analiza_dir "$a" "0x$iova"
        fi
    done < <(grep -E 'DMAR:.*(fault|Fault)|IO_PAGE_FAULT' <<<"$jl")
    grep -qE 'AER:|DPC: containment|PCIe Bus Error|REINICIO DEL CHIP' <<<"$jl" && fallos=1
    return "$fallos"
}

# tiempos CMD18 -> "CMD18 done" de las peticiones con el sector pedido ($2 = arg 0x%08x)
# en el journal ($1, short-monotonic); la ultima es la armada (DMA)
tiempos_cmd18() {
    awk -v arg="$2" '
        /request: CMD18 arg=/ { if (index($0, "arg=" arg)) { t0 = $2; gsub(/[\[\]]/, "", t0); pend = 1 } else pend = 0 }
        /CMD18 done:/ && pend { t1 = $2; gsub(/[\[\]]/, "", t1); printf "%.2f\n", (t1 - t0) * 1000; pend = 0 }
    ' <<<"$1"
}

# solo funciones (pruebas en seco)
# Tamano maximo de UNA peticion segun el modulo cargado (max_blk_count de 512 B, def. 240 -> 122880 B)
# y la cola del dispositivo (max_sectors_kb; el nucleo parte las E/S mayores en varias peticiones y
# entonces la peticion armada no seria la de TAMANO bytes). Imprime el maximo en bytes.
tam_max_bytes() {
    local mb q sk dev max
    mb="$(cat "$SYSMOD/alcor/parameters/max_blk_count" 2>/dev/null)"
    case "$mb" in ''|*[!0-9]*) mb=240;; esac
    max=$(( mb / 8 * 4096 ))
    dev="${DEV##*/}"
    q="${SYSBLK:-/sys/block}/$dev/queue/max_sectors_kb"
    if [ -r "$q" ]; then
        sk="$(cat "$q")"
        case "$sk" in ''|*[!0-9]*) ;; *) [ $(( sk * 1024 / 4096 * 4096 )) -lt "$max" ] && max=$(( sk * 1024 / 4096 * 4096 ));; esac
    fi
    echo "$max"
}

if [ "${DMA_PRUEBA_LIB:-0}" = 1 ]; then return 0 2>/dev/null || exit 0; fi

# ---------------------------------------------------------------- prueba
RES="DMA NO EJECUTADO"
CODIGO=2
fin() { RES="$1"; CODIGO="$2"; }

principal() {
    MP_RESTAURAR=""
    [ "$(id -u)" -eq 0 ] && trap 'echo 0 > "$P/dma_arm" 2>/dev/null; [ -n "$MP_RESTAURAR" ] && echo "$MP_RESTAURAR" > "$P/dma_max_pages" 2>/dev/null' EXIT

    echo "# dma_prueba.sh $(date -Is)  kernel $(uname -r)  tamano=$SIZE B ($(( SIZE / 4096 )) paginas) desde N=$N (sector $(( N * 8 )))"

    # ---- 1. comprobaciones previas
    [ "$(id -u)" -eq 0 ] || { echo "NO EJECUTADO: ejecuta con sudo (hace falta escribir dma_arm y leer $DEV)."; return; }
    case "$N" in ''|*[!0-9]*) echo "NO EJECUTADO: N debe ser un entero (recibido '$N')."; return;; esac
    case "$SIZE" in ''|*[!0-9]*) echo "NO EJECUTADO: TAMANO debe ser un entero (recibido '$SIZE')."; return;; esac
    local tmax; tmax="$(tam_max_bytes)"
    { [ "$SIZE" -ge 4096 ] && [ $(( SIZE % 4096 )) -eq 0 ] && [ "$SIZE" -le "$tmax" ]; } || { echo "NO EJECUTADO: TAMANO debe ser multiplo de 4096 entre 4096 y $tmax (maximo de UNA peticion con max_blk_count=$(cat "$SYSMOD/alcor/parameters/max_blk_count" 2>/dev/null || echo 240) y la cola de $DEV; recibido $SIZE)."; return; }
    [ -d "$SYSMOD/alcor" ] && [ -d "$SYSMOD/alcor_pci" ] || { echo "NO EJECUTADO: alcor/alcor_pci no estan cargados (usa probar.sh antes)."; return; }
    local m ko sv_ko sv_cargado
    for m in alcor_pci alcor; do
        ko="$DIR/src/$m.ko"
        [ -f "$ko" ] || { echo "NO EJECUTADO: falta $ko"; return; }
        sv_ko="$(modinfo -F srcversion "$ko" 2>/dev/null)"
        sv_cargado="$(cat "$SYSMOD/$m/srcversion" 2>/dev/null)"
        if [ -z "$sv_ko" ] || [ "$sv_ko" != "$sv_cargado" ]; then
            echo "NO EJECUTADO: $m cargado ($sv_cargado) no es el de src/ ($sv_ko). Usa probar.sh."; return
        fi
        echo "$m: srcversion $sv_cargado = src/"
    done
    [ -e "$P/dma_arm" ] && [ -e "$P/dma_verify_addr" ] || { echo "NO EJECUTADO: este alcor no tiene dma_arm/dma_verify_addr (modulo antiguo)."; return; }
    local ud va ar sa
    ud="$(cat $P/use_dma)"; va="$(cat $P/dma_verify_addr)"; ar="$(cat $P/dma_arm)"
    sa="$(cat $P/dma_solo_armado 2>/dev/null || echo N)"
    echo "use_dma=$ud dma_solo_armado=$sa dma_verify_addr=$va dma_arm=$ar"
    [ "$ud" = 2 ]  || { echo "NO EJECUTADO: hace falta use_dma=2 (es $ud; el modulo lo fuerza a 0 sin IOMMU de traduccion)."; return; }
    { [ "$sa" = Y ] || [ "$va" = N ]; } || { echo "NO EJECUTADO: hace falta el modo armado (carga con dma_solo_armado=1); sin el, TODAS las lecturas elegibles hacen DMA y esta prueba compararia DMA con DMA."; return; }
    [ "$ar" = 0 ]  || { echo "NO EJECUTADO: dma_arm ya vale $ar (armado previo sin consumir); reinicia el modulo."; return; }
    local paginas mp mp_orig
    paginas=$(( SIZE / 4096 ))
    [ -e "$P/dma_max_pages" ] || { echo "NO EJECUTADO: este alcor no tiene dma_max_pages (modulo antiguo)."; return; }
    mp_orig="$(cat $P/dma_max_pages)"
    if [ "$mp_orig" -lt "$paginas" ]; then
        echo "dma_max_pages=$mp_orig < $paginas: lo subo a $paginas durante la prueba (se restaura al salir)"
        MP_RESTAURAR="$mp_orig"
        echo "$paginas" > "$P/dma_max_pages"
    fi
    echo "dma_max_pages=$(cat $P/dma_max_pages)"
    local ig tipo
    ig="$SYSPCI/$PCI/iommu_group"
    [ -e "$ig" ] || { echo "NO EJECUTADO: $PCI no tiene iommu_group (IOMMU desactivada)."; return; }
    tipo="$(cat "$ig/type" 2>/dev/null)"
    case "$tipo" in DMA|DMA-FQ) echo "IOMMU: grupo $(basename "$(readlink -f "$ig")"), tipo $tipo";;
        *) echo "NO EJECUTADO: el grupo IOMMU es '$tipo' (se exige DMA o DMA-FQ)."; return;; esac
    [ -b "$DEV" ] || [ -n "${DEV_FALSO:-}" ] || { echo "NO EJECUTADO: no existe $DEV (¿tarjeta puesta y detectada?)."; return; }
    grep -qE "^$DEV(p[0-9]+)? " /proc/mounts && echo "aviso: $DEV esta montado; la lectura directa es segura, pero una lectura del sistema de archivos podria gastar el armado (se detecta por el sector)."
    local bar0 bar0_f
    bar0="$(setpci -s $BDF BASE_ADDRESS_0 2>/dev/null)"
    echo "BAR0 antes: ${bar0:-?}"
    [ -z "$bar0" ] || [ "$bar0" = "$(bar0_esperado)" ] || { echo "NO EJECUTADO: BAR0=$bar0 (se esperaba $(bar0_esperado); el chip se reinicio: reinicia el equipo)."; return; }

    # cursor del journal: "lineas nuevas desde el inicio de la prueba"
    local cur
    cur="$(journalctl -k -n 0 --show-cursor --no-pager 2>/dev/null | sed -n 's/^-- cursor: //p')"

    # ---- 2. lectura por PIO (dos veces) y hash por pagina
    local cero h1 h1b h2 rc
    cero="$(head -c 4096 /dev/zero | sha256sum | cut -d' ' -f1)"
    # solo LEE: dd if=$DEV hacia una tuberia; un sha256 por pagina de 4 KiB (split --filter).
    # Con pipefail, $? del $(...) es el fallo de dd/timeout.
    lee() {
        set -o pipefail
        timeout 60 dd if="$DEV" bs="$SIZE" count=1 skip="$(( ${1:-$N} * 4096 ))" iflag=direct,skip_bytes status=none \
            | split -b 4096 --filter='sha256sum | cut -c1-64' -
    }
    # Busca hacia adelante (solo LEE por PIO) una ventana de $SIZE bytes sin paginas de ceros: primero las
    # 8 ventanas contiguas siguientes y despues saltos crecientes (x2) hasta el final del dispositivo, como
    # mucho 24 candidatos y 120 s. Imprime N (unidades de 4096 B) o nada.
    busca_posicion_con_datos() {
        local fin_n cand paso=$paginas n=0 t0=$SECONDS h tam
        tam="${DEV_TAM:-$(blockdev --getsize64 "$DEV" 2>/dev/null || echo 0)}"
        fin_n=$(( tam / 4096 - paginas ))
        cand=$(( N + paginas ))
        while [ "$n" -lt 24 ] && [ "$cand" -le "$fin_n" ] && [ $(( SECONDS - t0 )) -lt 120 ]; do
            n=$(( n + 1 ))
            h="$(lee "$cand")" && [ -n "$h" ] && ! grep -qx "$cero" <<<"$h" && { echo "$cand"; return; }
            if [ "$n" -ge 8 ]; then paso=$(( paso * 2 )); fi
            cand=$(( cand + paso ))
        done
    }
    h1="$(lee)"; rc=$?
    [ "$rc" = 0 ] || { echo "NO EJECUTADO: la lectura PIO de referencia fallo (rc=$rc)."; return; }
    h1b="$(lee)"
    echo "PIO  sha256 por pagina (1): $(head -c 16 <<<"$h1")... ($(wc -l <<<"$h1") paginas)"
    echo "PIO  sha256 global     (1): $(sha256sum <<<"$h1" | cut -c1-64)"
    echo "PIO  sha256 global     (2): $(sha256sum <<<"$h1b" | cut -c1-64)"
    [ "$h1" = "$h1b" ] || { echo "NO EJECUTADO: la lectura PIO no es estable (¿sistema de archivos escribiendo?); sin referencia fiable."; return; }
    if grep -qx "$cero" <<<"$h1"; then
        echo "NO EJECUTADO: hay paginas de ceros en el bloque ($(grep -cx "$cero" <<<"$h1")): un DMA que no escribiese esa pagina pasaria por bueno."
        local sug
        sug="$(busca_posicion_con_datos)"
        if [ -n "$sug" ]; then
            echo "SUGERENCIA: la posicion N=$sug (sector $(( sug * 8 ))) tiene $paginas paginas sin ceros (solo se han LEIDO). Ejecuta:"
            echo "    sudo ./dma_prueba.sh $SIZE $sug"
        else
            echo "SUGERENCIA: no encontre ninguna ventana de $SIZE bytes sin paginas de ceros en los candidatos revisados (la tarjeta esta casi vacia)."
            echo "            Copia unos archivos grandes (varias veces $SIZE bytes) a la tarjeta, desmontala y repite."
        fi
        return
    fi

    # ---- 3. armado y lectura por DMA
    local antes despues
    antes="$(cat $P/stat_dma_armed_done)"
    local pm0 cm0 eio0 pm1 cm1 eio1
    pm0="$(cat $P/stat_dma_ptr_mismatch 2>/dev/null || echo 0)"; cm0="$(cat $P/stat_dma_cnt_mismatch 2>/dev/null || echo 0)"; eio0="$(cat $P/stat_dma_eio 2>/dev/null || echo 0)"
    echo 1 > "$P/dma_arm"
    echo "dma_arm=1; leyendo el mismo bloque por DMA ($paginas paginas) ..."
    h2="$(lee)"; rc=$?
    local ar2
    ar2="$(cat $P/dma_arm 2>/dev/null)"
    echo 0 > "$P/dma_arm" 2>/dev/null
    despues="$(cat $P/stat_dma_armed_done 2>/dev/null)"
    pm1="$(cat $P/stat_dma_ptr_mismatch 2>/dev/null || echo 0)"; cm1="$(cat $P/stat_dma_cnt_mismatch 2>/dev/null || echo 0)"; eio1="$(cat $P/stat_dma_eio 2>/dev/null || echo 0)"
    bar0_f="$(setpci -s $BDF BASE_ADDRESS_0 2>/dev/null)"
    journalctl --sync >/dev/null 2>&1 || true
    sleep 1
    echo "DMA  sha256 global     : $(sha256sum <<<"$h2" | cut -c1-64)   (dd rc=$rc)"

    # ---- 4. journal
    local jl
    if [ -n "$cur" ]; then jl="$(journalctl -k --after-cursor="$cur" -o short-monotonic --no-pager 2>&1)"
    else jl="$(journalctl -k --since "-2min" -o short-monotonic --no-pager 2>&1)"; fi
    echo
    echo "stat_dma_armed_done: $antes -> $despues     dma_arm tras la lectura: $ar2     BAR0 despues: ${bar0_f:-?}"
    echo "stat_dma_ptr_mismatch: $pm0 -> $pm1   stat_dma_cnt_mismatch: $cm0 -> $cm1   stat_dma_eio: $eio0 -> $eio1"
    echo "--- journalctl -k (DMAR|AER|DPC|alcor-fix|IOMMU) desde el inicio de la prueba ---"
    grep -Ei 'DMAR|IO_PAGE_FAULT|AER|DPC|alcor-fix|pcieport|iommu|Bus Error' <<<"$jl" | sed 's/ [^ ]* kernel: / /' | cut -c1-230
    echo "--- linea(s) del dev_info de la peticion armada ---"
    if grep -q 'DMA armado' <<<"$jl"; then grep 'DMA armado' <<<"$jl" | sed 's/ [^ ]* kernel: / /'; else echo "(ninguna)"; fi
    echo

    # ---- 5. direccion usada por el chip
    echo "--- analisis de la direccion ---"
    local hubo_fallo=0
    analiza_journal "$jl" || hubo_fallo=1
    [ "$hubo_fallo" = 1 ] || echo "(sin fallo DMAR/AER/DPC)"
    echo

    # tiempos
    local tms n_t i
    mapfile -t tms < <(tiempos_cmd18 "$jl" "$(printf '0x%08x' $(( N * 8 )))")
    n_t=${#tms[@]}
    if [ "$n_t" -gt 0 ]; then
        printf 'Tiempos CMD18 (request -> done) del sector %d:' $(( N * 8 ))
        for (( i = 0; i < n_t; i++ )); do
            local mbs
            mbs="$(awk -v b="$SIZE" -v ms="${tms[$i]}" 'BEGIN { if (ms > 0) printf "%.1f", b / (ms / 1000) / 1e6; else print "?" }')"
            if [ "$i" -eq $(( n_t - 1 )) ] && [ "$n_t" -ge 3 ]; then printf ' %s ms = %s MB/s (armada/DMA)' "${tms[$i]}" "$mbs"; else printf ' %s ms = %s MB/s (PIO)' "${tms[$i]}" "$mbs"; fi
        done
        echo
        echo
    fi

    # ---- 6. veredicto
    local arg_esp ini fin_l
    arg_esp="$(printf '0x%08x' $(( N * 8 )))"
    ini="$(grep 'DMA armado: CMD' <<<"$jl" | head -n1)"
    fin_l="$(grep 'DMA armado terminado' <<<"$jl" | head -n1)"
    if [ "$ar2" = 1 ]; then
        echo "la peticion armada no llego a hacer DMA (dma_arm seguia en 1: ninguna lectura elegible, o el DMA no se mapeo); desarmado."
        return
    fi
    if [ -z "$ini" ] && [ "$hubo_fallo" = 0 ]; then
        echo "no consta ninguna peticion armada en el journal (otra lectura gasto el armado, o el DMA no se mapeo)."
        return
    fi
    if [ -n "$ini" ] && ! grep -q "arg=$arg_esp" <<<"$ini"; then
        echo "el armado lo gasto otra lectura (arg distinto de $arg_esp), no la del dd: $ini"
        echo "repite con la tarjeta desmontada (umount)."
        fin "DMA NO EJECUTADO" 2; return
    fi
    if [ "$hubo_fallo" = 1 ]; then
        echo "se detecto un fallo (AER/DPC/DMAR/reinicio del chip); ver el analisis de la direccion arriba."
        fin "DMA FALLO" 1; return
    fi
    if [ "$rc" != 0 ]; then
        echo "dd de la lectura por DMA fallo (rc=$rc; 124 = timeout de 60 s)."
        fin "DMA FALLO" 1; return
    fi
    if [ -z "$fin_l" ]; then
        echo "el DMA armado no termino (no consta 'DMA armado terminado' en el journal)."
        fin "DMA FALLO" 1; return
    fi
    if ! grep -q "cmd_err=0 data_err=0 bytes=$SIZE " <<<"$fin_l"; then
        echo "el DMA armado termino con error: $fin_l"
        fin "DMA FALLO" 1; return
    fi
    if [ "$bar0_f" != "$bar0" ] && [ -n "$bar0" ]; then
        echo "BAR0 cambio ($bar0 -> $bar0_f): el chip se reinicio."
        fin "DMA FALLO" 1; return
    fi
    local irqbuf irqdma pg_fin fallo_dma
    pg_fin="$(sed -n 's/.*paginas=\([0-9]*\) rearmadas.*/\1/p' <<<"$fin_l" | head -n1)"
    fallo_dma="$(sed -n 's/.*dma_fallo=\([0-9]*\).*/\1/p' <<<"$fin_l" | head -n1)"
    irqdma="$(sed -n 's/.*irq_dma_end=\([0-9]*\).*/\1/p' <<<"$fin_l" | head -n1)"
    if [ "$fallo_dma" = 1 ]; then
        echo "el DMA fallo al re-armar una pagina (dma_fallo=1; -EIO inmediato): $fin_l"
        fin "DMA FALLO" 1; return
    fi
    grep -q 'dma_hecho=1' <<<"$fin_l" || echo "aviso: el dev_info dice dma_hecho=0 (inconsistente con un DMA)."
    irqbuf="$(sed -n 's/.*irq_buf_pio=\([0-9]*\).*/\1/p' <<<"$fin_l" | head -n1)"
    if [ "$h2" = "$h1" ]; then
        if [ -z "$irqbuf" ]; then
            echo "el contenido coincide pero el modulo no informa irq_buf_pio: no puedo descartar que fuera PIO."
            fin "DMA NO EJECUTADO" 2; return
        fi
        if [ "$irqbuf" != 0 ]; then
            echo "el contenido coincide pero hubo $irqbuf IRQ de buffer PIO: los datos llegaron por PIO, no se prueba el DMA."
            fin "DMA FALLO" 1; return
        fi
        echo "el contenido leido por DMA ($paginas paginas) es identico al leido por PIO, sin IRQ de buffer PIO, sin DMAR/AER/DPC."
        [ "$pg_fin" = "$paginas" ] || echo "aviso: el modulo informa paginas=${pg_fin:-?}, se esperaban $paginas."
        [ "$irqdma" = "$paginas" ] || echo "aviso: irq_dma_end=${irqdma:-?}, se esperaban $paginas (una por pagina)."
        [ "$despues" != "$antes" ] || echo "aviso: stat_dma_armed_done no subio ($antes -> $despues)."
        [ "$pm1" = "$pm0" ] || echo "aviso: el puntero MMIO 0x00 no valio pagina+0x1000 en $(( pm1 - pm0 )) DMA_END (ver 'puntero MMIO 0x00' en el journal)."
        [ "$cm1" = "$cm0" ] || echo "aviso: el contador MMIO 0x05 no valio 1 en $(( cm1 - cm0 )) re-armados."
        fin "DMA OK" 0
    else
        local dif
        dif="$(paste -d' ' <(printf '%s\n' "$h1") <(printf '%s\n' "$h2") | awk '$1 != $2 { printf " %d", NR - 1 }')"
        if [ -z "$(grep -vx "$cero" <<<"$h2")" ]; then
            echo "el DMA termino sin error pero NO escribio datos (todas las paginas a cero)."
        else
            echo "el DMA termino sin error pero el contenido DIFIERE del de PIO; paginas distintas (desde 0):$dif"
        fi
        fin "DMA FALLO" 1
    fi
}

mkdir -p "$DIR/logs"
LOG="$DIR/logs/$(date +%Y%m%d-%H%M%S).dma.txt"
# principal corre en un subshell (tuberia): el resultado vuelve por un archivo
RESF="$(mktemp)"
{ principal; printf '%s %s\n' "$CODIGO" "$RES" > "$RESF"; } 2>&1 | tee "$LOG"
read -r CODIGO RES < "$RESF"; rm -f -- "$RESF"
echo
echo "RESULTADO: $RES" | tee -a "$LOG"
echo "(log: $LOG)"
exit "$CODIGO"
