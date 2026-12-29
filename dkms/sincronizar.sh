#!/usr/bin/env bash
# Copia las fuentes de ../src al arbol DKMS (no necesita sudo). Ejecutar tras cada cambio en src/.
set -eu
D="$(dirname "$(readlink -f "$0")")"
for f in alcor.c alcor_pci.c alcor_pci.h; do
    cp -v "$D/../src/$f" "$D/alcor-au6625-0.7.2/$f"
done
