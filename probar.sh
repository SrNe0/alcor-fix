#!/usr/bin/env bash
# Prueba de los modulos alcor_pci/alcor modificados (alcor-fix).
# Uso:  sudo ./probar.sh [segundos_de_espera]      (por defecto 15)
# Parametros opcionales de los modulos (sin recompilar), por variable de entorno:
#   sudo PARAMS_ALCOR="pwr_off_ms=100 cmd_delay_us=0" ./probar.sh 20
#
# VERBOSE=1 activa TODOS los dev_dbg (tambien los originales por comando y por bloque):
#   sudo VERBOSE=1 ./probar.sh
#
# Hace: comprueba que no hay nada de mmcblk montado -> guarda la hora de inicio ->
# descarga alcor y alcor_pci -> carga los de src/ con dynamic debug -> espera ->
# extrae el log del kernel con journalctl -k --since y guarda:
#   logs/AAAAMMDD-HHMMSS.txt            COMMAND/BAR0/LnkCtl (setpci), log filtrado
#                                        (alcor|mmc|aer), lsblk y un resumen
#   logs/AAAAMMDD-HHMMSS.journal.txt    log completo del kernel desde el inicio
# Siempre prueba los DOS modulos de src/: si udev carga otro alcor (DKMS/kernel) entre
# medias, se descarga y se carga el de src/; despues se verifica por srcversion y se
# aborta si no coinciden. NO monta ni lee ningun dispositivo de bloque.
# Para volver a los modulos del kernel: rmmod alcor; rmmod alcor_pci; modprobe alcor
set -u

DIR="$(dirname "$(readlink -f "$0")")"
# alcor-fix hp15dk1-fixes: detect the reader instead of the author's 02:00.0 (override: DEV=bb:dd.f)
DEV="${DEV:-$(lspci -n -d 1aea:6625 2>/dev/null | awk 'NR==1{print $1}')}"
[ -n "$DEV" ] || { echo "ABORTO: no encuentro un AU6625 (1aea:6625) en lspci; pasa DEV=bb:dd.f" >&2; exit 1; }
# root port = upstream bridge of the reader (override: RP=bb:dd.f)
RP="${RP:-$(basename "$(dirname "$(readlink -f "/sys/bus/pci/devices/0000:$DEV")")" | sed 's/^0000://')}"
ESPERA="${1:-15}"
PARAMS_ALCOR_PCI="${PARAMS_ALCOR_PCI:-}"
PARAMS_ALCOR="${PARAMS_ALCOR:-}"
STAMP="$(date +%Y%m%d-%H%M%S)"
LOG="$DIR/logs/$STAMP.txt"
RAW="$DIR/logs/$STAMP.journal.txt"
CTL=/sys/kernel/debug/dynamic_debug/control
# Dynamic debug de alcor. Por defecto se apagan los dev_dbg originales que salen
# por bloque o por comando ("PIO, read block size", "send CMD", "xfer ctrl",
# "RSP0", "prepare DATA"); quedan los alcor-fix, "CMDn done", set_ios, etc.
VERBOSE="${VERBOSE:-0}"
FUNCS_RUIDOSAS="alcor_trf_block_pio alcor_send_cmd alcor_prepare_data alcor_cmd_irq_done"
if [ "$VERBOSE" = 1 ]; then
    DYN_ALCOR='dyndbg=+p'
else
    DYN_ALCOR='dyndbg="+p'
    for f in $FUNCS_RUIDOSAS; do DYN_ALCOR+=";func $f -p"; done
    DYN_ALCOR+='"'
fi

[ "$(id -u)" -eq 0 ] || { echo "Ejecuta con sudo." >&2; exit 1; }
for f in alcor_pci.ko alcor.ko; do
    [ -f "$DIR/src/$f" ] || { echo "Falta src/$f: ejecuta make en src/." >&2; exit 1; }
done
mkdir -p "$DIR/logs"

# Los .ko estan versionados en git: no probar binarios viejos o de otro kernel.
for m in alcor_pci alcor; do
    for f in "$DIR/src/$m.c" "$DIR/src/alcor_pci.h"; do
        [ "$f" -nt "$DIR/src/$m.ko" ] && { echo "ABORTO: $(basename "$f") es mas nuevo que src/$m.ko; ejecuta make en src/." >&2; exit 1; }
    done
    VM="$(modinfo -F vermagic "$DIR/src/$m.ko" 2>/dev/null | cut -d' ' -f1)"
    [ "$VM" = "$(uname -r)" ] || { echo "ABORTO: src/$m.ko es para el kernel '$VM', no para $(uname -r); ejecuta make en src/." >&2; exit 1; }
done

# use_dma != 0 sin IOMMU: un TLP de DMA equivocado escribiria en RAM de verdad
# (con la IOMMU activa se bloquea y queda en el log). Se exige iommu_group.
USE_DMA="$(printf '%s\n' $PARAMS_ALCOR | sed -n 's/^use_dma=//p' | tail -n1)"
SIN_IOMMU="$(printf '%s\n' $PARAMS_ALCOR | sed -n 's/^dma_sin_iommu=//p' | tail -n1)"
case "$SIN_IOMMU" in 1|Y|y) SIN_IOMMU=1;; *) SIN_IOMMU=0;; esac
BOUNCE="$(printf '%s\n' $PARAMS_ALCOR | sed -n 's/^dma_bounce=//p' | tail -n1)"
# 0.7: sin parametros el modulo decide solo (familia 6625: use_dma=1 y dma_bounce=2). Para las comprobaciones se asume eso;
# para probar PIO hay que pasar use_dma=0 expresamente.
[ -z "$USE_DMA" ] && USE_DMA=1
[ -z "$BOUNCE" ] && [ "$USE_DMA" = 1 ] && BOUNCE=2
case "$BOUNCE" in 1|2) ;; -1) BOUNCE=0;; *) BOUNCE=0;; esac
if [ -n "$USE_DMA" ] && [ "$USE_DMA" != 0 ] && [ "$BOUNCE" != 0 ]; then
    # dma_bounce: el chip solo ve un bufer propio por debajo de 4 GiB; no se exige IOMMU de traduccion (sin ella, o con
    # dma_bounce=2, el modulo usa el bufer; si no puede reservarlo cae a PIO y esto se comprueba mas abajo).
    echo "dma_bounce=$BOUNCE: no se exige IOMMU de traduccion. Grupo IOMMU de 0000:$DEV: $(cat "/sys/bus/pci/devices/0000:$DEV/iommu_group/type" 2>/dev/null || echo 'sin grupo (sin IOMMU)')"
elif [ -n "$USE_DMA" ] && [ "$USE_DMA" != 0 ] && [ "$SIN_IOMMU" = 1 ]; then
    echo "AVISO: dma_sin_iommu=1: se omite la comprobacion de la IOMMU; un DMA con direccion equivocada escribiria en RAM." >&2
elif [ -n "$USE_DMA" ] && [ "$USE_DMA" != 0 ]; then
    if [ ! -e "/sys/bus/pci/devices/0000:$DEV/iommu_group" ]; then
        echo "ABORTO: use_dma=$USE_DMA pero 0000:$DEV no tiene iommu_group (IOMMU desactivada)." >&2
        echo "        Activa la IOMMU (intel_iommu=on en la linea de comandos del kernel) y reinicia." >&2
        echo "        Sin IOMMU, un DMA con direccion equivocada escribiria en memoria del sistema." >&2
        exit 1
    fi
    # El grupo debe TRADUCIR (DMA / DMA-FQ). Con 'identity' (iommu=pt, passthrough) hay
    # iommu_group pero el dispositivo ve la RAM sin traduccion ni proteccion.
    TIPO_IOMMU="$(cat "/sys/bus/pci/devices/0000:$DEV/iommu_group/type" 2>/dev/null)"
    case "$TIPO_IOMMU" in
        DMA|DMA-FQ) ;;
        *)
            echo "ABORTO: use_dma=$USE_DMA pero el grupo IOMMU de 0000:$DEV es de tipo '${TIPO_IOMMU:-desconocido}' (se exige DMA o DMA-FQ)." >&2
            echo "        Con 'identity' el dispositivo accede a la RAM sin traduccion: quita iommu=pt / iommu.passthrough=1." >&2
            exit 1 ;;
    esac
    echo "IOMMU: 0000:$DEV en iommu_group $(basename "$(readlink -f "/sys/bus/pci/devices/0000:$DEV/iommu_group")") (tipo $TIPO_IOMMU)"
fi

# 1. Nada de mmcblk montado (la tarjeta puede llevar el sistema de archivos
#    directamente en /dev/mmcblk0, sin particiones).
MONTADO="$(grep -E '^/dev/mmcblk[0-9]+(p[0-9]+)? ' /proc/mounts || true)"
if [ -n "$MONTADO" ]; then
    echo "ABORTO: hay dispositivos mmcblk montados; desmontalos antes (umount):" >&2
    echo "$MONTADO" >&2
    exit 1
fi

pci() {   # setpci de un dispositivo: pci <dev> <registro...>
    local d="$1"; shift
    local r; r="$(setpci -s "$d" "$@" 2>&1)" || r="ERROR: $r"
    echo "$r"
}
estado() {  # $1 = etiqueta
    echo "--- $1 ---"
    echo "$DEV COMMAND         = $(pci $DEV COMMAND)"
    echo "$DEV BASE_ADDRESS_0  = $(pci $DEV BASE_ADDRESS_0)"
    echo "$DEV LnkCtl          = $(pci $DEV CAP_EXP+10.w)"
    echo "$RP  LnkCtl          = $(pci $RP CAP_EXP+10.w)"
}

# El chip ya reiniciado (BAR0 distinto del asignado por el BIOS) invalida la prueba.
# expected BAR0 = the address the kernel assigned (sysfs resource) + the read-only type bits
# (was the author's fixed b4400004; override: BAR0_ESPERADO=xxxxxxxx)
BAR0_ACTUAL="$(pci $DEV BASE_ADDRESS_0)"
if [ -z "${BAR0_ESPERADO:-}" ]; then
    _start="$(awk 'NR==1{print $1}' "/sys/bus/pci/devices/0000:$DEV/resource")"
    BAR0_ESPERADO="$(printf '%08x' $(( (_start & 0xfffffff0) | (0x$BAR0_ACTUAL & 0xf) )))"
fi
if [ "$BAR0_ACTUAL" != "$BAR0_ESPERADO" ]; then
    echo "ABORTO: BASE_ADDRESS_0 de $DEV es '$BAR0_ACTUAL', se esperaba $BAR0_ESPERADO." >&2
    echo "El chip ya esta reiniciado y la prueba no vale. Apaga del todo y arranca en frio." >&2
    exit 1
fi

INICIO="$(date '+%Y-%m-%d %H:%M:%S')"

# Compara el srcversion de lo que hay cargado (/sys/module) con el de src/*.ko.
verificar_modulos() {
    local m want have ok=0
    for m in alcor_pci alcor; do
        want="$(modinfo -F srcversion "$DIR/src/$m.ko" 2>/dev/null)"
        have="$(cat /sys/module/$m/srcversion 2>/dev/null)"
        if [ -n "$want" ] && [ "$want" = "$have" ]; then
            echo "$m: cargado = src/  (srcversion $have)"
        else
            echo "$m: NO coincide  cargado='${have:-ninguno}'  src='${want:-?}'"
            ok=1
        fi
    done
    return $ok
}

# BLOQUEO_UDEV: en cuanto alcor_pci crea el hijo alcor_sdmmc, udev carga SU 'alcor'
# (updates/dkms o el del kernel) por el alias de la plataforma, y nuestro insmod
# fallaba con "File exists". Para que no lo cargue se crea un archivo temporal en
# /run/modprobe.d (tmpfs; se pierde al reiniciar; nada en /etc) con un 'install'
# que falla. insmod no pasa por modprobe, asi que no le afecta. Se borra al salir
# (EXIT, Ctrl+C, kill); si el script muriese por SIGKILL, borrar el archivo a mano.
BLOQUEO_UDEV=/run/modprobe.d/zz-alcor-fix-probar.conf
limpiar_bloqueo() { rm -f -- "$BLOQUEO_UDEV"; }
trap limpiar_bloqueo EXIT
trap 'exit 130' INT TERM HUP
mkdir -p /run/modprobe.d
printf '%s\n' '# creado por probar.sh; se borra al terminar' 'blacklist alcor' 'install alcor /bin/false' > "$BLOQUEO_UDEV"

{
    echo "# probar.sh $(date -Is)  kernel $(uname -r)  espera ${ESPERA}s"
    echo "# inicio (journalctl --since): $INICIO   VERBOSE=$VERBOSE"
    echo "# modulos: $(modinfo -F version "$DIR/src/alcor_pci.ko") / $(modinfo -F version "$DIR/src/alcor.ko")"
    echo "bloqueo de udev: $BLOQUEO_UDEV (install alcor /bin/false), se borra al salir"
    estado "ANTES de descargar"

    echo "--- descarga ---"
    rmmod alcor 2>&1 || echo "(rmmod alcor: no cargado o en uso)"
    rmmod alcor_pci 2>&1 || echo "(rmmod alcor_pci: no cargado o en uso)"
    if lsmod | grep -qE '^(alcor|alcor_pci) '; then
        echo "ABORTO: sigue cargado alcor/alcor_pci (en uso). No cargo los nuevos."
        lsmod | grep -E '^(alcor|alcor_pci) '
        exit 1
    fi
    estado "tras descargar"

    echo "--- carga ---"
    echo "params alcor_pci: dyndbg=+p trace=1 $PARAMS_ALCOR_PCI"
    echo "params alcor:     $DYN_ALCOR $PARAMS_ALCOR"
    insmod "$DIR/src/alcor_pci.ko" dyndbg=+p trace=1 $PARAMS_ALCOR_PCI 2>&1 \
        || { echo "ABORTO: no pude cargar src/alcor_pci.ko"; exit 1; }
    # udev no puede cargar otro alcor (ver BLOQUEO_UDEV arriba), asi que este insmod
    # no deberia fallar con "File exists". Si falla, hay algo cargando alcor por otra
    # via: se aborta SIN hacer rmmod, porque descargar un alcor que esta inicializando
    # la tarjeta cuelga el rmmod (con el alcor de DKMS 0.1 hasta ~267 s).
    # A veces udev carga su alcor (DKMS/kernel) a pesar del bloqueo: su contexto de libkmod solo relee la
    # configuracion si cambia un directorio que ya existia cuando arranco, y /run/modprobe.d puede no
    # haber existido entonces (visto el 20-dic-2026, logs/20261220-083055.txt). Si "File exists" y lo cargado
    # NO es el de src/, se descarga ese (con limite de tiempo: no se espera mas de 120 s) y se reintenta.
    WANT="$(modinfo -F srcversion "$DIR/src/alcor.ko")"
    cargado=0
    for intento in 1 2 3; do
        if insmod "$DIR/src/alcor.ko" "$DYN_ALCOR" $PARAMS_ALCOR 2>&1; then cargado=1; break; fi
        HAVE="$(cat /sys/module/alcor/srcversion 2>/dev/null)"
        if [ -z "$HAVE" ]; then echo "(insmod fallo y alcor no esta cargado: reintento $intento)"; sleep 1; continue; fi
        if [ "$HAVE" = "$WANT" ]; then echo "ya estaba cargado el de src/ (srcversion $HAVE)"; cargado=1; break; fi
        echo "alcor cargado por otra via (srcversion $HAVE, no es src/ $WANT): rmmod alcor y reintento $intento/3"
        timeout 120 rmmod alcor 2>&1 || { echo "ABORTO: no pude descargar el alcor ajeno (rmmod fallo o tardo > 120 s)"; exit 1; }
    done
    [ "$cargado" = 1 ] || { echo "ABORTO: no pude cargar src/alcor.ko (srcversion cargado: $(cat /sys/module/alcor/srcversion 2>/dev/null || echo ninguno))"; exit 1; }
    echo "insmod src/alcor.ko: ok"
    # Verificacion: los dos modulos cargados deben ser los de src/ (mismo srcversion)
    echo "--- verificacion de los modulos cargados ---"
    if ! verificar_modulos; then
        echo "ABORTO: los modulos cargados NO son los de src/ (prueba invalida)."
        echo "        Descarga con: rmmod alcor; rmmod alcor_pci"
        exit 1
    fi
    # El modulo puede forzar use_dma=0 al cargar (sin IOMMU de traduccion)
    if [ -n "$USE_DMA" ] && [ "$USE_DMA" != 0 ]; then
        USE_DMA_REAL="$(cat /sys/module/alcor/parameters/use_dma 2>/dev/null)"
        if [ "$USE_DMA_REAL" != "$USE_DMA" ]; then
            echo "ABORTO: pediste use_dma=$USE_DMA pero el modulo quedo con use_dma=${USE_DMA_REAL:-?} (lo fuerza a 0 sin IOMMU de traduccion; ver 'alcor-fix' en el journal)."
            exit 1
        fi
        echo "use_dma efectivo: $USE_DMA_REAL"
    fi
    # dma_bounce=1 (o 2 sin IOMMU de traduccion): el modulo debe haber reservado el bufer; si no, la prueba no vale
    if [ "$BOUNCE" != 0 ]; then
        BP="$(cat /sys/module/alcor/parameters/dma_bounce 2>/dev/null)"
        BL="$(journalctl -k --since "$INICIO" --no-pager 2>/dev/null | grep -c 'alcor-fix: bufer intermedio de')"
        TIPO_B="$(cat "/sys/bus/pci/devices/0000:$DEV/iommu_group/type" 2>/dev/null)"
        echo "dma_bounce efectivo: ${BP:-?}; lineas 'bufer intermedio de' en el journal: $BL"
        if [ "$BP" != "$BOUNCE" ]; then echo "ABORTO: pediste dma_bounce=$BOUNCE y el modulo quedo con ${BP:-?}."; exit 1; fi
        case "$TIPO_B" in DMA|DMA-FQ) NEED=$([ "$BOUNCE" = 1 ] && echo 1 || echo 0);; *) NEED=1;; esac
        if [ "$NEED" = 1 ] && [ "$BL" = 0 ]; then
            echo "ABORTO: no hay bufer intermedio (mira 'alcor-fix' en el journal): sin el bufer y sin IOMMU de traduccion el modulo esta en PIO y la prueba no vale."
            exit 1
        fi
    fi
    # Refuerzo (si hay debugfs) y comprobacion de que el mensaje por bloque esta apagado
    if [ -e "$CTL" ]; then
        if [ "$VERBOSE" != 1 ]; then
            for f in $FUNCS_RUIDOSAS; do echo "module alcor func $f -p" > "$CTL" 2>/dev/null; done
        fi
        echo "dynamic debug (estado de las funciones ruidosas):"
        for f in $FUNCS_RUIDOSAS; do echo "    $(grep -m1 " $f" "$CTL" | cut -c1-110)"; done
    else
        echo "(sin $CTL: no puedo comprobar el estado de dynamic debug)"
    fi
    echo "Esperando ${ESPERA}s (inserta la tarjeta ahora si no esta puesta)..." >&2
    sleep "$ESPERA"
    estado "DESPUES de cargar y esperar"

    # Log del kernel desde el inicio, via journalctl (no depende del buffer circular)
    journalctl --sync >/dev/null 2>&1 || true
    sleep 1
    journalctl -k --since "$INICIO" -o short-monotonic --no-pager > "$RAW" 2>&1

    FILTRADO="$(mktemp)"
    if [ "$(grep -c . "$RAW")" -gt 1 ]; then
        grep -Ei 'alcor|mmc|aer' "$RAW" > "$FILTRADO"
        echo
        echo "--- journalctl -k (alcor|mmc|aer): $(wc -l < "$FILTRADO") lineas ---"
    else
        dmesg | grep -Ei 'alcor|mmc|aer' | tail -n 300 > "$FILTRADO"
        echo
        echo "--- JOURNAL VACIO: ultimas 300 lineas de dmesg (alcor|mmc|aer) ---"
    fi
    cat "$FILTRADO"

    echo
    echo "--- lsblk | grep mmc ---"
    lsblk | grep mmc || echo "(ningun dispositivo mmc)"

    # 4. Resumen
    echo
    echo "=================== RESUMEN ==================="
    echo "error -110 (inicializacion): $(grep -c 'error -110' "$FILTRADO")"
    echo "comandos terminados (CMDn done): $(grep -c 'CMD[0-9]* done: err=' "$FILTRADO")"
    echo "CMDn done con err != 0 (veces, comando, error):"
    grep -oE 'CMD[0-9]+ done: err=-?[0-9]+' "$FILTRADO" | grep -vE 'err=0$' | sort | uniq -c | sort -rn \
        | sed 's/^/    /' | grep . || echo "    (ninguno)"
    echo "tarjeta detectada por el nucleo:"
    grep -E 'new .*card at address|card .* removed' "$FILTRADO" | sed 's/^/    /' | grep . || echo "    (ningun 'new ... card')"
    echo "modo de bus final (UHS-I; parametro uhs=$(cat /sys/module/alcor/parameters/uhs 2>/dev/null || echo ?)):"
    grep -E 'new .*(speed|card)|alcor-fix: UHS' "$FILTRADO" | sed 's/^/    /' | grep . || echo "    (sin mensajes de modo ni de UHS)"
    for ios in /sys/kernel/debug/mmc*/ios; do
        [ -r "$ios" ] || continue
        echo "    $ios: $(grep -E 'clock:|timing spec:|signal voltage:|bus width:' "$ios" | tr -s '\t ' ' ' | tr '\n' ';')"
    done
    echo "modulos cargados:"
    verificar_modulos | sed 's/^/    /'
    echo "reinicio del chip detectado: $(grep -c 'REINICIO DEL CHIP' "$FILTRADO")"
    echo "mmcblk0 segun lsblk: $(lsblk -dno NAME,SIZE /dev/mmcblk0 2>/dev/null || echo 'no existe')"
    rm -f "$FILTRADO"
} 2>&1 | tee "$LOG"

echo "Log guardado en $LOG (journal completo: $RAW)" >&2
