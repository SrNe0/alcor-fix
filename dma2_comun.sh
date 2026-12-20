# Funciones comunes de dma2_*.sh (se incluye con "source"; no se ejecuta). Patron unico de alertas del journal del nucleo.
# ALERTA_RE: lo que indica un fallo de enlace/TLP/IOMMU/driver. EXCLUIR_RE: lineas NORMALES de inicializacion que contienen
# las mismas palabras ("AER: enabled with IRQ", "DPC: enabled", resumen de capacidades de DPC, "DMAR: Host address width"...)
# y que no son alertas (en una prueba que dura minutos tras un arranque reciente, o al reanudar, salian como falsos positivos).
ALERTA_RE="AER:|DPC|MalfTLP|Malformed|DMAR.*(fault|DMA Read|DMA Write)|DMAR: \\[|IO_PAGE_FAULT|AMD-Vi.*(Event|fault)|not ready|can't recover|D3cold|CHIP[ =]*(0x)?ff|INT_STATUS=0xffffffff|alcor-fix: dma_mode=2: anomalia|alcor-fix: DMA: (puntero|contador|no pude|el chip termino)|BUG:|Oops|Bad page state|general protection|page dumped because|KASAN|Kernel panic"
EXCLUIR_RE="PME# supported|_OSC:|OS native features|(AER|DPC): [Ee]nabled|DPC: error containment capabilities|AER: .*capab|DMAR: (Host address width|DRHD|RMRR|ATSR|Intel\\(R\\)|Using|Queued|Enabled|IOMMU feature|Unknown|No ATSR|Interrupt|dmar[0-9]|Setting|Prepare|Restrict|Tick|Passthrough|Lazy|Domain)|DMAR-IR:|AMD-Vi: (Found|Extended|Interrupt|Virtual|Using|Detected|IOMMU)"

# (BUG/Oops/Bad page/general protection: sin IOMMU un DMA a una direccion equivocada se veria como corrupcion de memoria, no como un fallo del IOMMU.)

# alertas_desde "<fecha para journalctl --since>": imprime el recuento y, si hay, las primeras lineas. Devuelve 0 si hay 0 alertas
# o si el journal no es legible (sin sudo puede no serlo: entonces lo dice y lo mira el vigilante).
alertas_desde() {
    local desde="$1" J n
    if ! J="$(journalctl -k --since "$desde" --no-pager -o short-monotonic 2>/dev/null)" || [ -z "$J" ]; then
        echo "journal: no legible sin sudo (lo mira el vigilante)"; return 0
    fi
    J="$(printf '%s\n' "$J" | grep -E "$ALERTA_RE" | grep -Ev "$EXCLUIR_RE")"
    n=$(printf '%s' "$J" | grep -c .)
    echo "journal desde el inicio de esta prueba ($desde), sin lineas de inicializacion: $n alertas (AER/DPC/TLP/IOMMU/anomalia)"
    [ "$n" = 0 ] && return 0
    printf '%s\n' "$J" | head -8 | sed 's/^/    /'
    [ "$n" -gt 8 ] && echo "    ... ($((n - 8)) mas)"
    return 1
}
