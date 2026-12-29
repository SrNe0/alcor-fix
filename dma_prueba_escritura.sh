#!/usr/bin/env bash
# dma_prueba_escritura.sh: prueba controlada de UNA escritura por DMA de 1..30 paginas.
#
#  *** ESTE SCRIPT ESCRIBE EN LA TARJETA (solo en la zona que se le indica) ***
#
# Uso:   sudo ./dma_prueba_escritura.sh DESPLAZAMIENTO [TAMANO]
#          DESPLAZAMIENTO  OBLIGATORIO. Bytes desde el inicio del dispositivo; multiplo de 4096,
#                          >= 1 MiB y DESPLAZAMIENTO+TAMANO <= tamano del dispositivo.
#                          Sin argumento muestra el tamano del dispositivo y una sugerencia.
#          TAMANO          bytes a escribir, multiplo de 4096 y <= max_blk_count/8*4096 (def. 240 -> 122880;
#                          con max_blk_count=2048 hasta 1048576; def. 4096; tambien SIZE=...)
#        Ejemplo (dispositivo de 7,7 GB): sudo ./dma_prueba_escritura.sh 7700000000 65536
#
# Antes: la tarjeta DESMONTADA (umount; el script aborta si hay algo montado) y el modulo en modo armado:
#        sudo PARAMS_ALCOR="use_dma=2 dma_solo_armado=1 pio_stats=1" ./probar.sh 20
#        (probar.sh aborta si hay algo mmcblk montado, asi que hay que cargar con la tarjeta desmontada
#        o desmontarla despues de cargar; el script la bloquea para que udev/udisks no la monten)
#
# Que hace (en este orden; todo lo que toca la tarjeta salvo la escritura armada va por PIO):
#   1. Comprueba: modulos de src/, use_dma=2, dma_solo_armado, dma_arm_write=0, grupo IOMMU DMA/DMA-FQ,
#      tarjeta desmontada y no protegida contra escritura, desplazamiento valido. Si no, NO EJECUTADO.
#   2. Bloquea el dispositivo con 'udevadm lock' (udev no lo procesa hasta el final).
#   3. Lee la zona original por PIO dos veces (deben coincidir) y GUARDA UNA COPIA en
#      logs/AAAAMMDD-HHMMSS.dma_escritura.orig.bin (no se borra nunca).
#   4. Genera un patron conocido (distinto del original), arma dma_arm_write=1 y lo escribe con dd
#      (la unica escritura por DMA).
#   5. Lee la zona por PIO y compara con el patron.
#   6. RESTAURA la copia por PIO y comprueba que la zona quedo identica al original. La restauracion
#      se hace SIEMPRE, tambien si algo falla o se pulsa Ctrl+C despues de la escritura.
#   7. Analiza el journal (DMAR/AER/DPC, direccion usada por el chip, IRQ por tipo) y termina con
#      RESULTADO: DMA OK / DMA FALLO / DMA NO EJECUTADO (codigos de salida 0/1/2).
#
# Si la restauracion fallase, el script lo dice con el comando manual para restaurar desde la copia.
# Riesgo residual: un fallo del DMA puede reiniciar el chip (reiniciar el equipo) antes de poder
# restaurar; la copia queda en logs/ y la zona se restaura entonces con el comando indicado.
set -u
export LC_ALL=C

# funciones de analisis de dma_prueba.sh (decodifica_tlp, analiza_dir, analiza_journal)
DIR="$(dirname "$(readlink -f "$0")")"
SIZE_ENTORNO="${SIZE:-4096}"   # la biblioteca pisa SIZE con su propio $1
DMA_PRUEBA_LIB=1 source "$DIR/dma_prueba.sh"
DIR="$(dirname "$(readlink -f "$0")")"

# ---- argumentos (despues de cargar la biblioteca, que usa $1 y $2)
OFFSET="${1:-}"
SIZE="${2:-$SIZE_ENTORNO}"
# DEV_FALSO / DEV_TAM: solo para probar el script en seco con un archivo en vez de un dispositivo
DIRECT=",direct"; [ -n "${DEV_FALSO:-}" ] && DIRECT=""
STAMP="$(date +%Y%m%d-%H%M%S)"
LOG="$DIR/logs/$STAMP.dma_escritura.txt"
BK="$DIR/logs/$STAMP.dma_escritura.orig.bin"

uso() {
    echo "Uso: sudo $0 DESPLAZAMIENTO_BYTES [TAMANO]   (ESCRIBE en la tarjeta; ver la cabecera del script)"
    if [ -b "$DEV" ] || [ -n "${DEV_TAM:-}" ]; then
        local t; t="${DEV_TAM:-$(blockdev --getsize64 "$DEV" 2>/dev/null || echo 0)}"
        echo "Dispositivo $DEV: $t bytes."
        [ "$t" -gt 8388608 ] && echo "Sugerencia (zona cerca del final; ELIGE LA TUYA): $(( (t - 4194304) / 4096 * 4096 ))"
    fi
}

# ---- comprobaciones minimas ANTES de bloquear el dispositivo y relanzarse
if [ -z "${DMA_ESC_LOCKED:-}" ]; then
    [ "$(id -u)" -eq 0 ] || { echo "NO EJECUTADO: ejecuta con sudo."; uso; echo "RESULTADO: DMA NO EJECUTADO"; exit 2; }
    [ -n "$OFFSET" ] || { echo "NO EJECUTADO: falta el DESPLAZAMIENTO (obligatorio)."; uso; echo "RESULTADO: DMA NO EJECUTADO"; exit 2; }
    if [ -z "${DEV_FALSO:-}" ]; then
        udevadm lock --help >/dev/null 2>&1 || { echo "NO EJECUTADO: este systemd no tiene 'udevadm lock'; sin el, udev/udisks podrian montar la tarjeta durante la prueba."; echo "RESULTADO: DMA NO EJECUTADO"; exit 2; }
        mkdir -p "$DIR/logs"
        # relanzar el script entero con el dispositivo bloqueado (udev no lo procesa hasta que termine)
        exec udevadm lock --device="$DEV" --timeout=30 -- env DMA_ESC_LOCKED=1 "$0" "$@"
    fi
fi

# ---------------------------------------------------------------- prueba
RES="DMA NO EJECUTADO"
CODIGO=2
fin() { RES="$1"; CODIGO="$2"; }

# lectura por PIO: un sha256 por pagina (solo LEE)
lee() {
    set -o pipefail
    timeout 60 dd if="$DEV" bs="$SIZE" count=1 skip="$OFFSET" iflag="skip_bytes$DIRECT" status=none \
        | split -b 4096 --filter='sha256sum | cut -c1-64' -
}
# unica funcion que ESCRIBE en el dispositivo: $1 = archivo de origen
escribe() {
    timeout 60 dd if="$1" of="$DEV" bs="$SIZE" count=1 seek="$OFFSET" oflag="seek_bytes$DIRECT" conv=notrunc,fsync status=none
}
hashes_archivo() { split -b 4096 --filter='sha256sum | cut -c1-64' "$1"; }

# tiempos "request: CMDn arg=X" -> "CMDn done" de una orden con ese arg; $1 = opcode, $2 = arg
tiempos_cmd() {
    awk -v op="CMD$1" -v arg="$2" '
        function ts(   m) { match($0, /\[ *[0-9]+\.[0-9]+\]/); m = substr($0, RSTART + 1, RLENGTH - 2); gsub(/ /, "", m); return m + 0 }
        index($0, "request: " op " arg=" arg) { t0 = ts(); pend = 1 }
        index($0, op " done:") && pend { printf "%.2f\n", (ts() - t0) * 1000; pend = 0 }
    ' <<<"$jl"
}

ESCRIBIO=0; RESTAURADO=0; HRESTAURA=""; TMPD=""; MP_RESTAURAR=""
restaurar() {
    # idempotente; se llama al terminar y desde el trap
    [ "$ESCRIBIO" = 1 ] && [ "$RESTAURADO" = 0 ] || return 0
    RESTAURADO=1
    echo 0 > "$P/dma_arm_write" 2>/dev/null
    echo "--- restaurando la copia por PIO ---"
    if ! escribe "$BK"; then
        echo "*** FALLO AL RESTAURAR (dd fallo). Restaura a mano desde la copia: ***"
        echo "    sudo dd if='$BK' of=$DEV bs=$SIZE count=1 seek=$OFFSET oflag=seek_bytes,direct conv=notrunc,fsync"
        HRESTAURA="FALLO"; return 1
    fi
    HRESTAURA="$(lee)"
    if [ "$HRESTAURA" = "$H0" ]; then
        echo "restauracion verificada: la zona vuelve a ser identica al original."
    else
        echo "*** LA ZONA NO QUEDO IGUAL AL ORIGINAL tras restaurar. Copia en: $BK ***"
        echo "    sudo dd if='$BK' of=$DEV bs=$SIZE count=1 seek=$OFFSET oflag=seek_bytes,direct conv=notrunc,fsync"
        HRESTAURA="DISTINTA"; return 1
    fi
}

principal() {
    MP_RESTAURAR=""
    trap 'restaurar; echo 0 > "$P/dma_arm_write" 2>/dev/null; [ -n "$MP_RESTAURAR" ] && echo "$MP_RESTAURAR" > "$P/dma_max_pages" 2>/dev/null; [ -n "$TMPD" ] && { rm -f -- "$TMPD/patron.bin"; rmdir -- "$TMPD" 2>/dev/null; }' EXIT
    trap 'exit 130' INT TERM HUP

    echo "# dma_prueba_escritura.sh $(date -Is)  kernel $(uname -r)  zona=$OFFSET tamano=$SIZE B ($(( SIZE / 4096 )) paginas)"
    echo "# ESCRIBE en $DEV (zona indicada); copia del original: $BK"

    local paginas
    # ---- 1. comprobaciones previas
    case "$OFFSET" in ''|*[!0-9]*) echo "NO EJECUTADO: DESPLAZAMIENTO debe ser un entero de bytes (recibido '$OFFSET')."; return;; esac
    case "$SIZE" in ''|*[!0-9]*) echo "NO EJECUTADO: TAMANO debe ser un entero (recibido '$SIZE')."; return;; esac
    local tmax; tmax="$(tam_max_bytes)"
    { [ "$SIZE" -ge 4096 ] && [ $(( SIZE % 4096 )) -eq 0 ] && [ "$SIZE" -le "$tmax" ]; } || { echo "NO EJECUTADO: TAMANO debe ser multiplo de 4096 entre 4096 y $tmax (maximo de UNA peticion con max_blk_count=$(cat "$SYSMOD/alcor/parameters/max_blk_count" 2>/dev/null || echo 240) y la cola de $DEV; recibido $SIZE)."; return; }
    [ $(( OFFSET % 4096 )) -eq 0 ] || { echo "NO EJECUTADO: DESPLAZAMIENTO debe ser multiplo de 4096 (recibido $OFFSET)."; return; }
    [ "$OFFSET" -ge 1048576 ] || { echo "NO EJECUTADO: DESPLAZAMIENTO < 1 MiB: ahi estan el sector de arranque, la tabla de particiones y las FAT."; return; }
    paginas=$(( SIZE / 4096 ))
    [ "$(id -u)" -eq 0 ] || { echo "NO EJECUTADO: ejecuta con sudo."; return; }
    [ -b "$DEV" ] || [ -n "${DEV_FALSO:-}" ] || { echo "NO EJECUTADO: no existe $DEV (¿tarjeta puesta y detectada?)."; return; }
    local tam ro
    tam="${DEV_TAM:-$(blockdev --getsize64 "$DEV" 2>/dev/null || echo 0)}"
    [ "$tam" -gt 0 ] || { echo "NO EJECUTADO: no pude leer el tamano de $DEV."; return; }
    [ $(( OFFSET + SIZE )) -le "$tam" ] || { echo "NO EJECUTADO: la zona ($OFFSET + $SIZE = $(( OFFSET + SIZE ))) sale del dispositivo ($tam bytes)."; return; }
    echo "dispositivo: $tam bytes; zona $OFFSET..$(( OFFSET + SIZE )) (sector $(( OFFSET / 512 )))"
    if [ -z "${DEV_FALSO:-}" ]; then
        ro="$(blockdev --getro "$DEV" 2>/dev/null)"
        [ "$ro" = 0 ] || { echo "NO EJECUTADO: el dispositivo esta protegido contra escritura (ro=$ro)."; return; }
        if grep -qE "^$DEV(p[0-9]+)? " /proc/mounts || [ -n "$(lsblk -no MOUNTPOINTS "$DEV" 2>/dev/null | tr -d ' \n')" ]; then
            echo "NO EJECUTADO: $DEV tiene algo montado; desmontalo (umount) antes de escribir en la tarjeta."
            return
        fi
    fi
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
    [ -e "$P/dma_arm_write" ] && [ -e "$P/dma_arm" ] || { echo "NO EJECUTADO: este alcor no tiene dma_arm_write (modulo antiguo)."; return; }
    local ud sa va aw ar
    ud="$(cat $P/use_dma)"; sa="$(cat $P/dma_solo_armado 2>/dev/null || echo N)"; va="$(cat $P/dma_verify_addr 2>/dev/null || echo Y)"
    aw="$(cat $P/dma_arm_write)"; ar="$(cat $P/dma_arm)"
    echo "use_dma=$ud dma_solo_armado=$sa dma_arm=$ar dma_arm_write=$aw"
    [ "$ud" = 2 ]  || { echo "NO EJECUTADO: hace falta use_dma=2 (es $ud; el modulo lo fuerza a 0 sin IOMMU de traduccion)."; return; }
    { [ "$sa" = Y ] || [ "$va" = N ]; } || { echo "NO EJECUTADO: hace falta el modo armado (carga con dma_solo_armado=1)."; return; }
    [ "$aw" = 0 ] && [ "$ar" = 0 ] || { echo "NO EJECUTADO: dma_arm/dma_arm_write ya estan armados; reinicia el modulo."; return; }
    local mp_orig
    mp_orig="$(cat $P/dma_max_pages)"
    if [ "$mp_orig" -lt "$paginas" ]; then
        echo "dma_max_pages=$mp_orig < $paginas: lo subo durante la prueba (se restaura al salir)"
        MP_RESTAURAR="$mp_orig"; echo "$paginas" > "$P/dma_max_pages"
    fi
    local ig tipo
    ig="$SYSPCI/$PCI/iommu_group"
    [ -e "$ig" ] || { echo "NO EJECUTADO: $PCI no tiene iommu_group (IOMMU desactivada)."; return; }
    tipo="$(cat "$ig/type" 2>/dev/null)"
    case "$tipo" in DMA|DMA-FQ) echo "IOMMU: grupo $(basename "$(readlink -f "$ig")"), tipo $tipo";;
        *) echo "NO EJECUTADO: el grupo IOMMU es '$tipo' (se exige DMA o DMA-FQ)."; return;; esac
    local bar0 bar0_f
    bar0="$(setpci -s $BDF BASE_ADDRESS_0 2>/dev/null)"
    echo "BAR0 antes: ${bar0:-?}"
    [ -z "$bar0" ] || [ "$bar0" = "$(bar0_esperado)" ] || { echo "NO EJECUTADO: BAR0=$bar0 (se esperaba $(bar0_esperado); el chip se reinicio: reinicia el equipo)."; return; }

    local cur
    cur="$(journalctl -k -n 0 --show-cursor --no-pager 2>/dev/null | sed -n 's/^-- cursor: //p')"

    # ---- 3. original por PIO (dos veces) y copia en logs/
    local H0b rc
    H0="$(lee)"; rc=$?
    [ "$rc" = 0 ] || { echo "NO EJECUTADO: la lectura PIO del original fallo (rc=$rc)."; return; }
    H0b="$(lee)"
    [ "$H0" = "$H0b" ] || { echo "NO EJECUTADO: la lectura PIO del original no es estable."; return; }
    timeout 60 dd if="$DEV" of="$BK" bs="$SIZE" count=1 skip="$OFFSET" iflag="skip_bytes$DIRECT" status=none \
        || { echo "NO EJECUTADO: no pude guardar la copia en $BK."; return; }
    [ "$(stat -c %s "$BK")" = "$SIZE" ] && [ "$(hashes_archivo "$BK")" = "$H0" ] \
        || { echo "NO EJECUTADO: la copia $BK no coincide con la lectura del original; no escribo."; return; }
    echo "copia del original guardada y verificada: $BK ($SIZE B)"
    echo "original sha256 global: $(sha256sum <<<"$H0" | cut -c1-64)"

    # ---- 4. patron conocido, distinto del original
    local p H1
    TMPD="$(mktemp -d)"
    for (( p = 0; p < paginas; p++ )); do
        yes "$(printf 'ALCOR-DMA-ESCRITURA pagina=%05d patron=%08x' "$p" $(( (p * 2654435761 + 12345) & 0xffffffff )))" | head -c 4096
    done > "$TMPD/patron.bin"
    [ "$(stat -c %s "$TMPD/patron.bin")" = "$SIZE" ] || { echo "NO EJECUTADO: el patron no tiene $SIZE bytes."; return; }
    H1="$(hashes_archivo "$TMPD/patron.bin")"
    if [ "$H1" = "$H0" ] || [ -n "$(comm -12 <(sort <<<"$H0") <(sort <<<"$H1"))" ]; then
        echo "NO EJECUTADO: alguna pagina del patron coincide con el original (la prueba no distinguiria); elige otra zona."; return
    fi
    echo "patron sha256 global : $(sha256sum <<<"$H1" | cut -c1-64)"

    # ---- 5. escritura armada por DMA
    local antes despues pm0 cm0 eio0 pm1 cm1 eio1 ar2 hpost
    antes="$(cat $P/stat_dma_armed_done)"
    pm0="$(cat $P/stat_dma_ptr_mismatch 2>/dev/null || echo 0)"; cm0="$(cat $P/stat_dma_cnt_mismatch 2>/dev/null || echo 0)"; eio0="$(cat $P/stat_dma_eio 2>/dev/null || echo 0)"
    ESCRIBIO=1
    echo 1 > "$P/dma_arm_write"
    echo "dma_arm_write=1; escribiendo el patron ($paginas paginas) por DMA ..."
    escribe "$TMPD/patron.bin"; rc=$?
    ar2="$(cat $P/dma_arm_write 2>/dev/null)"
    echo 0 > "$P/dma_arm_write" 2>/dev/null
    despues="$(cat $P/stat_dma_armed_done 2>/dev/null)"
    pm1="$(cat $P/stat_dma_ptr_mismatch 2>/dev/null || echo 0)"; cm1="$(cat $P/stat_dma_cnt_mismatch 2>/dev/null || echo 0)"; eio1="$(cat $P/stat_dma_eio 2>/dev/null || echo 0)"
    bar0_f="$(setpci -s $BDF BASE_ADDRESS_0 2>/dev/null)"
    echo "dd de escritura rc=$rc   BAR0 despues: ${bar0_f:-?}"

    # ---- 6. lectura PIO de lo escrito
    hpost="$(lee)"
    if [ "$hpost" = "$H1" ]; then echo "lo escrito, leido por PIO, es IDENTICO al patron."
    elif [ "$hpost" = "$H0" ]; then echo "la zona sigue igual que el ORIGINAL (la escritura no llego a la tarjeta)."
    else echo "lo leido NO coincide ni con el patron ni con el original; paginas distintas del patron (desde 0):$(paste -d' ' <(printf '%s\n' "$H1") <(printf '%s\n' "$hpost") | awk '$1 != $2 { printf " %d", NR - 1 }')"; fi

    # ---- 7. restauracion (siempre) y verificacion
    local restaurado=1
    restaurar || restaurado=0
    journalctl --sync >/dev/null 2>&1 || true
    sleep 1

    # ---- 8. journal y analisis
    local jl
    if [ -n "$cur" ]; then jl="$(journalctl -k --after-cursor="$cur" -o short-monotonic --no-pager 2>&1)"
    else jl="$(journalctl -k --since "-5min" -o short-monotonic --no-pager 2>&1)"; fi
    echo
    echo "stat_dma_armed_done: $antes -> $despues     dma_arm_write tras la escritura: $ar2"
    echo "stat_dma_ptr_mismatch: $pm0 -> $pm1   stat_dma_cnt_mismatch: $cm0 -> $cm1   stat_dma_eio: $eio0 -> $eio1"
    echo "--- journalctl -k (DMAR|AER|DPC|alcor-fix|IOMMU) desde el inicio de la prueba ---"
    grep -Ei 'DMAR|IO_PAGE_FAULT|AER|DPC|alcor-fix|pcieport|iommu|Bus Error' <<<"$jl" | sed 's/ [^ ]* kernel: / /' | cut -c1-230
    echo "--- dev_info de la peticion armada ---"
    if grep -q 'DMA armado' <<<"$jl"; then grep 'DMA armado' <<<"$jl" | sed 's/ [^ ]* kernel: / /'; else echo "(ninguna)"; fi
    echo
    echo "--- analisis de la direccion ---"
    local hubo_fallo=0
    analiza_journal "$jl" || hubo_fallo=1
    [ "$hubo_fallo" = 1 ] || echo "(sin fallo DMAR/AER/DPC)"
    echo
    local tms n_t i arg_esp
    arg_esp="$(printf '0x%08x' $(( OFFSET / 512 )))"
    mapfile -t tms < <(tiempos_cmd 25 "$arg_esp")
    n_t=${#tms[@]}
    if [ "$n_t" -gt 0 ]; then
        printf 'Tiempos CMD25 (request -> done) del sector %d:' $(( OFFSET / 512 ))
        for (( i = 0; i < n_t; i++ )); do
            local mbs
            mbs="$(awk -v b="$SIZE" -v ms="${tms[$i]}" 'BEGIN { if (ms > 0) printf "%.1f", b / (ms / 1000) / 1e6; else print "?" }')"
            if [ "$i" -eq 0 ]; then printf ' %s ms = %s MB/s (armada/DMA)' "${tms[$i]}" "$mbs"; else printf ' %s ms = %s MB/s (PIO, restauracion)' "${tms[$i]}" "$mbs"; fi
        done
        echo; echo
    fi

    # ---- 9. veredicto
    local ini fin_l
    ini="$(grep 'DMA armado: CMD' <<<"$jl" | head -n1)"
    fin_l="$(grep 'DMA armado terminado' <<<"$jl" | head -n1)"
    if [ "$restaurado" = 0 ]; then
        echo "LA RESTAURACION FALLO: la zona puede no ser la original (ver arriba el comando para restaurar desde la copia)."
        fin "DMA FALLO" 1; return
    fi
    if [ "$ar2" = 1 ]; then
        echo "la escritura armada no hizo DMA (dma_arm_write seguia en 1: la escritura no fue elegible); desarmado."
        return
    fi
    if [ -z "$ini" ] && [ "$hubo_fallo" = 0 ]; then
        echo "no consta ninguna peticion armada en el journal (el DMA no se mapeo o no hubo CMD25)."
        return
    fi
    if [ -n "$ini" ] && ! grep -q "CMD25 arg=$arg_esp" <<<"$ini"; then
        echo "el armado lo gasto otra escritura (no CMD25 arg=$arg_esp): $ini"
        fin "DMA NO EJECUTADO" 2; return
    fi
    if [ "$hubo_fallo" = 1 ]; then
        echo "se detecto un fallo (AER/DPC/DMAR/reinicio del chip); ver el analisis de la direccion arriba."
        fin "DMA FALLO" 1; return
    fi
    if [ "$rc" != 0 ]; then echo "dd de la escritura por DMA fallo (rc=$rc; 124 = timeout de 60 s)."; fin "DMA FALLO" 1; return; fi
    if [ -z "$fin_l" ]; then echo "el DMA armado no termino (no consta 'DMA armado terminado')."; fin "DMA FALLO" 1; return; fi
    if ! grep -q "CMD25 arg=$arg_esp cmd_err=0 data_err=0 bytes=$SIZE " <<<"$fin_l"; then
        echo "el DMA armado termino con error: $fin_l"; fin "DMA FALLO" 1; return
    fi
    if [ -n "$bar0" ] && [ "$bar0_f" != "$bar0" ]; then echo "BAR0 cambio ($bar0 -> $bar0_f): el chip se reinicio."; fin "DMA FALLO" 1; return; fi
    local irqbuf irqdma pg_fin fallo_dma
    irqbuf="$(sed -n 's/.*irq_buf_pio=\([0-9]*\).*/\1/p' <<<"$fin_l" | head -n1)"
    irqdma="$(sed -n 's/.*irq_dma_end=\([0-9]*\).*/\1/p' <<<"$fin_l" | head -n1)"
    pg_fin="$(sed -n 's/.*paginas=\([0-9]*\) rearmadas.*/\1/p' <<<"$fin_l" | head -n1)"
    fallo_dma="$(sed -n 's/.*dma_fallo=\([0-9]*\).*/\1/p' <<<"$fin_l" | head -n1)"
    if [ "$fallo_dma" = 1 ]; then echo "el DMA fallo al re-armar una pagina (dma_fallo=1; -EIO inmediato): $fin_l"; fin "DMA FALLO" 1; return; fi
    grep -q 'dma_hecho=1' <<<"$fin_l" || echo "aviso: el dev_info dice dma_hecho=0 (inconsistente con un DMA)."
    if [ "$hpost" != "$H1" ]; then
        echo "el DMA termino sin error pero la zona NO contiene el patron (ver arriba)."
        fin "DMA FALLO" 1; return
    fi
    if [ -z "$irqbuf" ]; then echo "el patron esta escrito pero el modulo no informa irq_buf_pio: no puedo descartar que fuera PIO."; fin "DMA NO EJECUTADO" 2; return; fi
    if [ "$irqbuf" != 0 ]; then echo "el patron esta escrito pero hubo $irqbuf IRQ de buffer PIO: los datos salieron por PIO, no se prueba el DMA."; fin "DMA FALLO" 1; return; fi
    echo "escritura por DMA ($paginas paginas): el patron leido por PIO es identico, sin IRQ de buffer PIO, sin DMAR/AER/DPC; zona restaurada y verificada."
    [ "$pg_fin" = "$paginas" ] || echo "aviso: el modulo informa paginas=${pg_fin:-?}, se esperaban $paginas."
    [ "$irqdma" = "$paginas" ] || echo "aviso: irq_dma_end=${irqdma:-?}, se esperaban $paginas (una por pagina)."
    [ "$despues" != "$antes" ] || echo "aviso: stat_dma_armed_done no subio ($antes -> $despues)."
    [ "$pm1" = "$pm0" ] || echo "aviso: el puntero MMIO 0x00 no valio pagina+0x1000 en $(( pm1 - pm0 )) DMA_END."
    [ "$cm1" = "$cm0" ] || echo "aviso: el contador MMIO 0x05 no valio 1 en $(( cm1 - cm0 )) re-armados."
    fin "DMA OK" 0
}

mkdir -p "$DIR/logs"
RESF="$(mktemp)"
{ principal; printf '%s %s\n' "$CODIGO" "$RES" > "$RESF"; } 2>&1 | tee "$LOG"
read -r CODIGO RES < "$RESF"; rm -f -- "$RESF"
echo
echo "RESULTADO: $RES" | tee -a "$LOG"
echo "(log: $LOG; copia del original, si se llego a guardar: $BK)"
exit "$CODIGO"
