#!/usr/bin/env bash
# Vigilante para las pruebas de dma_mode=2 (docs/escalera-dma-mode2.md). Se ejecuta con sudo en OTRA terminal
# mientras se cargan los modulos y se lee la tarjeta. Mira el journal del nucleo en directo; si aparece AER, DPC,
# un TLP mal formado, un fallo de DMA de la IOMMU, el enlace caido o una anomalia del propio driver, avisa
# en grande y crea ABORTADO-REQUIERE-APAGADO.txt (mientras exista, dma2_lectura.sh no lee nada).
# Tambien comprueba cada segundo que el lector sigue respondiendo (VENDOR_ID 1aea). NO toca modulos ni tarjeta.
# Uso: sudo ./dma2_vigilante.sh        (Ctrl-C para terminar)
set -u
DIR="$(dirname "$(readlink -f "$0")")"
source "$DIR/dma2_comun.sh"
PATRON="$ALERTA_RE"
# alcor-fix hp15dk1-fixes: detect the reader instead of the author's 02:00.0 (override: DEV=bb:dd.f)
DEV="${DEV:-$(lspci -n -d 1aea:6625 2>/dev/null | awk 'NR==1{print $1}')}"
[ -n "$DEV" ] || { echo "ABORTO: no encuentro un AU6625 (1aea:6625) en lspci; pasa DEV=bb:dd.f" >&2; exit 1; }
MARCA="$DIR/ABORTADO-REQUIERE-APAGADO.txt"
# AER/DPC/TLP/enlace; IOMMU (DMAR en Intel, AMD-Vi/IO_PAGE_FAULT en AMD); anomalias de alcor-fix
[ "$(id -u)" -eq 0 ] || { echo "Ejecuta con sudo." >&2; exit 1; }
alarma() {
    echo
    echo "################################################################"
    echo "## ALARMA: $1"
    echo "################################################################"
    { date -Is; echo "$1"; } >> "$MARCA"
    echo "Creado $MARCA."
    echo "NO cargues ni descargues modulos (un rmmod con el enlace caido se cuelga)."
    echo "Si el aviso es AER/DPC/TLP/enlace/CHIP 0xff: APAGADO COMPLETO (shutdown, no reinicio), arranca, borra el marcador."
    echo "Si es solo una anomalia del driver con el chip vivo: ver el apartado 'Si salta el vigilante' de la escalera."
}
VID="$(setpci -s "$DEV" VENDOR_ID 2>&1)"
[ "$VID" = "1aea" ] || { echo "$DEV no responde ahora (VENDOR_ID=$VID): no empieces." >&2; exit 1; }
[ -e "$MARCA" ] && echo "AVISO: ya existe $MARCA (una prueba anterior se aborto)."
echo "Vigilando el journal del nucleo y $DEV (patrones: ALERTA_RE de dma2_comun.sh, sin las lineas de inicializacion). Ctrl-C para terminar."
journalctl -k -f -n 0 -o short-monotonic --no-pager 2>/dev/null | while IFS= read -r l; do
    if printf '%s' "$l" | grep -Eq "$PATRON" && ! printf '%s' "$l" | grep -Eq "$EXCLUIR_RE"; then
        echo "$l"
        alarma "journal: $l"
    fi
done &
JP=$!
trap 'kill $JP 2>/dev/null; exit 0' INT TERM
while sleep 1; do
    V="$(setpci -s "$DEV" VENDOR_ID 2>&1)"
    if [ "$V" != "1aea" ]; then alarma "$DEV dejo de responder (VENDOR_ID=$V)"; break; fi
done
wait $JP 2>/dev/null
