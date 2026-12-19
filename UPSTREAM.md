# Candidatos a parches upstream (NO enviados; solo la lista)

Cada punto sería un parche independiente contra `drivers/mmc/host/alcor.c` / `drivers/misc/cardreader/alcor_pci.c`
(Linux 7.3.9). Los commits son los de este repositorio donde está el cambio hoy (ver `git show`). El orden va de
lo más sencillo y general a lo que necesita revisión. Antes de enviar cualquiera: rehacerlo sobre el árbol
upstream actual, `scripts/checkpatch.pl`, `Signed-off-by` y probar en el hardware.

## A. Correcciones independientes del AU6625 (no dependen del resto)

1. **`mmc: alcor: remove the host before masking interrupts`** — `alcor_pci_sdmmc_drv_remove()` hace
   `alcor_hw_uninit(host); mmc_remove_host(mmc);` (`linux-7.3.9/alcor.c:1127-1128`): apaga el hardware antes de
   que el núcleo MMC deje de usar el host (una petición o la inicialización en curso queda esperando una IRQ que
   ya no llegará). Orden correcto: cancelar `cd_work` → `mmc_remove_host()` → `alcor_hw_uninit()` →
   `synchronize_irq()` → cancelar `cd_work`/`timeout_work`. Commit `b95fe2b`; análisis en `CAMBIOS.md` 10.1.
   **Listo para enviar** (es el mejor candidato; afecta a todos los modelos).
2. **`mmc: alcor: use system_dfl_wq`** — `schedule_delayed_work()`/`system_wq` están en desuso en el árbol
   actual (reorganización de workqueues). Cambio mecánico en `timeout_work` y `cd_work`. Commit en la «séptima
   tanda» de `CAMBIOS.md`. Comprobar primero si upstream ya lo hizo.
3. **`mmc: alcor: debounce card detect`** — rebote de DETECT_STATUS al insertar la tarjeta (`card removed` →
   `card inserted` a los ~20 ms con reinicialización completa y CMD13 con -ENOMEDIUM). Ventana de 200 ms
   (`mod_delayed_work`) y `alcor_get_cd()` con el estado confirmado. Afecta a cualquier modelo con el mismo
   pin, pero **solo está medido en el AU6625**; pedir pruebas a usuarios de AU6601/AU6621 y justificar el
   retraso de 200 ms en la extracción. Sexta tanda de `CAMBIOS.md`.
4. **IRQ con `INT_STATUS == 0xffffffff`** — dispositivo desaparecido (reinicio del chip): devolver `IRQ_NONE`
   sin más acaba en «irq N: nobody cared» y deshabilita la línea compartida para todos. Mi arreglo enmascara INTx
   con `pci_intx(pdev, 0)`, API **desaconsejada** en el kernel actual: habría que rehacerlo (p. ej. sin tocar
   INTx, devolviendo `IRQ_HANDLED` y marcando el host como muerto, o con la API moderna de IRQ). Commit `414a0d4`.
   **Necesita rediseño.**

## B. Soporte del AU6625 (serie, en este orden; dependen de NOTAS.md)

5. **`misc: alcor_pci: identify the AU6625 (CHIP 0x25) and its variants`** — lectura de REV/CHIP vía 0x7f,
   variantes A (REV 0x28) y B, id PCI 1aea:6625 ya existente o nuevo según el árbol; `ASPM` desactivado antes de
   tocar MMIO (`alcor_aspm_off`). Tabla de «alcor_pci.c» de `CAMBIOS.md`.
6. **`misc: alcor_pci: AU6625 chip init`** (PLL 0x1a5/0x1a8, 0x5a/0x52/0xf1, 0x74).
7. **`mmc: alcor: AU6625 power-on and clock tables`** (`alcor_power_on_6625`, `alcor_set_clock_6625`, pads,
   tiempos 100/50 ms medidos, sin UHS por ahora: `MMC_CAP2_NO_MMC`, se quitan los caps UHS).
8. **`mmc: alcor: page-counter DMA for the AU6625`** — contador de páginas en MMIO 0x05 y dirección en 0x00, **sin**
   escribir 0x0c; re-armado en cada `DMA_END`; fallback a PIO. Requiere que la IOMMU traduzca (el chip hace TLP mal
   formados con direcciones erróneas y la raíz PCIe los rechaza con DPC). Medido 16 MB/s lectura, 4,3 MB/s
   escritura. Para upstream habría que **quitar** el modo armado de diagnóstico, `dma_arm*`, los parámetros
   `stat_*`, `dma_ptr_strict` y la detección de IOMMU en `probe` (el núcleo ya tiene `dma_map_sg`; si el
   dispositivo no puede hacer DMA seguro bastaría con no anunciarlo). Quedan dudas por resolver con el
   fabricante: semántica de MMIO 0x00 como puntero vivo, relación contador ↔ ADMA (0x0c=0x10) y el mapeo con el
   dispositivo PCI (`alcor_dma_dev()`) en vez del hijo MFD (upstream usa `host->dev` en `dma_map_sg`; comprobar
   cuál es correcto con IOMMU en un AU6601/AU6621).
   **Es la parte con más riesgo de regresión; debe ir al final y con `Tested-by` en otros modelos.**

## C. No son para upstream (solo para este árbol)

- Parámetros de diagnóstico (`pio_stats`, `stat_*`, `trace`, `dma_arm*`, `dma_verify_addr`, `dma_max_pages`),
  `alcor_trace()` y la detección de reinicio por BAR0, la restauración de BAR0, el handshake `ALCOR_FIX_ABI`
  entre los dos módulos, `force_variant`, `force_pio` y los scripts de prueba.
- Los parámetros de tiempo (`pwr_off_ms`, `pwr_settle_ms`, `detect_delay_ms`, `cmd_delay_us`): upstream querría
  valores fijos medidos, no parámetros.

## Aviso sobre la procedencia

Los puntos B salen de `NOTAS.md`, no de documentación del fabricante. Antes de proponer nada al kernel hay que
decidir qué se puede citar (cada `Signed-off-by` certifica el origen del código y de los datos de registro).
