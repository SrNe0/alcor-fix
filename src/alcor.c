// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (C) 2018 Oleksij Rempel <linux@rempel-privat.de>
 *
 * Driver for Alcor Micro AU6601 and AU6621 controllers
 */

/* Note: this driver was created without any documentation. Based
 * on sniffing, testing and in some cases mimic of original driver.
 * As soon as some one with documentation or more experience in SD/MMC, or
 * reverse engineering then me, please review this driver and question every
 * thing what I did. 2018 Oleksij Rempel <linux@rempel-privat.de>
 */

#include <linux/delay.h>
#include <linux/pci.h>
#include <linux/module.h>
#include <linux/io.h>
#include <linux/pm.h>
#include <linux/irq.h>
#include <linux/interrupt.h>
#include <linux/platform_device.h>
#include <linux/string_choices.h>

#include <linux/mmc/host.h>
#include <linux/iommu.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/sd.h>

#include "alcor_pci.h"

/*
 * DMA de la familia 6625 en modo de estilo 6621 por paginas (NOTAS 4):
 * 0 = PIO (def.), 1 = DMA en lecturas y escrituras elegibles, 2 = DMA solo en
 * lecturas (produccion). Se fuerza a 0 al cargar si no hay IOMMU de traduccion.
 * Se fija al cargar el modulo. Con 0 rige force_pio como antes.
 */
/*
 * VALORES POR DEFECTO (0.7, NOTAS 11.7): use_dma, uhs, dma_mode, dma_bounce, max_blk_count, dma_seg_max_pages y
 * dma_mode2_writes valen «automatico» (-1; 0 en max_blk_count y dma_seg_max_pages) y se resuelven al cargar segun la familia
 * del chip: en la 6625 son los valores buenos medidos (use_dma=1, uhs=104, dma_mode=2, dma_bounce=2, max_blk_count=8192,
 * dma_seg_max_pages=1024, dma_mode2_writes=1); en otro chip, los seguros de siempre (PIO, sin UHS). Un valor puesto a mano manda.
 * /sys/module/alcor/parameters/ muestra el valor ya resuelto.
 */
static int use_dma = -1;
module_param(use_dma, int, 0444);
MODULE_PARM_DESC(use_dma, "alcor-fix: -1=automatico (def.: 1 en la familia 6625, 0 en otro chip), 0=PIO, 1=DMA en lecturas Y escrituras elegibles (CMD18/CMD25), 2=DMA solo en lecturas (NOTAS 4)");

/*
 * Prueba controlada del DMA (solo con use_dma=2, lecturas). Con
 * dma_verify_addr=0 NO se exige que la direccion escrita en MMIO 0x00 se lea
 * igual (0x00 se lee siempre como 0; NOTAS 4 no dice que sea legible), pero
 * se mantiene la comprobacion del contador. Para limitar el riesgo, en ese
 * modo solo hay DMA en UNA peticion armada: de lectura, 4096 B y una pagina,
 * tras escribir 1 en dma_arm (se desarma sola); el resto va por PIO. Con el
 * valor por defecto (1) nada de esto actua. Ver dma_prueba.sh.
 */
static bool dma_verify_addr = true;
module_param(dma_verify_addr, bool, 0444);
MODULE_PARM_DESC(dma_verify_addr, "alcor-fix: OBSOLETO (la direccion ya no se compara, MMIO 0x00 es el puntero vivo); 0 equivale a dma_solo_armado=1");

/*
 * Escrituras por DMA (SOLO diagnostico, solo con dma_solo_armado=1 y use_dma=2):
 * escribir 1 en dma_arm_write arma la siguiente escritura CMD25 de 1 a
 * dma_max_pages paginas completas (se desarma sola; no la gasta una lectura).
 * use_dma=1 (lecturas y escrituras en produccion) no usa este armado. Ver
 * dma_prueba_escritura.sh (escribe en la tarjeta: hace copia y restaura).
 */
static int dma_arm_write;
module_param(dma_arm_write, int, 0644);
MODULE_PARM_DESC(dma_arm_write, "alcor-fix: con dma_solo_armado=1, escribir 1 arma la siguiente ESCRITURA (CMD25) de 1..dma_max_pages paginas por DMA (se desarma sola; ESCRIBE en la tarjeta)");

static int dma_arm;
module_param(dma_arm, int, 0644);
MODULE_PARM_DESC(dma_arm, "alcor-fix: con dma_verify_addr=0, escribir 1 arma el DMA para la siguiente lectura de 4096 B y 1 pagina (se desarma sola)");

/*
 * MMIO 0x00 NO es de solo escritura ni se puede comparar con lo escrito: es el
 * PUNTERO VIVO del motor DMA (logs 143xxx). Tras escribir X, la lectura da el
 * fin del DMA anterior (X_ant+0x1000) hasta que el motor arranca, y en las
 * paginas re-armadas da X+0x180/0x200/0x400 (ya copiando). Lo util es leerlo
 * en cada DMA_END: debe valer (pagina que acaba) + 0x1000. Con dma_ptr_strict=0
 * (def.) una discrepancia solo se cuenta (stat_dma_ptr_mismatch) y se avisa; con
 * 1 se trata como error de datos (-EIO) inmediato.
 */
static bool dma_ptr_strict;
module_param(dma_ptr_strict, bool, 0644);
MODULE_PARM_DESC(dma_ptr_strict, "alcor-fix: 1=un puntero DMA (MMIO 0x00) distinto de pagina+0x1000 en DMA_END es -EIO; 0=solo contarlo (def.)");

/*
 * Modo de PRODUCCION de lecturas: use_dma=2 hace DMA en todas las lecturas
 * (CMD18) cuyos segmentos son paginas completas de 4 KiB alineadas, hasta el
 * limite de la peticion (max_blk_count, def. 240 -> 30 paginas); el resto, PIO.
 * Modo de DIAGNOSTICO (dma_solo_armado=1, o el antiguo dma_verify_addr=0): solo
 * hace DMA la peticion armada con dma_arm, de hasta dma_max_pages paginas.
 */
/*
 * Seguridad: con la IOMMU en traduccion (dominio DMA/DMA-FQ) un DMA a una
 * direccion equivocada da un fallo DMAR en vez de escribir en RAM. Sin ella
 * (sin IOMMU o dominio 'identity') use_dma != 0 se fuerza a 0 al cargar, salvo
 * que se pase dma_sin_iommu=1 de forma explicita.
 */
static bool dma_sin_iommu;
module_param(dma_sin_iommu, bool, 0444);
MODULE_PARM_DESC(dma_sin_iommu, "alcor-fix: permitir use_dma != 0 aunque el dispositivo no tenga un dominio IOMMU de traduccion (PELIGROSO; def. 0)");

static bool dma_solo_armado;
module_param(dma_solo_armado, bool, 0444);
MODULE_PARM_DESC(dma_solo_armado, "alcor-fix: use_dma=2 solo en la peticion armada con dma_arm (diagnostico, dma_prueba.sh); 0=todas las lecturas elegibles (def.)");

static int dma_max_pages = 1;
module_param(dma_max_pages, int, 0644);
MODULE_PARM_DESC(dma_max_pages, "alcor-fix: SOLO en modo armado: paginas de 4 KiB maximas de la peticion armada (def. 1; tope max_segs = max_blk_count/8, 64 como minimo)");

/*
 * dma_mode (NOTAS.md 10, docs/plan-dma-adma.md): 0 = un armado por pagina de 4 KiB, una IRQ DMA_END por
 * pagina (el comportamiento de siempre); 2 = "tramos": se arma de una vez un tramo de hasta
 * dma_seg_max_pages paginas contiguas en el espacio de DMA (MMIO 0x05 = N paginas, 16 bits, y luego
 * MMIO 0x00 = direccion) y hay una IRQ DMA_END por tramo. No toca MMIO 0x0c. El valor 1 esta reservado
 * para ADMA (no implementado). Solo con IOMMU en traduccion (un dominio identity o sin IOMMU fuerza 0).
 * En modo 2 el IOMMU puede fusionar las paginas de una peticion en un segmento de DMA largo; con
 * dma_mode=0 tambien se aceptan segmentos fusionados, pero se parten en paginas.
 */
static int dma_mode = -1;
module_param(dma_mode, int, 0444);
MODULE_PARM_DESC(dma_mode, "alcor-fix: DMA: -1=automatico (def.: 2 en la 6625 con DMA, si no 0), 0=una pagina por IRQ, 2=tramos de hasta dma_seg_max_pages paginas contiguas por IRQ (sin tocar 0x0c)");

/*
 * Tope duro de paginas por tramo: MMIO 0x05 es de 16 bits (se escribe y se lee con 16 bits), pero
 * el maximo que usa Windows es 16 MiB por tramo = 4096 paginas (NOTAS.md 10.3), asi que nunca se pide
 * mas. Ademas, un tramo nunca pasa de las paginas de la peticion (max_blk_count: 2048 bloques = 256).
 */
#define ALCOR_DMA_SEG_HARD_MAX	4096
static uint dma_seg_max_pages;
module_param(dma_seg_max_pages, uint, 0644);
MODULE_PARM_DESC(dma_seg_max_pages, "alcor-fix: dma_mode=2: paginas de 4 KiB maximas por tramo (def. 0 = automatico: 1024 con dma_mode=2; 1 = como el modo 0; tope 4096)");

/*
 * Diagnostico del mapeo (def. 0, sin efecto): con N > 0 se imprimen (dev_info) las N primeras peticiones
 * que se mapean: nents de entrada, el valor DEVUELTO por dma_map_sg, el segmento maximo y la frontera que
 * veia el IOMMU en ese instante y los 4 primeros pares (direccion, longitud) de los segmentos mapeados.
 */
static int dma_map_dbg;
module_param(dma_map_dbg, int, 0644);
MODULE_PARM_DESC(dma_map_dbg, "alcor-fix: imprimir el resultado de dma_map_sg de las N primeras peticiones (def. 0 = nada)");

/*
 * dma_bounce: bufer intermedio contiguo (como sdhci_allocate_bounce_buffer) para que el DMA no dependa de la IOMMU.
 * El chip solo ve ESE bufer (reservado una vez, por debajo de 4 GiB): las lecturas se copian a las paginas del bloque
 * al terminar y las escrituras se copian al bufer antes del comando. 0 = no (def.; todo como en la 0.6),
 * 1 = siempre, tambien con IOMMU en traduccion (para probar con la red de seguridad de la IOMMU), 2 = solo si no hay
 * IOMMU en traduccion. Sin IOMMU el DMA va SIEMPRE por el bufer (o por PIO si no se pudo reservar), nunca directo
 * a paginas dispersas, salvo dma_sin_iommu=1 cuando no hay bufer. Solo con use_dma=1.
 */
static int dma_bounce = -1;
module_param(dma_bounce, int, 0444);
MODULE_PARM_DESC(dma_bounce, "alcor-fix: bufer intermedio para el DMA: -1=automatico (def.: 2 con use_dma=1, si no 0), 0=no, 1=siempre (tambien con IOMMU), 2=solo sin IOMMU de traduccion; exige use_dma=1");

static int dma_mode2_writes = -1;
module_param(dma_mode2_writes, int, 0644);
MODULE_PARM_DESC(dma_mode2_writes, "alcor-fix: dma_mode=2: usar tramos tambien en escrituras (def. -1 = automatico: 1 con dma_mode=2; 0: las escrituras siguen en una pagina por IRQ)");

/*
 * Tamano maximo de una peticion (bloques de 512 B). 240 es el valor del driver
 * original ("igual que el driver del fabricante"): una ELECCION del driver, no un
 * limite medido del chip. En DMA la peticion llega al chip como bytes en MMIO
 * 0x6c (ancho no documentado en NOTAS; 240 bloques = 0x1E000 = 17 bits) y el
 * contador de paginas (0x05) vale 1 en cada armado, asi que el chip nunca puede
 * pasar de la pagina que se le arma. Tope aceptado: 2048 bloques (1 MiB, 256 paginas;
 * 21 bits en 0x6c). Se redondea a multiplo de 8 (paginas completas de 4 KiB).
 * Ver CAMBIOS.md 19.
 */
#define ALCOR_BLK_COUNT_DEF	240
#define ALCOR_BLK_COUNT_MAX	2048
/*
 * Con dma_mode=2 la peticion puede ser mayor: 8192 bloques = 4 MiB = 1024 paginas. Limites revisados (NOTAS.md 10.12):
 * MMIO 0x05 es de 16 bits (65535 paginas), el tope de pagina por tramo es 4096 (16 MiB, lo que usa Windows), max_segs
 * sale de max_blk_count/8 (1024), MMIO 0x6c es de 32 bits en Windows pero SOLO se ha visto funcionar hasta 21 bits
 * (1 MiB): por encima el ancho real es [NO CLARO]. Si el chip truncase la longitud, el fin de datos llegaria antes de lo
 * armado y alcor_finish_data() lo convierte en -EIO y en modo 0 (lectura primero: ver docs/escalera-dma-mode2.md).
 */
#define ALCOR_BLK_COUNT_MAX_M2	8192
static uint max_blk_count;	/* 0 = automatico: 8192 con dma_mode=2 efectivo, si no 240 */
static bool mbc_auto;
module_param(max_blk_count, uint, 0444);
MODULE_PARM_DESC(max_blk_count, "alcor-fix: bloques de 512 B maximos por peticion (def. 0 = automatico: 8192 = 4 MiB con dma_mode=2, si no 240 = 30 paginas; multiplo de 8; tope 2048, o 8192 solo con dma_mode=2)");

/*
 * UHS-I (NOTAS.md 8). 0 = como siempre (sin UHS, la tarjeta se queda en High
 * Speed a 3,3 V). 50 = SDR12/SDR25/SDR50 (CMD11, 1,8 V, 100 MHz con tuning).
 * 104 = ademas SDR104 (208 MHz, tuning de 16 fases); si el tuning falla cae a SDR50.
 * DDR50 no esta soportado (NOTAS 8.3: Windows tampoco lo completa).
 */
static int uhs = -1;
module_param(uhs, int, 0444);
MODULE_PARM_DESC(uhs, "alcor-fix: UHS-I: -1=automatico (def.: 104 en la familia 6625, 0 en otro chip), 0=desactivado, 50=SDR12/25/50, 104=ademas SDR104 a 208 MHz (si el tuning falla, SDR50)");

/*
 * Diagnostico del cambio a 1,8 V (NOTAS 8.1; log 160734: "en alto" fallaba en los
 * 12 intentos). 1 = en cada intento, dev_info con el valor crudo de 0x84 (16 bits:
 * bits 15 y 3:0 = CMD y DAT3-0), 0x85, 0xf1 y 0xeb en reposo antes de CMD11, justo
 * despues de CMD11, a 1, 5, 10 y 20 ms tras el cambio, y en la comprobacion final.
 * Anade ~20 ms al cambio. Solo tiene efecto con uhs=50.
 */
static int uhs_diag;
module_param(uhs_diag, int, 0644);
MODULE_PARM_DESC(uhs_diag, "alcor-fix: UHS: diagnostico del cambio a 1,8 V (def. 0 = apagado; 1 = traza, volcado 0x10-0xFF y bloque PLL 0x1A0-0x1AF; 2 = ademas el resto de 0x100-0x1FF, SIN VERIFICAR que leerlo sea inocuo)");

/*
 * Espera antes de la comprobacion "todo en alto" tras el cambio a 1,8 V. Windows
 * comprueba ~10 ms despues de reanudar el reloj (NOTAS 8.1 paso 5); el nucleo solo
 * espera 1 ms. El nucleo no deja controlarlo, asi que la espera va dentro de
 * card_busy(), que el nucleo llama justo en ese punto (contexto que puede dormir).
 */
static unsigned int uhs_check_ms = 10;
module_param(uhs_check_ms, uint, 0644);
MODULE_PARM_DESC(uhs_check_ms, "alcor-fix: UHS: ms de espera antes de comprobar CMD/DAT0-3 en alto tras el cambio a 1,8 V (def. 10, como Windows)");

/*
 * Intentos de cambio a 1,8 V por tarjeta insertada. El nucleo repite hasta 10
 * veces (con ciclo de alimentacion de ~0,5 s cada uno) mientras el error sea
 * -EAGAIN; con cualquier otro error del CMD11 deja de pedir S18R y sigue a 3,3 V.
 * Pasados uhs_tries fallos, el siguiente CMD11 no se envia y se devuelve
 * -EOPNOTSUPP, lo que corta los reintentos (el nucleo hace el ciclo de
 * alimentacion y sigue sin UHS). 0 = no limitar (el valor del nucleo).
 */
static unsigned int uhs_tries = 3;
module_param(uhs_tries, uint, 0644);
MODULE_PARM_DESC(uhs_tries, "alcor-fix: UHS: fallos del cambio a 1,8 V tras los cuales se rinde y sigue en High Speed (def. 3; 0 = reintentos del nucleo, ~10)");

/*
 * Diagnostico (NOTAS 8.9-8.13). Ninguno de estos bits hace falta: SDR50 y SDR104
 * funcionan con uhs_win=0. Se conservan para comparar con Windows.
 *  bit 0 (1): tras 0x83=0x80 del cambio de tension, reprogramar YA el reloj de identificacion
 *             (Windows no pone 0x72 a 0; el nucleo si lo deja a 0 unos ms).
 *  bit 1 (2): pads Sdr100 (0x43/0x04/0x00) ANTES de enviar CMD11, no durante el cambio.
 *  bit 6 (64): comprobacion ESTRICTA de 0x84 tras el cambio a 1,8 V (abortar si no lee todo en
 *             alto); en este chip siempre falla (NOTAS 8.13), solo para comparar.
 * Los bits 2-5 de versiones anteriores (0x52, LTR, 0x51, comprobacion ignorada) se eliminaron:
 * los ultimos eran irrelevantes y el 5 es ya el comportamiento por defecto.
 */
static unsigned int uhs_win;
module_param(uhs_win, uint, 0644);
MODULE_PARM_DESC(uhs_win, "alcor-fix: UHS diagnostico (def. 0, no hace falta): bit0=reloj de identificacion justo tras 0x83=0x80, bit1=pads Sdr100 antes de CMD11, bit6=comprobacion estricta de 0x84 a 1,8 V");

/*
 * Tuning options (hp15dk1-fixes; default = alcor-fix 0.7 behaviour).
 * tune_passes: a phase counts as good only if N CMD19 tests in a row pass (1 = as before; the
 *   Windows routine also tests once). Rejects phases that pass by luck at the edge of the eye.
 * tune_wrap: treat the 16 phases of 0x86[3:0] as a circle, so a window like 9..15 + 0..2 is one
 *   window of 10 and its centre is used (0 = as before / as Windows: no wrap, NOTAS 8.5). That the
 *   phases are circular is an assumption [HIPOTESIS]; check with the stat lines before keeping it.
 */
static unsigned int tune_passes = 1;
module_param(tune_passes, uint, 0644);
MODULE_PARM_DESC(tune_passes, "alcor-fix: UHS tuning: CMD19 tests that must pass in a row per phase (def. 1, max 4)");

static bool tune_wrap;
module_param(tune_wrap, bool, 0644);
MODULE_PARM_DESC(tune_wrap, "alcor-fix: UHS tuning: treat the 16 phases as circular when choosing the window (def. 0)");

static bool force_pio = true;
module_param(force_pio, bool, 0444);
MODULE_PARM_DESC(force_pio, "alcor-fix: no usar nunca DMA, solo PIO (def. 1)");

static unsigned int cmd_delay_us = 20;
module_param(cmd_delay_us, uint, 0644);
MODULE_PARM_DESC(cmd_delay_us, "alcor-fix: espera antes de cada comando a reloj de identificacion (NOTAS 2.6 p.13; def. 20; max 1000)");

static unsigned int detect_delay_ms = 200;
module_param(detect_delay_ms, uint, 0644);
MODULE_PARM_DESC(detect_delay_ms, "alcor-fix: debounce de la deteccion de tarjeta; los cambios de DETECT_STATUS solo se notifican si siguen igual tras este tiempo (def. 200; max 5000)");

static unsigned int pwr_off_ms = 100;
module_param(pwr_off_ms, uint, 0644);
MODULE_PARM_DESC(pwr_off_ms, "alcor-fix: espera del apagado previo en el encendido (NOTAS 2.6 p.1 dice 10; def. 100, medido; max 2000)");

static unsigned int pwr_settle_ms = 50;
module_param(pwr_settle_ms, uint, 0644);
MODULE_PARM_DESC(pwr_settle_ms, "alcor-fix: espera extra al final del encendido (def. 50, medido; max 2000)");

/*
 * Diagnostico de velocidad (NO cambia el comportamiento). Con pio_stats=1 se
 * acumulan contadores globales, legibles en /sys/module/alcor/parameters/stat_*
 * (tiempos en ns). bench.sh los lee antes y despues de cada medida.
 */
static bool pio_stats;
module_param(pio_stats, bool, 0644);
MODULE_PARM_DESC(pio_stats, "alcor-fix: acumular contadores de tiempo/IRQ en stat_* (def. 0)");

/*
 * Diagnostico de latencias del DMA por paginas (NO cambia el comportamiento; def. 0).
 * Con dma_timing=1 se acumulan tiempos en stat_tm_* (ns; ktime_get_ns() cuesta ~25-50 ns
 * por llamada, unas 4 por pagina). Separa, por pagina de 4 KiB: lo que tarda el motor
 * desde que se arma hasta su IRQ (bus + tarjeta + latencia de la IRQ), y lo que tarda el
 * driver desde que entra la IRQ hasta que la pagina siguiente esta armada. bench.sh lo
 * resume (ver NOTAS.md 10.4). No hace falta pio_stats.
 */
static bool dma_timing;
module_param(dma_timing, bool, 0644);
MODULE_PARM_DESC(dma_timing, "alcor-fix: medir latencias por pagina del DMA en stat_tm_* (def. 0)");

static struct {
	u64 dma_runs, dma_segs, dma_seg_reqs;	/* tramos armados; segmentos DMA mapeados y peticiones que los aportan */
	u64 dma_sgh0, dma_sgh1, dma_sgh2, dma_sgh3, dma_sgh4, dma_sgh5;	/* segmentos por paginas: 1, 2-3, 4-15, 16-63, 64-255, >=256 */
	u64 tm_first_pg, tm_cyc_pg, tm_rearm_pg;	/* paginas de los tramos de cada grupo (normalizar por pagina) */
	u64 tm_reqs, tm_req_ns;		/* peticiones DMA y su pared (alcor_request -> mmc_request_done) */
	u64 tm_first_n, tm_first_ns;	/* pagina 1: armada -> IRQ DMA_END (incluye latencia de acceso de la tarjeta) */
	u64 tm_cyc_n, tm_cyc_ns;	/* paginas 2..N: armada -> IRQ DMA_END (bus + IRQ) */
	u64 tm_rearm_n, tm_rearm_ns;	/* entrada de la IRQ -> pagina siguiente armada (software) */
	u64 tm_dend_n, tm_dend_ns;	/* ultimo DMA_END -> IRQ DATA_END (en escrituras, espera de la tarjeta) */
	u64 tm_tail_n, tm_tail_ns;	/* ultimo DMA_END -> peticion de datos terminada en finish_data */
	u64 tm_stread_n, tm_stread_ns;	/* ida y vuelta de la lectura de INT_STATUS (PCIe) */
	u64 tm_busy_n, tm_busy_ns;	/* comandos R1b: envio -> IRQ CMD_END (espera de busy en el chip) */
	u64 tm_c13_n, tm_c13_ns;	/* CMD13 (consulta de estado tras escrituras): pared de cada uno */
	u64 tm_gap_n, tm_gap_ns;	/* fin de una peticion de datos -> inicio de la siguiente */
	u64 tm_h0, tm_h1, tm_h2, tm_h3, tm_h4, tm_h5, tm_h6, tm_h7;	/* histograma de paginas 2..N */
	u64 irqs, irq_ns;		/* IRQ propias y tiempo total en el handler (hardirq) */
	u64 irq_buf, irq_dend, irq_dmaend, irq_cmd, irq_wake;
	u64 thr_runs, thr_ns;		/* hilo de la IRQ */
	u64 rd_blocks, rd_ns;		/* bloques PIO leidos y tiempo en ioread32_rep */
	u64 wr_blocks, wr_ns;		/* bloques PIO escritos y tiempo en iowrite32_rep */
	u64 data_reqs, data_ns, data_blocks;	/* peticiones con datos: pared (cmd -> fin datos) */
	u64 dma_reqs, dma_pages, dma_same_addr, dma_fallbacks, dma_armed_done;
	u64 dma_ptr_mismatch, dma_cnt_mismatch, dma_eio;
	u64 bnc_reqs, bnc_bytes, bnc_ns, bnc_pio;	/* bounce: peticiones, bytes copiados, tiempo de copia (ns), peticiones no elegibles (PIO) */
} st;
#define ALCOR_STAT(n) module_param_named(stat_##n, st.n, ullong, 0444)
ALCOR_STAT(dma_runs); ALCOR_STAT(dma_segs); ALCOR_STAT(dma_seg_reqs);
ALCOR_STAT(dma_sgh0); ALCOR_STAT(dma_sgh1); ALCOR_STAT(dma_sgh2); ALCOR_STAT(dma_sgh3); ALCOR_STAT(dma_sgh4); ALCOR_STAT(dma_sgh5);
ALCOR_STAT(tm_first_pg); ALCOR_STAT(tm_cyc_pg); ALCOR_STAT(tm_rearm_pg);
ALCOR_STAT(tm_reqs); ALCOR_STAT(tm_req_ns); ALCOR_STAT(tm_first_n); ALCOR_STAT(tm_first_ns);
ALCOR_STAT(tm_cyc_n); ALCOR_STAT(tm_cyc_ns); ALCOR_STAT(tm_rearm_n); ALCOR_STAT(tm_rearm_ns);
ALCOR_STAT(tm_dend_n); ALCOR_STAT(tm_dend_ns); ALCOR_STAT(tm_tail_n); ALCOR_STAT(tm_tail_ns);
ALCOR_STAT(tm_stread_n); ALCOR_STAT(tm_stread_ns); ALCOR_STAT(tm_busy_n); ALCOR_STAT(tm_busy_ns);
ALCOR_STAT(tm_c13_n); ALCOR_STAT(tm_c13_ns); ALCOR_STAT(tm_gap_n); ALCOR_STAT(tm_gap_ns);
ALCOR_STAT(tm_h0); ALCOR_STAT(tm_h1); ALCOR_STAT(tm_h2); ALCOR_STAT(tm_h3);
ALCOR_STAT(tm_h4); ALCOR_STAT(tm_h5); ALCOR_STAT(tm_h6); ALCOR_STAT(tm_h7);
ALCOR_STAT(irqs); ALCOR_STAT(irq_ns); ALCOR_STAT(irq_buf); ALCOR_STAT(irq_dend);
ALCOR_STAT(irq_dmaend); ALCOR_STAT(irq_cmd); ALCOR_STAT(irq_wake);
ALCOR_STAT(thr_runs); ALCOR_STAT(thr_ns);
ALCOR_STAT(rd_blocks); ALCOR_STAT(rd_ns); ALCOR_STAT(wr_blocks); ALCOR_STAT(wr_ns);
ALCOR_STAT(data_reqs); ALCOR_STAT(data_ns); ALCOR_STAT(data_blocks);
ALCOR_STAT(dma_reqs); ALCOR_STAT(dma_pages); ALCOR_STAT(dma_same_addr); ALCOR_STAT(dma_fallbacks); ALCOR_STAT(dma_armed_done);
ALCOR_STAT(dma_ptr_mismatch); ALCOR_STAT(dma_cnt_mismatch); ALCOR_STAT(dma_eio);
ALCOR_STAT(bnc_reqs); ALCOR_STAT(bnc_bytes); ALCOR_STAT(bnc_ns); ALCOR_STAT(bnc_pio);

enum alcor_cookie {
	COOKIE_UNMAPPED,
	COOKIE_PRE_MAPPED,
	COOKIE_MAPPED,
};

struct alcor_pll_conf {
	unsigned int clk_src_freq;
	unsigned int clk_src_reg;
	unsigned int min_div;
	unsigned int max_div;
};

struct alcor_sdmmc_host {
	struct  device *dev;
	struct alcor_pci_priv *alcor_pci;

	struct mmc_request *mrq;
	struct mmc_command *cmd;
	struct mmc_data *data;
	unsigned int dma_on:1;
	unsigned int dma_fallback:1;	/* esta peticion mapeada va por PIO */
	unsigned int dma_armed_req:1;	/* peticion armada con dma_arm (dma_verify_addr=0) */
	unsigned int dma_used:1;	/* esta peticion arranco un DMA (a diferencia de dma_on, no se borra en finish_data) */
	/* IRQ de datos recibidas durante la peticion armada, por tipo (solo diagnostico) */
	u32 aq_buf, aq_dend, aq_dmaend, aq_cmd, aq_other, aq_pages;
	unsigned int dma_failed:1;	/* no se pudo re-armar una pagina: error de datos inmediato */
	u16 dma_progd, dma_chkd;	/* tramos programados / con el puntero ya comprobado en esta peticion */
	u16 dma_run_max;		/* paginas maximas por tramo en esta peticion (1 = modo 0) */
	u16 dma_last_pages;		/* paginas del ultimo tramo armado */
	u16 dma_seg_off;		/* paginas ya armadas del segmento DMA actual */
	unsigned int dma_m2:1;		/* dma_mode=2 efectivo (IOMMU en traduccion y familia 6625) */
	unsigned int dma_m2_off:1;	/* anomalia en un tramo: modo 0 el resto de la sesion */
	/* dma_bounce: bufer intermedio contiguo (NULL = no hay) */
	void *bounce_buf;
	dma_addr_t bounce_addr;
	unsigned int bounce_size;	/* bytes utiles (<= max_blk_count * 512) */
	struct page *bounce_pg;
	unsigned int bounce_order;
	struct scatterlist bounce_sg;	/* un solo segmento DMA: el bufer */
	unsigned int bounce_req:1;	/* esta peticion usa el bufer */
	unsigned int bounce_rd:1;	/* ... y es una lectura que aun hay que copiar a las paginas del bloque */
	/*
	 * bounce_work queued for host->mrq (cleared by any other completion). A plain bool, not a
	 * bitfield: the hardirq fast path (alcor_trigger_data_transfer) rewrites the bitfield word
	 * that holds bounce_req/bounce_rd.
	 */
	bool bounce_wait;
	struct work_struct bounce_work;	/* copia de salida de las lecturas, en contexto de proceso */

	struct mutex cmd_mutex;

	struct delayed_work timeout_work;
	struct delayed_work cd_work;	/* debounce de la deteccion de tarjeta */
	bool cd_state;			/* estado de presencia confirmado (estable) */

	struct sg_mapping_iter sg_miter;	/* SG state for PIO */
	struct scatterlist *sg;
	unsigned int blocks;		/* remaining PIO blocks */
	int sg_count;

	u32			irq_status_sd;
	u32			last_dma_addr;	/* ultima direccion DMA escrita (diagnostico) */
	u64			req_t0;		/* pio_stats: inicio de la peticion con datos */
	/* dma_timing (ns de ktime_get_ns; 0 = sin valor) */
	u64			tm_req0;	/* entrada de alcor_request */
	u64			tm_done;	/* fin de la ultima peticion de datos */
	u64			tm_arm;		/* fin de la ultima escritura de armado de pagina */
	u64			tm_irq;		/* entrada de la ultima IRQ */
	u64			tm_last;	/* entrada de la IRQ del ultimo DMA_END */
	u64			tm_dend;	/* entrada de la IRQ con DATA_END */
	u64			tm_cmd0;	/* envio de un comando R1b */
	u16			last_sel;	/* ultimo 0x72 escrito (0 = ninguno) */
	bool			ident_clk;	/* reloj de identificacion activo */
	unsigned char		cur_power_mode;
	unsigned char		vchk;		/* VCHK_*: comprobacion de lineas pendiente (CMD11) */
	unsigned int		uhs_fails;	/* cambios a 1,8 V fallidos desde que se inserto la tarjeta */
	unsigned int		last_clock;	/* ultimo reloj no nulo pedido (el de identificacion en CMD11) */
	bool			uhs_bypass;	/* la comprobacion en alto no se uso para decidir */
	bool			tuning;		/* barrido de tuning en curso (timeout de comando de 1 s) */
	bool			no104;		/* SDR104 desactivado tras fallar su tuning (hasta quitar la tarjeta) */
	bool			uhs_mode;	/* SDR50 con reloj > 50 MHz activo */
	bool			uhs_off;	/* UHS desactivado tras un fallo hasta quitar la tarjeta */
	bool			clk_cap;	/* reloj limitado a 50 MHz tras errores de E/S en SDR50 */
	u32			uhs_caps;	/* caps UHS que pide el parametro uhs */
};

/*
 * alcor-fix, NOTAS.md 8.1: comprobaciones de lineas del cambio a 1,8 V.
 * Tras la R1 de CMD11 la tarjeta baja CMD y DAT0-3 (ALCOR_VCHK_LOW); tras
 * el cambio y el reloj de identificacion deben estar todas en alto
 * (ALCOR_VCHK_HIGH). Solo se arma al enviar CMD11, asi que sin UHS (el
 * nucleo nunca manda CMD11) card_busy() se comporta como siempre.
 */
#define ALCOR_VCHK_NONE		0
#define ALCOR_VCHK_LOW		1
#define ALCOR_VCHK_HIGH		2
#define ALCOR_VLINES_MASK	0x0f	/* DAT3..DAT0 en 0x84 */

static const struct alcor_pll_conf alcor_pll_cfg[] = {
	/* MHZ,		CLK src,		max div, min div */
	{ 31250000,	AU6601_CLK_31_25_MHZ,	1,	511},
	{ 48000000,	AU6601_CLK_48_MHZ,	1,	511},
	{125000000,	AU6601_CLK_125_MHZ,	1,	511},
	{384000000,	AU6601_CLK_384_MHZ,	1,	511},
};

static inline void alcor_rmw8(struct alcor_sdmmc_host *host, unsigned int addr,
			       u8 clear, u8 set)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	u32 var;

	var = alcor_read8(priv, addr);
	var &= ~clear;
	var |= set;
	alcor_write8(priv, var, addr);
}

/* As soon as irqs are masked, some status updates may be missed.
 * Use this with care.
 */
static inline void alcor_mask_sd_irqs(struct alcor_sdmmc_host *host)
{
	struct alcor_pci_priv *priv = host->alcor_pci;

	alcor_write32(priv, 0, AU6601_REG_INT_ENABLE);
}

static inline void alcor_unmask_sd_irqs(struct alcor_sdmmc_host *host)
{
	struct alcor_pci_priv *priv = host->alcor_pci;

	alcor_write32(priv, AU6601_INT_CMD_MASK | AU6601_INT_DATA_MASK |
		  AU6601_INT_CARD_INSERT | AU6601_INT_CARD_REMOVE |
		  AU6601_INT_OVER_CURRENT_ERR,
		  AU6601_REG_INT_ENABLE);
}

/* DMA de estilo 6621 activo (solo familia 6625 y use_dma != 0) */
static bool alcor_dma6625(struct alcor_sdmmc_host *host)
{
	return use_dma && host->alcor_pci->variant != ALCOR_VAR_NONE;
}

/* El dispositivo que hace el DMA es el PCI, no el hijo MFD (plataforma). */
static struct device *alcor_dma_dev(struct alcor_sdmmc_host *host)
{
	return &host->alcor_pci->pdev->dev;
}

/*
 * MMIO 0x0c (AU6625_REG_DMA_CTRL2) NO se escribe en el modo de contador de
 * paginas: NOTAS 2.10 (l.257) y 5 (l.326) lo dan como "0x10 si ADMA esta
 * activo", y aqui no hay ADMA (tabla en MMIO 0x10). Escribirlo hacia que el
 * chip buscase una tabla de descriptores inexistente (log 20261219-130229:
 * TLP mal formado hacia 0x76 -> DPC -> reinicio del chip).
 */

/*
 * NOTAS 4: contador de paginas (MMIO 0x05, 16 bits) y luego direccion
 * (MMIO 0x00). El contador se lee de vuelta (siempre valio 1 en las pruebas);
 * la direccion NO se compara: MMIO 0x00 es el puntero vivo del motor (ver
 * dma_ptr_strict). En la PRIMERA pagina un contador distinto de 1 aborta el DMA
 * y la peticion va por PIO. En las re-armadas el motor ya esta en marcha, el
 * registro podria estar vivo tambien: solo se cuenta (stat_dma_cnt_mismatch) y
 * con dma_ptr_strict=1 es error.
 */
static void alcor_m2_anomaly(struct alcor_sdmmc_host *host, const char *why)
{
	if (host->dma_m2_off)
		return;
	host->dma_m2_off = 1;
	dev_err(host->dev,
		"alcor-fix: dma_mode=2: anomalia (%s); modo 0 (una pagina por IRQ) hasta recargar el modulo\n", why);
}

static bool alcor_dma_program(struct alcor_sdmmc_host *host, u32 addr, u16 pages)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	u16 rcnt;

	alcor_write16(priv, pages, AU6601_DMA_BOUNDARY);
	alcor_write32(priv, addr, AU6601_REG_SDMA_ADDR);

	rcnt = alcor_read8(priv, AU6601_DMA_BOUNDARY) |
	       alcor_read8(priv, AU6601_DMA_BOUNDARY + 1) << 8;
	if (host->dma_armed_req && !host->aq_pages)
		dev_info(host->dev,
			 "alcor-fix: DMA armado: CMD%u arg=0x%08x IOVA 0x%08x contador 0x%04x (esperado %u) puntero vivo MMIO 0x00 = 0x%08x (no se compara) segmentos=%d\n",
			 host->mrq ? host->mrq->cmd->opcode : 0,
			 host->mrq ? host->mrq->cmd->arg : 0, addr, rcnt, pages,
			 alcor_read32(priv, AU6601_REG_SDMA_ADDR), host->sg_count);
	else if (host->dma_armed_req)
		dev_dbg(host->dev,
			"alcor-fix: DMA armado: tramo %u re-armado (%u pag.): IOVA 0x%08x contador 0x%04x puntero vivo 0x%08x\n",
			host->aq_pages + 1, pages, addr, rcnt,
			alcor_read32(priv, AU6601_REG_SDMA_ADDR));
	if (rcnt == pages)
		return true;

	/* modo 2: un contador que no es el escrito significa que el registro no admite N paginas: nunca seguir */
	if (host->dma_run_max > 1)
		alcor_m2_anomaly(host, "el contador de paginas 0x05 no devuelve lo escrito");
	if (!host->dma_progd) {
		dev_warn_ratelimited(host->dev,
			"alcor-fix: DMA abortado: contador 0x%04x (esperado %u); esta peticion va por PIO\n", rcnt, pages);
		return false;
	}
	st.dma_cnt_mismatch++;
	dev_warn_ratelimited(host->dev,
		"alcor-fix: DMA: contador 0x%04x (esperado %u) al re-armar el tramo %u%s\n",
		rcnt, pages, host->dma_progd + 1, (dma_ptr_strict || host->dma_run_max > 1) ? " (-EIO)" : "");
	return !dma_ptr_strict && host->dma_run_max <= 1;
}

/*
 * En cada DMA_END, antes de re-armar: el puntero vivo (MMIO 0x00) debe ser el
 * fin de la pagina que acaba de terminar. Una vez por pagina (la IRQ puede
 * procesarse dos veces: handler y hilo). Devuelve false si hay que abortar.
 */
static bool alcor_dma_check_ptr(struct alcor_sdmmc_host *host)
{
	u32 esperado, got;

	if (host->dma_chkd >= host->dma_progd)
		return true;
	host->dma_chkd++;
	esperado = host->last_dma_addr + host->dma_last_pages * AU6601_MAX_DMA_BLOCK_SIZE;
	got = alcor_read32(host->alcor_pci, AU6601_REG_SDMA_ADDR);
	if (got == esperado)
		return true;

	st.dma_ptr_mismatch++;
	dev_warn_ratelimited(host->dev,
		"alcor-fix: DMA: puntero MMIO 0x00 = 0x%08x, esperado 0x%08x (tramo %u de la peticion, %u pag.)%s\n",
		got, esperado, host->dma_chkd, host->dma_last_pages,
		(dma_ptr_strict || host->dma_run_max > 1) ? " (-EIO)" : "");
	if (host->dma_run_max > 1) {
		alcor_m2_anomaly(host, "el puntero vivo 0x00 no esta donde se espera al acabar el tramo");
		return false;
	}
	return !dma_ptr_strict;
}

static void alcor_reset(struct alcor_sdmmc_host *host, u8 val)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	int i;

	alcor_write8(priv, val | AU6601_BUF_CTRL_RESET,
		      AU6601_REG_SW_RESET);
	for (i = 0; i < 100; i++) {
		if (!(alcor_read8(priv, AU6601_REG_SW_RESET) & val))
			return;
		udelay(50);
	}
	dev_err(host->dev, "%s: timeout\n", __func__);
}

/*
 * Perform DMA I/O of a single page.
 */
static void alcor_prepare_sg_miter(struct alcor_sdmmc_host *host);

/*
 * dma_timing: la IRQ de DMA_END de la pagina que estaba armada. Una sola vez por
 * pagina (la IRQ puede procesarse en el handler y otra vez en el hilo).
 */
static void alcor_tm_page_end(struct alcor_sdmmc_host *host)
{
	u64 d, us;
	u32 pg;

	if (!host->tm_arm)
		return;
	d = host->tm_irq - host->tm_arm;
	host->tm_arm = 0;
	host->tm_last = host->tm_irq;
	if (host->dma_progd <= 1) {
		st.tm_first_n++;
		st.tm_first_ns += d;
		st.tm_first_pg += host->dma_last_pages;
		return;
	}
	st.tm_cyc_n++;
	st.tm_cyc_ns += d;
	st.tm_cyc_pg += host->dma_last_pages;
	/* el histograma es por pagina: un tramo de N paginas cuenta N veces su media */
	pg = max_t(u16, host->dma_last_pages, 1);
	us = d / 1000 / pg;
	if (us <= 40)
		st.tm_h0 += pg;
	else if (us <= 48)
		st.tm_h1 += pg;
	else if (us <= 56)
		st.tm_h2 += pg;
	else if (us <= 64)
		st.tm_h3 += pg;
	else if (us <= 80)
		st.tm_h4 += pg;
	else if (us <= 128)
		st.tm_h5 += pg;
	else if (us <= 512)
		st.tm_h6 += pg;
	else
		st.tm_h7 += pg;
}

static bool alcor_data_set_dma(struct alcor_sdmmc_host *host)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	u32 addr, seg_pages, pages;

	if (!host->sg_count)
		return true;

	if (!host->sg) {
		dev_err(host->dev, "have blocks, but no SG\n");
		return true;
	}

	if (!sg_dma_len(host->sg)) {
		dev_err(host->dev, "DMA SG len == 0\n");
		return true;
	}

	/*
	 * Un tramo = hasta dma_run_max paginas contiguas del segmento DMA actual (con
	 * dma_run_max = 1, una pagina, como siempre). pre_req ya comprobo que cada
	 * segmento tiene direccion y longitud multiplos de 4 KiB.
	 */
	seg_pages = sg_dma_len(host->sg) / AU6601_MAX_DMA_BLOCK_SIZE;
	pages = min_t(u32, seg_pages - host->dma_seg_off, max_t(u16, host->dma_run_max, 1));
	addr = (u32)sg_dma_address(host->sg) + host->dma_seg_off * AU6601_MAX_DMA_BLOCK_SIZE;
	st.dma_pages += pages;
	st.dma_runs++;
	/* el motor de estilo 6621 se dispara por CAMBIO de direccion */
	if (pio_stats && addr == host->last_dma_addr)
		st.dma_same_addr++;
	host->last_dma_addr = addr;
	host->dma_last_pages = pages;

	if (alcor_dma6625(host)) {
		if (!alcor_dma_program(host, addr, pages))
			return false;
	} else {
		alcor_write32(priv, addr, AU6601_REG_SDMA_ADDR);
	}
	if (dma_timing) {
		host->tm_arm = ktime_get_ns();
		/* re-armado (no el primer tramo): entrada de la IRQ -> tramo armado */
		if (host->dma_progd && host->tm_irq && host->tm_arm >= host->tm_irq) {
			st.tm_rearm_n++;
			st.tm_rearm_ns += host->tm_arm - host->tm_irq;
			st.tm_rearm_pg += pages;
		}
	}
	host->dma_seg_off += pages;
	if (host->dma_seg_off >= seg_pages) {
		host->sg = sg_next(host->sg);
		host->sg_count--;
		host->dma_seg_off = 0;
	}
	host->dma_progd++;
	if (host->dma_armed_req)
		host->aq_pages++;
	return true;
}

/* modo de diagnostico: solo la peticion armada hace DMA */
static bool alcor_dma_solo_armado(void)
{
	return use_dma == 2 && (dma_solo_armado || !dma_verify_addr);
}

/* si el chip no vuelve a dar IRQ a mitad de una peticion DMA, no esperar los 10 s de send_cmd */
#define ALCOR_DMA_WATCHDOG_MS	1000
/*
 * Escrituras: la tarjeta puede estar ocupada (borrado/programacion) entre paginas y
 * antes del DATA_END final; medido: 720 ms la primera escritura en una zona y pausas
 * de 33 ms entre paginas. mmc_core limita el timeout de datos de una escritura SD a
 * 3 s (mmc_set_data_timeout), asi que se usa el mismo valor y se re-arma en cada
 * pagina: el limite es "sin progreso durante 3 s", no "toda la peticion en 3 s".
 */
#define ALCOR_DMA_WATCHDOG_WRITE_MS	3000

/*
 * Limite de "sin progreso" del tramo recien armado. Con una pagina por IRQ (dma_mode=0) es fijo, como siempre. Con tramos
 * de varias paginas (dma_mode=2) el progreso se ve una vez por tramo, asi que se suma un margen por pagina: 1 ms en
 * lecturas (un tramo de 1024 paginas son ~50 ms a 85 MB/s) y 4 ms en escrituras (la tarjeta puede parar decenas de ms
 * entre paginas mientras programa). pages = paginas del tramo armado (host->dma_last_pages).
 */
static unsigned int alcor_dma_watchdog_ms(struct alcor_sdmmc_host *host, struct mmc_data *data)
{
	unsigned int pages = host->dma_run_max > 1 ? host->dma_last_pages : 0;

	return (data->flags & MMC_DATA_WRITE) ? ALCOR_DMA_WATCHDOG_WRITE_MS + 4 * pages :
						ALCOR_DMA_WATCHDOG_MS + pages;
}

/*
 * Decide si una peticion ya mapeada hace DMA. En ambos modos: los bytes deben
 * ser exactamente las paginas mapeadas. Produccion: todas las elegibles.
 * Solo armado: de 1 a dma_max_pages paginas y dma_arm == 1 (lectura) o
 * dma_arm_write == 1 (escritura), que se consume aqui; una peticion no
 * elegible no gasta el armado.
 */
/* pio_stats/dma_timing: segmentos DMA mapeados de esta peticion y su longitud en paginas */
/* lista de segmentos que el chip va a recorrer: la del bloque (mapeada) o el unico segmento del bufer intermedio */
static struct scatterlist *alcor_dma_sgl(struct alcor_sdmmc_host *host, struct mmc_data *data, int *n)
{
	if (host->bounce_req) {
		*n = 1;
		return &host->bounce_sg;
	}
	*n = data->sg_count;
	return data->sg;
}

static void alcor_dma_seg_stats(struct alcor_sdmmc_host *host, struct mmc_data *data)
{
	struct scatterlist *sg, *sgl;
	unsigned int i, n;
	int cnt;

	if (!pio_stats && !dma_timing)
		return;
	sgl = alcor_dma_sgl(host, data, &cnt);
	st.dma_seg_reqs++;
	st.dma_segs += cnt;
	for_each_sg(sgl, sg, cnt, i) {
		n = sg_dma_len(sg) / AU6601_MAX_DMA_BLOCK_SIZE;
		if (n <= 1)
			st.dma_sgh0++;
		else if (n <= 3)
			st.dma_sgh1++;
		else if (n <= 15)
			st.dma_sgh2++;
		else if (n <= 63)
			st.dma_sgh3++;
		else if (n <= 255)
			st.dma_sgh4++;
		else
			st.dma_sgh5++;
	}
}

static unsigned int alcor_dma_total_pages(struct alcor_sdmmc_host *host, struct mmc_data *data)
{
	struct scatterlist *sg, *sgl;
	unsigned int i, pages = 0;
	int cnt;

	sgl = alcor_dma_sgl(host, data, &cnt);
	for_each_sg(sgl, sg, cnt, i)
		pages += sg_dma_len(sg) / AU6601_MAX_DMA_BLOCK_SIZE;
	return pages;
}

static bool alcor_dma_gate(struct alcor_sdmmc_host *host, struct mmc_data *data)
{
	unsigned int pages;

	int cnt;

	alcor_dma_sgl(host, data, &cnt);
	if (cnt < 1)
		return false;
	pages = alcor_dma_total_pages(host, data);
	if (data->blocks * data->blksz != pages * AU6601_MAX_DMA_BLOCK_SIZE)
		return false;
	if (!alcor_dma_solo_armado()) {
		alcor_dma_seg_stats(host, data);
		return true;
	}
	if (pages > clamp(dma_max_pages, 1, (int)mmc_from_priv(host)->max_segs))
		return false;
	/* una escritura solo gasta dma_arm_write; una lectura, solo dma_arm */
	if (cmpxchg((data->flags & MMC_DATA_WRITE) ? &dma_arm_write : &dma_arm, 1, 0) != 1)
		return false;
	host->dma_armed_req = 1;
	alcor_dma_seg_stats(host, data);
	return true;
}

static void alcor_trigger_data_transfer(struct alcor_sdmmc_host *host)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	struct mmc_data *data = host->data;
	u8 ctrl = 0;

	if (data->flags & MMC_DATA_WRITE)
		ctrl |= AU6601_DATA_WRITE;

	if ((data->host_cookie == COOKIE_MAPPED || host->bounce_req) && !host->dma_fallback &&
	    !alcor_dma_gate(host, data)) {
		/* no elegible (o no armada): esta peticion va por PIO (no cuenta como fallo) */
		host->dma_fallback = 1;
		host->bounce_req = host->bounce_rd = 0;	/* PIO escribe/lee las paginas del bloque directamente */
		alcor_prepare_sg_miter(host);
	}

	if ((data->host_cookie == COOKIE_MAPPED || host->bounce_req) && !host->dma_fallback) {
		/*
		 * For DMA transfers, this function is called just once,
		 * at the start of the operation. The hardware can only
		 * perform DMA I/O on a single page at a time, so here
		 * we kick off the transfer with the first page, and expect
		 * subsequent pages to be transferred upon IRQ events
		 * indicating that the single-page DMA was completed.
		 */
		if (alcor_data_set_dma(host)) {
			ctrl |= AU6601_DATA_DMA_MODE;
			host->dma_on = 1;
			host->dma_used = 1;
			mod_delayed_work(system_dfl_wq, &host->timeout_work,
					 msecs_to_jiffies(alcor_dma_watchdog_ms(host, data)));
			alcor_write32(priv, data->blocks * data->blksz,
				       AU6601_REG_BLOCK_SIZE);
			goto start;
		}
		/* la lectura de vuelta no coincide: esta peticion va por PIO */
		host->dma_fallback = 1;
		host->bounce_req = host->bounce_rd = 0;
		host->dma_armed_req = 0;
		st.dma_fallbacks++;
		alcor_prepare_sg_miter(host);
	}
	/*
	 * For PIO transfers, we break down each operation
	 * into several sector-sized transfers. When one sector has
	 * complete, the IRQ handler will call this function again
	 * to kick off the transfer of the next sector.
	 */
	alcor_write32(priv, data->blksz, AU6601_REG_BLOCK_SIZE);

start:
	alcor_write8(priv, ctrl | AU6601_DATA_START_XFER,
		      AU6601_DATA_XFER_CTRL);
}

static void alcor_trf_block_pio(struct alcor_sdmmc_host *host, bool read)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	size_t blksize, len;
	u64 t0;
	u8 *buf;

	if (!host->blocks)
		return;

	if (host->dma_on) {
		dev_err(host->dev, "configured DMA but got PIO request.\n");
		return;
	}

	if (!!(host->data->flags & MMC_DATA_READ) != read) {
		dev_err(host->dev, "got unexpected direction %i != %i\n",
			!!(host->data->flags & MMC_DATA_READ), read);
	}

	if (!sg_miter_next(&host->sg_miter))
		return;

	blksize = host->data->blksz;
	len = min(host->sg_miter.length, blksize);

	dev_dbg(host->dev, "PIO, %s block size: 0x%zx\n",
		str_read_write(read), blksize);

	host->sg_miter.consumed = len;
	host->blocks--;

	buf = host->sg_miter.addr;

	t0 = pio_stats ? ktime_get_ns() : 0;
	if (read)
		ioread32_rep(priv->iobase + AU6601_REG_BUFFER, buf, len >> 2);
	else
		iowrite32_rep(priv->iobase + AU6601_REG_BUFFER, buf, len >> 2);
	if (pio_stats) {
		if (read) {
			st.rd_blocks++;
			st.rd_ns += ktime_get_ns() - t0;
		} else {
			st.wr_blocks++;
			st.wr_ns += ktime_get_ns() - t0;
		}
	}

	sg_miter_stop(&host->sg_miter);
}

static void alcor_prepare_sg_miter(struct alcor_sdmmc_host *host)
{
	unsigned int flags = SG_MITER_ATOMIC;
	struct mmc_data *data = host->data;

	if (data->flags & MMC_DATA_READ)
		flags |= SG_MITER_TO_SG;
	else
		flags |= SG_MITER_FROM_SG;
	sg_miter_start(&host->sg_miter, data->sg, data->sg_len, flags);
}

static void alcor_prepare_data(struct alcor_sdmmc_host *host,
			       struct mmc_command *cmd)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	struct mmc_data *data = cmd->data;

	if (!data)
		return;


	host->data = data;
	host->data->bytes_xfered = 0;
	host->blocks = data->blocks;
	host->sg = host->bounce_req ? &host->bounce_sg : data->sg;
	host->sg_count = host->bounce_req ? 1 : data->sg_count;
	host->dma_fallback = 0;
	host->dma_armed_req = 0;
	host->dma_used = 0;
	host->aq_buf = host->aq_dend = host->aq_dmaend = host->aq_cmd = host->aq_other = 0;
	host->aq_pages = 0;
	host->dma_failed = 0;
	host->dma_progd = host->dma_chkd = 0;
	host->dma_seg_off = 0;
	host->dma_last_pages = 1;
	/* tramos de mas de una pagina: solo dma_mode=2 efectivo, sin anomalias previas, y lecturas salvo dma_mode2_writes */
	host->dma_run_max = 1;
	if (host->dma_m2 && !host->dma_m2_off &&
	    ((data->flags & MMC_DATA_READ) || READ_ONCE(dma_mode2_writes)))
		host->dma_run_max = clamp_t(uint, READ_ONCE(dma_seg_max_pages), 1, ALCOR_DMA_SEG_HARD_MAX);
	host->tm_arm = host->tm_last = host->tm_dend = 0;
	dev_dbg(host->dev, "prepare DATA: sg %i, blocks: %i\n",
			host->sg_count, host->blocks);

	if (data->host_cookie != COOKIE_MAPPED && !host->bounce_req)
		alcor_prepare_sg_miter(host);

	alcor_write8(priv, 0, AU6601_DATA_XFER_CTRL);
}

static void alcor_uhs_dump(struct alcor_sdmmc_host *host, const char *tag);

static void alcor_send_cmd(struct alcor_sdmmc_host *host,
			   struct mmc_command *cmd, bool set_timeout)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	unsigned long timeout = 0;
	u8 ctrl = 0;

	host->cmd = cmd;
	if (pio_stats && cmd->data)
		host->req_t0 = ktime_get_ns();
	host->tm_cmd0 = (dma_timing && mmc_resp_type(cmd) == MMC_RSP_R1B) ? ktime_get_ns() : 0;
	if (cmd->opcode == SD_SWITCH_VOLTAGE) {
		alcor_uhs_dump(host, "reposo antes de CMD11");
		if (uhs_win & 2) {
			/* NOTAS 8.1 paso 3 / 8.9: Windows pone los pads Sdr100 ANTES de CMD11 */
			alcor_write8(priv, 0x43, AU6601_PAD_DRIVE0);
			alcor_write8(priv, 0x04, AU6601_PAD_DRIVE1);
			alcor_write8(priv, 0x00, AU6601_PAD_DRIVE2);
			host->last_sel = 0;
		}
		if (uhs_diag)
			alcor_mmio_rec_start();	/* se vuelca en card_busy(), tras la comprobacion final */
		host->vchk = ALCOR_VCHK_LOW;	/* NOTAS 8.1 paso 3: lo comprobara card_busy() */
	}
	/* NOTAS 2.6 p.13: 20 us entre comandos a reloj de identificacion */
	/* busy wait under cmd_mutex: bound the 0644 parameter (udelay > ~1 ms is discouraged) */
	if (cmd_delay_us && host->ident_clk)
		udelay(min(READ_ONCE(cmd_delay_us), 1000u));
	alcor_prepare_data(host, cmd);

	dev_dbg(host->dev, "send CMD. opcode: 0x%02x, arg; 0x%08x\n",
		cmd->opcode, cmd->arg);
	alcor_write8(priv, cmd->opcode | 0x40, AU6601_REG_CMD_OPCODE);
	alcor_write32be(priv, cmd->arg, AU6601_REG_CMD_ARG);

	switch (mmc_resp_type(cmd)) {
	case MMC_RSP_NONE:
		ctrl = AU6601_CMD_NO_RESP;
		break;
	case MMC_RSP_R1:
		ctrl = AU6601_CMD_6_BYTE_CRC;
		break;
	case MMC_RSP_R1B:
		ctrl = AU6601_CMD_6_BYTE_CRC | AU6601_CMD_STOP_WAIT_RDY;
		break;
	case MMC_RSP_R2:
		ctrl = AU6601_CMD_17_BYTE_CRC;
		break;
	case MMC_RSP_R3:
		ctrl = AU6601_CMD_6_BYTE_WO_CRC;
		break;
	default:
		dev_err(host->dev, "%s: cmd->flag (0x%02x) is not valid\n",
			mmc_hostname(mmc_from_priv(host)), mmc_resp_type(cmd));
		break;
	}

	if (set_timeout) {
		if (!cmd->data && cmd->busy_timeout)
			timeout = cmd->busy_timeout;
		else
			timeout = 10000;
		/* NOTAS 8.5 paso 1: durante el tuning Windows usa 1 s por comando */
		if (host->tuning)
			timeout = 1000;

		queue_delayed_work(system_dfl_wq, &host->timeout_work,
				   msecs_to_jiffies(timeout));
	}

	dev_dbg(host->dev, "xfer ctrl: 0x%02x; timeout: %lu\n", ctrl, timeout);
	alcor_write8(priv, ctrl | AU6601_CMD_START_XFER,
				 AU6601_CMD_XFER_CTRL);
}

/*
 * alcor-fix, NOTAS.md 8.3.1 / 8.5: Windows baja el reloj y reinicia la tarjeta
 * ante un fallo de tuning o un error de E/S en UHS. Aqui:
 *  - tuning fallido: se quitan los caps UHS y el nucleo, que apaga y reintenta
 *    la inicializacion, ya no pide S18R/1,8 V: la tarjeta acaba en High Speed.
 *  - error de E/S en SDR50: ademas se limita el reloj a 50 MHz sin reiniciar la
 *    tarjeta (SDR50 a 50 MHz es valido; evita desmontar un sistema de ficheros
 *    en uso, y mmc_claim_host/mmc_hw_reset no son accesibles a un driver de host).
 *    Al siguiente encendido la tarjeta se inicia sin UHS.
 * Se vuelve a permitir UHS al quitar la tarjeta (alcor_cd_work).
 */
#define ALCOR_UHS_CAPS_ALL	(MMC_CAP_UHS_SDR12 | MMC_CAP_UHS_SDR25 | MMC_CAP_UHS_SDR50 | MMC_CAP_UHS_SDR104)
#define ALCOR_UHS_FALLBACK_HZ	50000000

static void alcor_uhs_disable(struct alcor_sdmmc_host *host, const char *why)
{
	if (host->uhs_off)
		return;
	host->uhs_off = true;
	mmc_from_priv(host)->caps &= ~ALCOR_UHS_CAPS_ALL;
	dev_warn(host->dev, "alcor-fix: UHS desactivado (%s)\n", why);
}

static void alcor_set_clock(struct alcor_sdmmc_host *host, unsigned int clock);

static int alcor_get_cd(struct mmc_host *mmc);
static void alcor_request_complete(struct alcor_sdmmc_host *host, bool cancel_timeout);

/*
 * dma_bounce: bufer intermedio. Patron de sdhci_allocate_bounce_buffer(): un bufer contiguo reservado UNA vez y mapeado con
 * dma_map_single (BIDIRECTIONAL); las escrituras se copian al bufer antes del DMA y las lecturas desde el bufer despues,
 * con dma_sync_single_* en cada traspaso de propiedad. A diferencia de sdhci (64 KiB, cada peticion de una vez), aqui el
 * bufer es del tamano de una peticion (hasta 4 MiB) y el chip lo ve como UN segmento contiguo (tramos de dma_seg_max_pages
 * paginas, o una pagina por IRQ con dma_mode=0). Se reserva con GFP_DMA32: por debajo de 4 GiB (el chip solo direcciona
 * 32 bits); con IOMMU en traduccion tambien vale. Si no hay memoria contigua se prueba con 1 MiB y si no, sin bufer.
 */
static void alcor_bounce_free(void *data)
{
	struct alcor_sdmmc_host *host = data;

	if (!host->bounce_buf)
		return;
	dma_unmap_single(alcor_dma_dev(host), host->bounce_addr, host->bounce_size, DMA_BIDIRECTIONAL);
	__free_pages(host->bounce_pg, host->bounce_order);
	host->bounce_buf = NULL;
	host->bounce_pg = NULL;
}

static bool alcor_bounce_alloc(struct alcor_sdmmc_host *host, unsigned int want)
{
	unsigned int sizes[2] = { want, SZ_1M }, i;

	for (i = 0; i < ARRAY_SIZE(sizes); i++) {
		unsigned int size = sizes[i], order = get_order(size);
		struct page *pg;
		dma_addr_t a;

		if (i && size >= want)
			break;
		pg = alloc_pages(GFP_KERNEL | GFP_DMA32 | __GFP_NOWARN | __GFP_NORETRY, order);
		if (!pg)
			continue;
		a = dma_map_single(alcor_dma_dev(host), page_address(pg), size, DMA_BIDIRECTIONAL);
		if (dma_mapping_error(alcor_dma_dev(host), a) || (a & (AU6601_MAX_DMA_BLOCK_SIZE - 1)) ||
		    (u64)a + size > BIT_ULL(32)) {
			if (!dma_mapping_error(alcor_dma_dev(host), a))
				dma_unmap_single(alcor_dma_dev(host), a, size, DMA_BIDIRECTIONAL);
			__free_pages(pg, order);
			continue;
		}
		host->bounce_pg = pg;
		host->bounce_order = order;
		host->bounce_buf = page_address(pg);
		host->bounce_addr = a;
		host->bounce_size = size;
		if (devm_add_action_or_reset(host->dev, alcor_bounce_free, host))
			return false;
		return true;
	}
	return false;
}

/*
 * Al empezar una peticion con datos: decide si va por el bufer y, en escrituras, copia los datos. Se llama desde
 * alcor_request() (contexto de proceso, nada en vuelo: el bufer es unico y la peticion anterior ya termino, incluida la
 * copia de salida de las lecturas, que se hace antes de completarla). pre_req() no toca nada en este modo.
 */
static void alcor_bounce_start(struct alcor_sdmmc_host *host, struct mmc_request *mrq)
{
	struct mmc_data *data = mrq->data;
	struct mmc_command *cmd = mrq->cmd;
	unsigned int bytes;
	u64 t0;

	host->bounce_req = host->bounce_rd = 0;
	if (!host->bounce_buf || !data)
		return;
	if (cmd->opcode != MMC_READ_MULTIPLE_BLOCK && cmd->opcode != MMC_WRITE_MULTIPLE_BLOCK)
		return;
	bytes = data->blocks * data->blksz;
	/* el chip mueve paginas enteras de 4 KiB: lo demas (1 bloque, restos) va por PIO como siempre */
	if ((data->blksz & 3) || bytes < AU6601_MAX_DMA_BLOCK_SIZE || (bytes & (AU6601_MAX_DMA_BLOCK_SIZE - 1)) ||
	    bytes > host->bounce_size) {
		st.bnc_pio++;
		return;
	}
	if (data->flags & MMC_DATA_WRITE) {
		t0 = ktime_get_ns();
		dma_sync_single_for_cpu(alcor_dma_dev(host), host->bounce_addr, bytes, DMA_BIDIRECTIONAL);
		if (sg_copy_to_buffer(data->sg, data->sg_len, host->bounce_buf, bytes) != bytes) {
			st.bnc_pio++;
			return;
		}
		dma_sync_single_for_device(alcor_dma_dev(host), host->bounce_addr, bytes, DMA_BIDIRECTIONAL);
		st.bnc_ns += ktime_get_ns() - t0;
		st.bnc_bytes += bytes;
	} else {
		dma_sync_single_for_device(alcor_dma_dev(host), host->bounce_addr, bytes, DMA_BIDIRECTIONAL);
		host->bounce_rd = 1;
	}
	sg_init_one(&host->bounce_sg, host->bounce_buf, bytes);
	sg_dma_address(&host->bounce_sg) = host->bounce_addr;
	sg_dma_len(&host->bounce_sg) = bytes;
	host->bounce_req = 1;
	st.bnc_reqs++;
}

/* copia de salida de una lectura (proceso): bufer -> paginas del bloque, y recien entonces se completa la peticion */
static void alcor_bounce_work(struct work_struct *work)
{
	struct alcor_sdmmc_host *host = container_of(work, struct alcor_sdmmc_host, bounce_work);
	struct mmc_request *mrq;
	struct mmc_data *data;

	/*
	 * Under cmd_mutex like every other completion path (IRQ thread,
	 * timeout_work, cd_work). bounce_wait says this request is still
	 * the one that queued the copy: if cd_work (card removed) or a
	 * timeout completed it in between, host->mrq is NULL or already a
	 * NEW request, whose pages must not receive this buffer.
	 */
	mutex_lock(&host->cmd_mutex);
	mrq = host->mrq;
	if (!host->bounce_wait || !mrq) {
		host->bounce_wait = false;
		mutex_unlock(&host->cmd_mutex);
		return;
	}
	host->bounce_wait = false;
	data = mrq->data;
	if (data) {
		unsigned int bytes = data->blocks * data->blksz;
		u64 t0 = ktime_get_ns();

		/* direction must match the dma_map_single() of the buffer (BIDIRECTIONAL) */
		dma_sync_single_for_cpu(alcor_dma_dev(host), host->bounce_addr, bytes, DMA_BIDIRECTIONAL);
		if (sg_copy_from_buffer(data->sg, data->sg_len, host->bounce_buf, bytes) != bytes)
			data->error = -EIO;
		st.bnc_ns += ktime_get_ns() - t0;
		st.bnc_bytes += bytes;
	}
	alcor_request_complete(host, 1);
	mutex_unlock(&host->cmd_mutex);
}

static void alcor_request_complete(struct alcor_sdmmc_host *host,
				   bool cancel_timeout)
{
	struct mmc_request *mrq;

	/*
	 * If this work gets rescheduled while running, it will
	 * be run again afterwards but without any active request.
	 */
	if (!host->mrq)
		return;

	if (cancel_timeout)
		cancel_delayed_work(&host->timeout_work);

	mrq = host->mrq;

	/* lectura por el bufer sin errores: copiar a las paginas del bloque (en proceso) antes de completar */
	if (host->bounce_rd && mrq->data && !mrq->cmd->error && !mrq->data->error) {
		host->bounce_rd = 0;
		host->bounce_wait = true;
		queue_work(system_dfl_wq, &host->bounce_work);
		return;
	}
	host->bounce_rd = 0;
	host->bounce_req = 0;
	host->bounce_wait = false;	/* completed by another path: a queued copy must not run for it */

	if (dma_timing && host->tm_req0) {
		u64 now = ktime_get_ns();

		if (mrq->data) {
			host->tm_done = now;
			if (host->dma_used) {
				st.tm_reqs++;
				st.tm_req_ns += now - host->tm_req0;
			}
		} else if (mrq->cmd->opcode == MMC_SEND_STATUS) {
			st.tm_c13_n++;
			st.tm_c13_ns += now - host->tm_req0;
		}
		host->tm_req0 = 0;
	}

	dev_dbg(host->dev, "alcor-fix: CMD%u done: err=%d resp0=0x%08x%s\n",
		mrq->cmd->opcode, mrq->cmd->error, mrq->cmd->resp[0],
		mrq->data ? (mrq->data->error ? " (data error)" : " (data ok)") : "");

	if (host->dma_armed_req) {
		/*
		 * dma_used y no dma_on: alcor_finish_data() pone dma_on a 0 antes de llegar
		 * aqui (log 142314: dma_hecho=0 con un DMA que si funciono).
		 */
		if (host->dma_used && !mrq->cmd->error &&
		    !(mrq->data && mrq->data->error))
			st.dma_armed_done++;
		dev_info(host->dev,
			 "alcor-fix: DMA armado terminado: CMD%u arg=0x%08x cmd_err=%d data_err=%d bytes=%u dma_hecho=%d irq_buf_pio=%u irq_data_end=%u irq_dma_end=%u irq_cmd_end=%u irq_otras=%u paginas=%u rearmadas=%u dma_fallo=%u\n",
			 mrq->cmd->opcode, mrq->cmd->arg, mrq->cmd->error,
			 mrq->data ? mrq->data->error : 0,
			 mrq->data ? mrq->data->bytes_xfered : 0, host->dma_used,
			 host->aq_buf, host->aq_dend, host->aq_dmaend, host->aq_cmd, host->aq_other,
			 host->aq_pages, host->aq_pages ? host->aq_pages - 1 : 0, host->dma_failed);
		host->dma_armed_req = 0;
	}

	/* dma_mode=2: cualquier error en una peticion con tramos largos -> modo 0 el resto de la sesion */
	/*
	 * dma_mode=2: solo cuenta una peticion CON DATOS que se armo en tramos. dma_used y dma_run_max son de la
	 * ultima peticion de datos: un CMD13 (o cualquier comando sin datos) los hereda, asi que alcor_request()
	 * los pone a cero al empezar y aqui se exige mrq->data. Tampoco cuenta -ENOMEDIUM ni una tarjeta que
	 * ya no esta (extraccion en caliente: no es un fallo del chip ni del DMA).
	 */
	if (mrq->data && host->dma_used && host->dma_run_max > 1 && !host->dma_m2_off &&
	    (mrq->cmd->error || mrq->data->error) &&
	    mrq->cmd->error != -ENOMEDIUM && mrq->data->error != -ENOMEDIUM &&
	    alcor_get_cd(mmc_from_priv(host)))
		alcor_m2_anomaly(host, "error en una peticion con tramos de varias paginas");

	if (host->uhs_mode && !host->tuning && !host->clk_cap && mrq->data &&
	    ((mrq->cmd->error && mrq->cmd->error != -ENOMEDIUM) ||
	     (mrq->data->error && mrq->data->error != -ENOMEDIUM))) {
		alcor_uhs_disable(host, "error de E/S en SDR50/SDR104");
		host->clk_cap = true;
		host->uhs_mode = false;
		dev_warn(host->dev, "alcor-fix: UHS: error de E/S en SDR50/SDR104 (cmd=%d data=%d): reloj limitado a 50 MHz\n",
			 mrq->cmd->error, mrq->data->error);
		alcor_set_clock(host, ALCOR_UHS_FALLBACK_HZ);
	}

	host->mrq = NULL;
	host->cmd = NULL;
	host->data = NULL;
	host->dma_on = 0;

	mmc_request_done(mmc_from_priv(host), mrq);
}

static void alcor_finish_data(struct alcor_sdmmc_host *host)
{
	struct mmc_data *data;

	data = host->data;
	host->data = NULL;
	host->dma_on = 0;

	if (pio_stats && host->req_t0) {
		st.data_reqs++;
		st.data_ns += ktime_get_ns() - host->req_t0;
		st.data_blocks += data->blocks;
		host->req_t0 = 0;
	}
	if (host->dma_used)
		st.dma_reqs++;
	if (dma_timing && host->dma_used && host->tm_last) {
		u64 now = ktime_get_ns();

		st.tm_tail_n++;
		st.tm_tail_ns += now - host->tm_last;
		if (host->tm_dend > host->tm_last) {
			st.tm_dend_n++;
			st.tm_dend_ns += host->tm_dend - host->tm_last;
		}
		host->tm_last = host->tm_dend = 0;
	}
	/*
	 * El chip puede terminar antes de lo programado (p. ej. si en 0x6c se
	 * truncase la longitud): sin esto bytes_xfered diria que llego todo y la
	 * tarjeta tendria datos incompletos sin ningun error. Quedan paginas sin armar
	 * => la peticion es un error (el nucleo reintenta).
	 */
	if (host->dma_used && !data->error && host->sg_count) {
		st.dma_eio++;
		data->error = -EIO;
		dev_err(host->dev, "alcor-fix: DMA: el chip termino con %d segmentos DMA sin armar (de %u paginas); -EIO\n",
			host->sg_count, data->blocks * data->blksz / AU6601_MAX_DMA_BLOCK_SIZE);
		if (host->dma_run_max > 1)
			alcor_m2_anomaly(host, "el chip termino antes de lo armado");
	}

	/*
	 * The specification states that the block count register must
	 * be updated, but it does not specify at what point in the
	 * data flow. That makes the register entirely useless to read
	 * back so we have to assume that nothing made it to the card
	 * in the event of an error.
	 */
	if (data->error)
		data->bytes_xfered = 0;
	else
		data->bytes_xfered = data->blksz * data->blocks;

	/*
	 * Need to send CMD12 if -
	 * a) open-ended multiblock transfer (no CMD23)
	 * b) error in multiblock transfer
	 */
	if (data->stop &&
	    (data->error ||
	     !host->mrq->sbc)) {

		/*
		 * The controller needs a reset of internal state machines
		 * upon error conditions.
		 */
		if (data->error)
			alcor_reset(host, AU6601_RESET_CMD | AU6601_RESET_DATA);

		alcor_unmask_sd_irqs(host);
		alcor_send_cmd(host, data->stop, false);
		return;
	}

	alcor_request_complete(host, 1);
}

static void alcor_err_irq(struct alcor_sdmmc_host *host, u32 intmask)
{
	dev_dbg(host->dev, "ERR IRQ %x\n", intmask);

	if (host->cmd) {
		if (intmask & AU6601_INT_CMD_TIMEOUT_ERR)
			host->cmd->error = -ETIMEDOUT;
		else
			host->cmd->error = -EILSEQ;
	}

	if (host->data) {
		if (intmask & AU6601_INT_DATA_TIMEOUT_ERR)
			host->data->error = -ETIMEDOUT;
		else
			host->data->error = -EILSEQ;

		host->data->bytes_xfered = 0;
	}

	alcor_reset(host, AU6601_RESET_CMD | AU6601_RESET_DATA);
	alcor_request_complete(host, 1);
}

static int alcor_cmd_irq_done(struct alcor_sdmmc_host *host, u32 intmask)
{
	struct alcor_pci_priv *priv = host->alcor_pci;

	intmask &= AU6601_INT_CMD_END;

	if (!intmask)
		return true;

	/* got CMD_END but no CMD is in progress, wake thread an process the
	 * error
	 */
	if (!host->cmd)
		return false;

	if (host->cmd->flags & MMC_RSP_PRESENT) {
		struct mmc_command *cmd = host->cmd;

		cmd->resp[0] = alcor_read32be(priv, AU6601_REG_CMD_RSP0);
		dev_dbg(host->dev, "RSP0: 0x%04x\n", cmd->resp[0]);
		if (host->cmd->flags & MMC_RSP_136) {
			cmd->resp[1] =
				alcor_read32be(priv, AU6601_REG_CMD_RSP1);
			cmd->resp[2] =
				alcor_read32be(priv, AU6601_REG_CMD_RSP2);
			cmd->resp[3] =
				alcor_read32be(priv, AU6601_REG_CMD_RSP3);
			dev_dbg(host->dev, "RSP1,2,3: 0x%04x 0x%04x 0x%04x\n",
				cmd->resp[1], cmd->resp[2], cmd->resp[3]);
		}

	}

	host->cmd->error = 0;

	/* Processed actual command. */
	if (!host->data)
		return false;

	alcor_trigger_data_transfer(host);
	host->cmd = NULL;
	return true;
}

static void alcor_cmd_irq_thread(struct alcor_sdmmc_host *host, u32 intmask)
{
	intmask &= AU6601_INT_CMD_END;

	if (!intmask)
		return;

	if (!host->cmd && intmask & AU6601_INT_CMD_END) {
		dev_dbg(host->dev, "Got command interrupt 0x%08x even though no command operation was in progress.\n",
			intmask);
	}

	/* Processed actual command. */
	if (!host->data)
		alcor_request_complete(host, 1);
	else
		alcor_trigger_data_transfer(host);
	host->cmd = NULL;
}

static int alcor_data_irq_done(struct alcor_sdmmc_host *host, u32 intmask)
{
	u32 tmp;

	intmask &= AU6601_INT_DATA_MASK;

	/* nothing here to do */
	if (!intmask)
		return 1;

	/* we was too fast and got DATA_END after it was processed?
	 * lets ignore it for now.
	 */
	if (!host->data && intmask == AU6601_INT_DATA_END)
		return 1;

	/* looks like an error, so lets handle it. */
	if (!host->data)
		return 0;

	tmp = intmask & (AU6601_INT_READ_BUF_RDY | AU6601_INT_WRITE_BUF_RDY
			 | AU6601_INT_DMA_END);
	switch (tmp) {
	case 0:
		break;
	case AU6601_INT_READ_BUF_RDY:
		alcor_trf_block_pio(host, true);
		return 1;
	case AU6601_INT_WRITE_BUF_RDY:
		alcor_trf_block_pio(host, false);
		return 1;
	case AU6601_INT_DMA_END:
		if (dma_timing && host->dma_on)
			alcor_tm_page_end(host);
		if (host->dma_failed)
			break;
		if (host->dma_on && !alcor_dma_check_ptr(host)) {
			host->data->error = -EIO;
			host->dma_failed = 1;
			st.dma_eio++;
			dev_err(host->dev,
				"alcor-fix: DMA: puntero fuera de lo esperado (dma_ptr_strict=1); -EIO inmediato\n");
			return 0;
		}
		if (!host->sg_count)
			break;

		if (!alcor_data_set_dma(host)) {
			st.dma_eio++;
			/*
			 * A mitad de peticion no se puede volver a PIO (el chip ya
			 * esta en modo DMA): error de datos inmediato (-EIO) para
			 * que mmc_core reintente, en vez de esperar al timeout.
			 */
			host->data->error = -EIO;
			host->dma_failed = 1;
			dev_err(host->dev,
				"alcor-fix: DMA: no pude re-armar la pagina siguiente (quedaban %d); -EIO inmediato\n",
				host->sg_count);
			return 0;
		}
		/* hubo progreso: el limite vuelve a empezar (peticiones grandes) */
		mod_delayed_work(system_dfl_wq, &host->timeout_work,
				 msecs_to_jiffies(alcor_dma_watchdog_ms(host, host->data)));
		break;
	default:
		dev_err(host->dev, "Got READ_BUF_RDY and WRITE_BUF_RDY at same time\n");
		break;
	}

	if (intmask & AU6601_INT_DATA_END) {
		if (!host->dma_on && host->blocks) {
			alcor_trigger_data_transfer(host);
			return 1;
		} else {
			return 0;
		}
	}

	return 1;
}

static void alcor_data_irq_thread(struct alcor_sdmmc_host *host, u32 intmask)
{
	intmask &= AU6601_INT_DATA_MASK;

	if (!intmask)
		return;

	if (!host->data) {
		dev_dbg(host->dev, "Got data interrupt 0x%08x even though no data operation was in progress.\n",
			intmask);
		alcor_reset(host, AU6601_RESET_DATA);
		return;
	}

	if (!host->dma_failed && alcor_data_irq_done(host, intmask))
		return;

	if ((intmask & AU6601_INT_DATA_END) || !host->blocks ||
	    (host->dma_on && !host->sg_count) || host->dma_failed)
		alcor_finish_data(host);
}

static bool alcor_cd_raw(struct alcor_sdmmc_host *host);

static void alcor_cd_irq(struct alcor_sdmmc_host *host, u32 intmask)
{
	dev_dbg(host->dev, "card %s (irq; debounce %u ms)\n",
		intmask & AU6601_INT_CARD_REMOVE ? "removed" : "inserted",
		detect_delay_ms);

	/* cada flanco reinicia la ventana: solo cuenta el estado final estable */
	mod_delayed_work(system_dfl_wq, &host->cd_work,
			 msecs_to_jiffies(min(READ_ONCE(detect_delay_ms), 5000u)));
}

/*
 * Pasada la ventana de debounce se lee DETECT_STATUS. Si coincide con el
 * estado ya confirmado, el cambio se revirtio y se ignora. Si no, se confirma,
 * se cancela cualquier peticion en curso (solo si la tarjeta ya no esta) y se
 * avisa al nucleo.
 */
static void alcor_cd_work(struct work_struct *work)
{
	struct delayed_work *d = to_delayed_work(work);
	struct alcor_sdmmc_host *host = container_of(d, struct alcor_sdmmc_host,
						cd_work);
	bool raw = alcor_cd_raw(host);

	if (raw == host->cd_state) {
		dev_dbg(host->dev, "alcor-fix: deteccion: cambio revertido, ignorado (tarjeta %s)\n",
			raw ? "presente" : "ausente");
		return;
	}

	dev_dbg(host->dev, "alcor-fix: deteccion confirmada: tarjeta %s\n",
		raw ? "presente" : "ausente");

	mutex_lock(&host->cmd_mutex);
	WRITE_ONCE(host->cd_state, raw);
	if (!raw)
		host->uhs_fails = 0;	/* otra tarjeta: UHS vuelve a tener todos sus intentos */
	if (!raw && host->uhs_off) {
		/* tarjeta fuera: la siguiente puede volver a intentar UHS */
		host->uhs_off = false;
		host->clk_cap = false;
		mmc_from_priv(host)->caps |= host->uhs_caps;
	}
	if (!raw && host->no104) {
		host->no104 = false;
		mmc_from_priv(host)->caps |= host->uhs_caps;
	}

	if (!raw && host->mrq) {
		dev_dbg(host->dev, "cancel all pending tasks.\n");

		if (host->data)
			host->data->error = -ENOMEDIUM;

		if (host->cmd)
			host->cmd->error = -ENOMEDIUM;
		else
			host->mrq->cmd->error = -ENOMEDIUM;

		alcor_request_complete(host, 1);
	}
	mutex_unlock(&host->cmd_mutex);

	mmc_detect_change(mmc_from_priv(host), 0);
}

static irqreturn_t alcor_irq_thread(int irq, void *d)
{
	struct alcor_sdmmc_host *host = d;
	irqreturn_t ret = IRQ_HANDLED;
	u64 t0 = pio_stats ? ktime_get_ns() : 0;
	u32 intmask, tmp;

	mutex_lock(&host->cmd_mutex);

	intmask = host->irq_status_sd;

	/* some thing bad */
	if (unlikely(!intmask || AU6601_INT_ALL_MASK == intmask)) {
		dev_dbg(host->dev, "unexpected IRQ: 0x%04x\n", intmask);
		ret = IRQ_NONE;
		goto exit;
	}

	tmp = intmask & (AU6601_INT_CMD_MASK | AU6601_INT_DATA_MASK);
	if (tmp) {
		if (tmp & AU6601_INT_ERROR_MASK)
			alcor_err_irq(host, tmp);
		else {
			alcor_cmd_irq_thread(host, tmp);
			alcor_data_irq_thread(host, tmp);
		}
		intmask &= ~(AU6601_INT_CMD_MASK | AU6601_INT_DATA_MASK);
	}

	if (intmask & (AU6601_INT_CARD_INSERT | AU6601_INT_CARD_REMOVE)) {
		alcor_cd_irq(host, intmask);
		intmask &= ~(AU6601_INT_CARD_INSERT | AU6601_INT_CARD_REMOVE);
	}

	if (intmask & AU6601_INT_OVER_CURRENT_ERR) {
		dev_warn(host->dev,
			 "warning: over current detected!\n");
		intmask &= ~AU6601_INT_OVER_CURRENT_ERR;
	}

	if (intmask)
		dev_dbg(host->dev, "got not handled IRQ: 0x%04x\n", intmask);

exit:
	mutex_unlock(&host->cmd_mutex);
	alcor_unmask_sd_irqs(host);
	if (pio_stats) {
		st.thr_runs++;
		st.thr_ns += ktime_get_ns() - t0;
	}
	return ret;
}


static irqreturn_t alcor_irq(int irq, void *d)
{
	struct alcor_sdmmc_host *host = d;
	struct alcor_pci_priv *priv = host->alcor_pci;
	u64 t0 = pio_stats ? ktime_get_ns() : 0;
	u64 tin = dma_timing ? ktime_get_ns() : 0;
	u32 status, tmp;
	irqreturn_t ret;
	int cmd_done, data_done;

	status = alcor_read32(priv, AU6601_REG_INT_STATUS);
	if (!status)
		return IRQ_NONE;
	if (tin) {
		u64 trd = ktime_get_ns();

		host->tm_irq = tin;
		st.tm_stread_n++;
		st.tm_stread_ns += trd - tin;
		if ((status & AU6601_INT_DATA_END) && host->dma_used)
			host->tm_dend = tin;
		if ((status & AU6601_INT_CMD_END) && host->tm_cmd0) {
			st.tm_busy_n++;
			st.tm_busy_ns += tin - host->tm_cmd0;
			host->tm_cmd0 = 0;
		}
	}

	/* alcor-fix: 0xffffffff = dispositivo desaparecido, no son interrupciones */
	if (status == 0xffffffff) {
		/*
		 * La linea INTx (compartida) queda asertada y, si seguimos
		 * devolviendo IRQ_NONE, el nucleo acaba deshabilitando la IRQ
		 * (log 130229: "irq 19: nobody cared"), tambien para los demas
		 * dispositivos. Se enmascara INTx en el propio dispositivo (bit
		 * INTX_DISABLE del COMMAND PCI) y se deja de procesar. Esta IRQ
		 * se da por atendida; se vuelve a habilitar en el siguiente probe.
		 */
		if (!priv->dbg->gone_logged) {
			priv->dbg->gone_logged = true;
			pci_intx(priv->pdev, 0);
			dev_err(host->dev,
				"alcor-fix: INT_STATUS=0xffffffff, dispositivo desaparecido; INTx desactivada, dejo de procesar IRQ\n");
			return IRQ_HANDLED;
		}
		return IRQ_NONE;
	}

	alcor_write32(priv, status, AU6601_REG_INT_STATUS);

	if (host->dma_armed_req) {
		if (status & (AU6601_INT_READ_BUF_RDY | AU6601_INT_WRITE_BUF_RDY))
			host->aq_buf++;
		if (status & AU6601_INT_DATA_END)
			host->aq_dend++;
		if (status & AU6601_INT_DMA_END)
			host->aq_dmaend++;
		if (status & AU6601_INT_CMD_END)
			host->aq_cmd++;
		if (status & ~(AU6601_INT_READ_BUF_RDY | AU6601_INT_WRITE_BUF_RDY |
			       AU6601_INT_DATA_END | AU6601_INT_DMA_END |
			       AU6601_INT_CMD_END))
			host->aq_other++;
	}

	tmp = status & (AU6601_INT_READ_BUF_RDY | AU6601_INT_WRITE_BUF_RDY
			| AU6601_INT_DATA_END | AU6601_INT_DMA_END
			| AU6601_INT_CMD_END);
	if (tmp == status) {
		cmd_done = alcor_cmd_irq_done(host, tmp);
		data_done = alcor_data_irq_done(host, tmp);
		/* use fast path for simple tasks */
		if (cmd_done && data_done) {
			ret = IRQ_HANDLED;
			goto alcor_irq_done;
		}
	}

	host->irq_status_sd = status;
	ret = IRQ_WAKE_THREAD;
	alcor_mask_sd_irqs(host);
alcor_irq_done:
	if (pio_stats) {
		st.irqs++;
		st.irq_ns += ktime_get_ns() - t0;
		if (status & (AU6601_INT_READ_BUF_RDY | AU6601_INT_WRITE_BUF_RDY))
			st.irq_buf++;
		if (status & AU6601_INT_DATA_END)
			st.irq_dend++;
		if (status & AU6601_INT_DMA_END)
			st.irq_dmaend++;
		if (status & AU6601_INT_CMD_END)
			st.irq_cmd++;
		if (ret == IRQ_WAKE_THREAD)
			st.irq_wake++;
	}
	return ret;
}

/*
 * alcor-fix, NOTAS.md 2.2-2.4: reloj de la familia 6625. Tabla por rangos de
 * MHz (no se calcula el divisor), pad drive por banda y perfil del PLL.
 * Orden: pads, PLL (0x1a6/0x1aa), CLK_SELECT/DIVIDER (0x72), 0x88.
 * [HIPOTESIS] el orden de 0x88 respecto a 0x72 no esta claro en las notas.
 */
static void alcor_set_clock_6625(struct alcor_sdmmc_host *host,
				 unsigned int clock)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	unsigned int khz, mhz;
	u8 src, div, ext = 0, pd0, pd1;
	u16 sel;

	if (host->clk_cap && clock > ALCOR_UHS_FALLBACK_HZ)
		clock = ALCOR_UHS_FALLBACK_HZ;
	khz = clock / 1000;
	mhz = clock / 1000000;

	if (khz <= 50000) {
		pd0 = 0x01; pd1 = 0x00;
	} else if (khz <= 100000) {
		pd0 = 0x22; pd1 = 0x02;
	} else {
		pd0 = 0x43; pd1 = 0x04;
	}

	if (mhz < 2)		{ src = 0x00; div = 200; }
	else if (mhz < 5)	{ src = 0x00; div = 16; }
	else if (mhz < 10)	{ src = 0x10; div = 10; }
	else if (mhz < 20)	{ src = 0x10; div = 5; }
	else if (mhz < 25)	{ src = 0x20; div = 7; }
	else if (mhz < 40)	{ src = 0x10; div = 2; }
	else if (mhz < 50)	{ src = 0x30; div = 10; }
	else if (mhz < 60)	{ src = 0x10; div = 1; }
	else if (mhz < 80)	{ src = 0x30; div = 7; }
	else if (mhz < 100)	{ src = 0x30; div = 5; }
	else if (mhz < 130)	{ src = 0x30; div = 4; }
	else if (mhz < 194)	{ src = 0x30; div = 3; }
	else if (mhz < 208)	{ src = 0x30; div = 2; ext = 1; }
	else			{ src = 0xb0; div = 2; ext = 1; }

	sel = src | AU6601_CLK_ENABLE | ((div - 1) << 8);
	if (mhz >= 60)
		sel |= AU6601_CLK_X2_MODE;

	/*
	 * El nucleo llama a set_ios() entre comandos (p. ej. tras CMD0) sin que
	 * cambie el reloj. Windows reprograma pads, PLL y 0x72 solo cuando el
	 * reloj cambia (NOTAS 2.3/2.4): no reescribirlos si ya estan puestos.
	 */
	host->ident_clk = mhz < 2;
	if (clock)
		host->last_clock = clock;
	if (sel == host->last_sel)
		return;
	host->last_sel = sel;

	alcor_write8(priv, pd0, AU6601_PAD_DRIVE0);
	alcor_write8(priv, pd1, AU6601_PAD_DRIVE1);
	alcor_write8(priv, 0x00, AU6601_PAD_DRIVE2);

	if (mhz < 208) {
		alcor_write16(priv, 0x5e35, AU6625_REG_PLL_INIT);
		alcor_write8(priv, 0x40, AU6625_REG_PLL_SDM);
	} else {
		alcor_write16(priv, 0x6e98, AU6625_REG_PLL_INIT);
		alcor_write8(priv, 0x40, AU6625_REG_PLL_SDM);
	}

	alcor_write16(priv, sel, AU6601_CLK_SELECT);
	alcor_write8(priv, ext, AU6625_REG_CLK_EXT);

	dev_dbg(host->dev, "set freq %u Hz (6625): pads %02x/%02x, 0x72=0x%04x, 0x88=%u\n",
		clock, pd0, pd1, sel, ext);
	alcor_trace(priv, "set_clock %u Hz: 0x72=0x%04x pads %02x/%02x", clock,
		    sel, pd0, pd1);
}

static void alcor_set_clock(struct alcor_sdmmc_host *host, unsigned int clock)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	int i, diff = 0x7fffffff, tmp_clock = 0;
	u16 clk_src = 0;
	u8 clk_div = 0;

	if (clock == 0) {
		alcor_write16(priv, 0, AU6601_CLK_SELECT);
		host->last_sel = 0;
		host->ident_clk = false;
		return;
	}

	if (priv->variant != ALCOR_VAR_NONE) {
		alcor_set_clock_6625(host, clock);
		return;
	}

	for (i = 0; i < ARRAY_SIZE(alcor_pll_cfg); i++) {
		unsigned int tmp_div, tmp_diff;
		const struct alcor_pll_conf *cfg = &alcor_pll_cfg[i];

		tmp_div = DIV_ROUND_UP(cfg->clk_src_freq, clock);
		if (cfg->min_div > tmp_div || tmp_div > cfg->max_div)
			continue;

		tmp_clock = DIV_ROUND_UP(cfg->clk_src_freq, tmp_div);
		tmp_diff = abs(clock - tmp_clock);

		if (tmp_diff < diff) {
			diff = tmp_diff;
			clk_src = cfg->clk_src_reg;
			clk_div = tmp_div;
		}
	}

	clk_src |= ((clk_div - 1) << 8);
	clk_src |= AU6601_CLK_ENABLE;

	dev_dbg(host->dev, "set freq %d cal freq %d, use div %d, mod %x\n",
			clock, tmp_clock, clk_div, clk_src);

	alcor_write16(priv, clk_src, AU6601_CLK_SELECT);

}

static void alcor_set_timing(struct mmc_host *mmc, struct mmc_ios *ios)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);

	/* uhs: SDR12 (y cualquier modo a <= 25 MHz) sin bits de flanco, como Windows */
	if (ios->timing == MMC_TIMING_LEGACY ||
	    (host->uhs_caps && ios->clock <= 25000000)) {
		alcor_rmw8(host, AU6601_CLK_DELAY,
			    AU6601_CLK_POSITIVE_EDGE_ALL, 0);
	} else {
		alcor_rmw8(host, AU6601_CLK_DELAY,
			    0, AU6601_CLK_POSITIVE_EDGE_ALL);
	}
}

static void alcor_set_bus_width(struct mmc_host *mmc, struct mmc_ios *ios)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);
	struct alcor_pci_priv *priv = host->alcor_pci;

	if (ios->bus_width == MMC_BUS_WIDTH_1) {
		alcor_write8(priv, 0, AU6601_REG_BUS_CTRL);
	} else if (ios->bus_width == MMC_BUS_WIDTH_4) {
		alcor_write8(priv, AU6601_BUS_WIDTH_4BIT,
			      AU6601_REG_BUS_CTRL);
	} else
		dev_err(host->dev, "Unknown BUS mode\n");

}

/*
 * Estado de CMD (bit 15 de 0x84) y DAT0-3 (bits 3:0). El bit 15 es el bit 7 del
 * byte 0x85 (AU6601_OPT_CMD_LINE_LEVEL al leerlo); no hay lectura de 16 bits en
 * alcor_pci, asi que se leen los dos bytes.
 */
static void alcor_uhs_dump(struct alcor_sdmmc_host *host, const char *tag)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	u8 lo, hi;

	if (!uhs_diag)
		return;
	lo = alcor_read8(priv, AU6601_DATA_PIN_STATE);
	hi = alcor_read8(priv, AU6601_OPT);	/* 0x85 = byte alto de 0x84 en lectura de 16 bits */
	dev_info(host->dev,
		 "alcor-fix: UHS diag [%s]: 0x84=0x%04x (CMD=%u DAT3-0=0x%x) 0x85=0x%02x 0xf1=0x%02x 0xeb=0x%02x\n",
		 tag, hi << 8 | lo, hi >> 7, lo & ALCOR_VLINES_MASK, hi,
		 alcor_read8(priv, AU6625_REG_OPT_F1), alcor_read8(priv, AU6625_REG_CFG_EB));
}

/*
 * Estado del reloj y de la alimentacion (diagnostico). NOTAS no define un bit
 * "SDCLK corriendo"; lo que se sabe: 0x72 bit 0 = habilitacion del reloj (0 =
 * parado), 0x83 = 0 es lo que Windows llama "parar SDCLK" (NOTAS 8.1) y 0x7a /
 * 0x70 = salida / alimentacion de la tarjeta.
 */
static void alcor_uhs_clkdump(struct alcor_sdmmc_host *host, const char *tag)
{
	struct alcor_pci_priv *priv = host->alcor_pci;

	if (!uhs_diag)
		return;
	dev_info(host->dev,
		 "alcor-fix: UHS clk [%s]: 0x83=0x%02x 0x72=0x%02x%02x 0x88=0x%02x 0x86=0x%02x 0x69=0x%02x 0x70=0x%02x 0x7a=0x%02x 0x82=0x%02x pads=%02x/%02x/%02x PLL 0x1a5=0x%02x 0x1a6=0x%02x%02x 0x1a8=0x%02x%02x 0x1aa=0x%02x\n",
		 tag, alcor_read8(priv, AU6601_DATA_XFER_CTRL),
		 alcor_read8(priv, AU6601_CLK_SELECT + 1), alcor_read8(priv, AU6601_CLK_SELECT),
		 alcor_read8(priv, AU6625_REG_CLK_EXT), alcor_read8(priv, AU6601_CLK_DELAY),
		 alcor_read8(priv, AU6601_TIME_OUT_CTRL), alcor_read8(priv, AU6601_POWER_CONTROL),
		 alcor_read8(priv, AU6601_OUTPUT_ENABLE), alcor_read8(priv, AU6601_REG_BUS_CTRL),
		 alcor_read8(priv, AU6601_PAD_DRIVE0), alcor_read8(priv, AU6601_PAD_DRIVE1),
		 alcor_read8(priv, AU6601_PAD_DRIVE2),
		 alcor_read8(priv, AU6625_REG_PLL_SSC), alcor_read8(priv, AU6625_REG_PLL_INIT + 1),
		 alcor_read8(priv, AU6625_REG_PLL_INIT), alcor_read8(priv, AU6625_REG_PLL_STEP + 1),
		 alcor_read8(priv, AU6625_REG_PLL_STEP), alcor_read8(priv, AU6625_REG_PLL_SDM));
}

/*
 * Volcado de BAR0 0x00-0xFF de Windows en SDR104 (docs/windows-mmio-sdr104-20261219.txt;
 * tarjeta montada en UHS, en reposo). Solo para el diff de uhs_diag.
 */
static const u8 alcor_win_mmio[256] = {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,	/* 00 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* 10 */
	0x00, 0x00, 0x00, 0x53, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* 20 */
	0x00, 0x00, 0x09, 0x00, 0xBF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* 30 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* 40 */
	0x20, 0x03, 0x10, 0x00, 0x08, 0x90, 0x05, 0x90, 0x00, 0x72, 0x00, 0x03, 0x78, 0x84, 0x3C, 0x10,	/* 50 */
	0x00, 0x02, 0x00, 0x00, 0xFF, 0xFD, 0x00, 0x06, 0x0B, 0x7D, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,	/* 60 */
	0x01, 0x00, 0xB3, 0x01, 0x30, 0x01, 0x81, 0x71, 0xFF, 0x00, 0x01, 0x43, 0x04, 0x00, 0x00, 0x25,	/* 70 */
	0x28, 0x40, 0x20, 0x00, 0xFF, 0x81, 0xCB, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* 80 */
	0x00, 0x00, 0x00, 0x00, 0x3B, 0x01, 0x7F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* 90 */
	0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* A0 */
	0x00, 0x00, 0x00, 0x00, 0x3A, 0x00, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* B0 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* C0 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* D0 */
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* E0 */
	0x01, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xEC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	/* F0 */
};

/*
 * Volcado completo de 0x10-0xFF con el formato del volcado de Windows y diff contra
 * el. 0x00-0x0F (punteros/estado de DMA y el FIFO de datos en 0x08) NO se leen ni se
 * comparan. Solo lecturas. El estado de la tarjeta (1,8 V o no, reloj, etc.) difiere
 * a proposito: hay que mirar que diferencias son relevantes.
 */
static void alcor_uhs_fulldump(struct alcor_sdmmc_host *host, const char *tag)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	u8 v[256];
	char line[64];
	int i, j, ndiff = 0;

	if (!uhs_diag)
		return;
	memset(v, 0, sizeof(v));
	for (i = 0x10; i < 0x100; i++)
		v[i] = alcor_read8(priv, i);

	dev_info(host->dev, "alcor-fix: UHS volcado BAR0 0x00-0xFF [%s] (0x00-0x0F no se leen: xx)\n", tag);
	for (i = 0; i < 0x100; i += 16) {
		int n = 0;

		for (j = 0; j < 16; j++) {
			if (i == 0)
				n += scnprintf(line + n, sizeof(line) - n, "xx ");
			else
				n += scnprintf(line + n, sizeof(line) - n, "%02X ", v[i + j]);
		}
		dev_info(host->dev, "alcor-fix: UHS %02X: %s\n", i, line);
	}
	for (i = 0x10; i < 0x100; i++) {
		if (v[i] == alcor_win_mmio[i])
			continue;
		ndiff++;
		dev_info(host->dev, "alcor-fix: UHS diff 0x%02x: linux=0x%02x windows=0x%02x (xor 0x%02x)\n",
			 i, v[i], alcor_win_mmio[i], v[i] ^ alcor_win_mmio[i]);
	}
	dev_info(host->dev, "alcor-fix: UHS diff [%s]: %d bytes distintos de Windows en 0x10-0xFF\n", tag, ndiff);
}

/*
 * Volcado de 0x100-0x1FF (NOTAS 8.12). El analisis de AmPeStorU.sys no encuentra NINGUN acceso
 * (ni lectura ni escritura) de Windows a MMIO > 0xFF salvo escrituras al bloque del PLL
 * 0x1a5/0x1a6/0x1a8/0x1aa; no hay informacion sobre los demas: podrian ser de prueba o
 * borrarse al leer. Por defecto solo se lee 0x1A0-0x1AF (el bloque del PLL, que se escribe en
 * cada cambio de reloj); el resto se muestra como xx salvo con uhs_diag=2. Solo lecturas.
 */
static void alcor_uhs_hidump(struct alcor_sdmmc_host *host, const char *tag)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	int i, j;

	if (!uhs_diag)
		return;
	dev_info(host->dev, "alcor-fix: UHS volcado BAR0 0x100-0x1FF [%s] (xx = no leido; uhs_diag=2 lee todo)\n", tag);
	for (i = 0x100; i < 0x200; i += 16) {
		char line[64];
		int n = 0;
		bool safe = uhs_diag >= 2 || i == 0x1a0;

		for (j = 0; j < 16; j++) {
			if (safe)
				n += scnprintf(line + n, sizeof(line) - n, "%02X ", alcor_read8(priv, i + j));
			else
				n += scnprintf(line + n, sizeof(line) - n, "xx ");
		}
		dev_info(host->dev, "alcor-fix: UHS %03X: %s\n", i, line);
	}
}

#define ALCOR_WIN_STRICT	64	/* uhs_win bit 6: comprobacion estricta de lineas en alto */

static bool alcor_lines_all(struct alcor_sdmmc_host *host, bool high)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	u8 dat = alcor_read8(priv, AU6601_DATA_PIN_STATE) & ALCOR_VLINES_MASK;
	bool cmd = alcor_read8(priv, AU6601_OPT) & AU6601_OPT_CMD_LINE_LEVEL;

	return high ? (dat == ALCOR_VLINES_MASK && cmd) : (dat == 0 && !cmd);
}

static int alcor_card_busy(struct mmc_host *mmc)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);
	struct alcor_pci_priv *priv = host->alcor_pci;
	unsigned char vchk = host->vchk;
	u8 status;

	/*
	 * NOTAS 8.1 pasos 3 y 6, solo si se envio CMD11. El nucleo llama aqui
	 * justo despues de CMD11 (espera "ocupado" = todo en bajo) y despues del
	 * cambio (ocupado = alguna linea no esta en alto -> -EAGAIN y ciclo de
	 * alimentacion, es decir, se vuelve a 3,3 V).
	 */
	if (vchk != ALCOR_VCHK_NONE) {
		bool busy;

		host->vchk = ALCOR_VCHK_NONE;
		if (vchk == ALCOR_VCHK_HIGH && uhs_check_ms)
			msleep(min(uhs_check_ms, 1000u));
		alcor_uhs_dump(host, vchk == ALCOR_VCHK_LOW ? "tras CMD11" : "comprobacion en alto (tras la espera uhs_check_ms)");
		if (vchk == ALCOR_VCHK_LOW)
			busy = alcor_lines_all(host, false);
		else
			busy = !alcor_lines_all(host, true);
		if (vchk == ALCOR_VCHK_HIGH && !(uhs_win & ALCOR_WIN_STRICT)) {
			/*
			 * NOTAS 8.13: a 1,8 V la lectura de 0x84 NO refleja las lineas en este chip
			 * (la EVO entra en SDR50 y SDR104 con 0x84 leyendo 0x01f0 todo el rato), asi
			 * que no se usa para decidir: se registra y se sigue; la validacion es el
			 * tuning (CMD19) y, si falla, el fallback a 3,3 V. uhs_win bit 6 devuelve
			 * la comprobacion estricta de antes.
			 */
			if (busy)
				dev_info(host->dev,
					 "alcor-fix: UHS: 0x84=0x%02x%02x tras el cambio a 1,8 V (lineas no en alto): informativo, no se usa para decidir (NOTAS 8.13)\n",
					 alcor_read8(priv, AU6601_OPT), alcor_read8(priv, AU6601_DATA_PIN_STATE));
			busy = false;
			host->uhs_bypass = true;
			host->uhs_fails = 0;
		} else if ((vchk == ALCOR_VCHK_LOW) != busy) {
			host->uhs_fails++;
		} else if (vchk == ALCOR_VCHK_HIGH) {
			host->uhs_fails = 0;
		}
		if (uhs_diag && ((vchk == ALCOR_VCHK_LOW) != busy || vchk == ALCOR_VCHK_HIGH)) {
			/* fin de la captura: tras la comprobacion final o al primer fallo */
			alcor_mmio_rec_dump(host->dev, vchk == ALCOR_VCHK_LOW ? "CMD11 -> fallo tras CMD11" :
					    "CMD11 -> comprobacion final");
			alcor_uhs_clkdump(host, "comprobacion final");
			alcor_uhs_fulldump(host, vchk == ALCOR_VCHK_LOW ? "fallo tras CMD11" : "tras el cambio de tension");
			alcor_uhs_hidump(host, vchk == ALCOR_VCHK_LOW ? "fallo tras CMD11" : "tras el cambio de tension");
		}
		dev_info(host->dev, "alcor-fix: UHS: lineas CMD/DAT0-3 %s tras %s: %s\n",
			 vchk == ALCOR_VCHK_LOW ? "en bajo" : "en alto",
			 vchk == ALCOR_VCHK_LOW ? "CMD11" : "el cambio de tension",
			 (vchk == ALCOR_VCHK_LOW) == busy ? (host->uhs_bypass && vchk == ALCOR_VCHK_HIGH ? "no se usa para decidir (NOTAS 8.13)" : "correcto") : "FALLO");
		return busy;
	}

	/* Check whether dat[0:3] low */
	status = alcor_read8(priv, AU6601_DATA_PIN_STATE);

	return !(status & AU6601_BUS_STAT_DAT_MASK);
}

/*
 * alcor-fix, NOTAS.md 8.5 (la rutina de tuning): tuning de la fase de muestreo.
 * Barre las 16 fases en MMIO 0x86[3:0] con una sola prueba de CMD19 por fase
 * (el nucleo compara los 64 bytes con el patron estandar en mmc_send_tuning()),
 * con 0x69 = 0x0c durante el barrido, elige el centro del tramo consecutivo de
 * fases buenas mas largo (empates: el primero; sin dar la vuelta de 15 a 0) y lo
 * escribe en 0x86[3:0]; despues restaura 0x69. Windows solo ajusta con reloj
 * > 50 MHz. No se hace la segunda pasada con ACMD13 de Windows (NOTAS 8.5 paso 3,
 * PROBABLE) ni re-tuning periodico (Windows no lo tiene): el nucleo puede
 * pedirlo por su cuenta tras un error CRC.
 */
#define ALCOR_TUNE_PHASES	16
#define ALCOR_TUNE_TIMEOUT_CNT	0x0c

static int alcor_execute_tuning(struct mmc_host *mmc, u32 opcode)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);
	struct alcor_pci_priv *priv = host->alcor_pci;
	int ph, best_start = -1, best_len = 0, run_start = -1, chosen;
	u8 base, saved_cnt, line[ALCOR_TUNE_PHASES + 1];
	u16 good = 0;
	int ret = 0;
	unsigned int passes;
	bool wrapped = false;

	if (mmc->ios.clock <= 50000000)
		return 0;	/* NOTAS 8.5: solo con reloj > 50 MHz */

	mutex_lock(&host->cmd_mutex);
	saved_cnt = alcor_read8(priv, AU6601_TIME_OUT_CTRL);
	base = alcor_read8(priv, AU6601_CLK_DELAY) & 0xf0;
	alcor_write8(priv, ALCOR_TUNE_TIMEOUT_CNT, AU6601_TIME_OUT_CTRL);
	host->tuning = true;
	mutex_unlock(&host->cmd_mutex);

	passes = clamp(READ_ONCE(tune_passes), 1u, 4u);
	for (ph = 0; ph < ALCOR_TUNE_PHASES; ph++) {
		unsigned int p;
		bool ok = true;

		mutex_lock(&host->cmd_mutex);
		alcor_write8(priv, base | ph, AU6601_CLK_DELAY);
		mutex_unlock(&host->cmd_mutex);

		for (p = 0; p < passes && ok; p++)
			ok = mmc_send_tuning(mmc, opcode, NULL) == 0;
		if (ok)
			good |= BIT(ph);
	}

	for (ph = 0; ph <= ALCOR_TUNE_PHASES; ph++) {
		bool ok = ph < ALCOR_TUNE_PHASES && (good & BIT(ph));

		line[ph] = ph == ALCOR_TUNE_PHASES ? 0 : (ok ? 'X' : '-');
		if (ok && run_start < 0)
			run_start = ph;
		if (!ok && run_start >= 0) {
			if (ph - run_start > best_len) {
				best_len = ph - run_start;
				best_start = run_start;
			}
			run_start = -1;
		}
	}

	/*
	 * tune_wrap: longest run on the circle (phase 15 is followed by 0). Scan two laps and
	 * cap the run at 16; all 16 good keeps the linear result (0..15, centre 7).
	 */
	if (READ_ONCE(tune_wrap) && good && good != 0xffff) {
		int run = 0, wstart = -1, wlen = 0;

		for (ph = 0; ph < 2 * ALCOR_TUNE_PHASES; ph++) {
			if (good & BIT(ph % ALCOR_TUNE_PHASES)) {
				if (!run)
					run_start = ph;
				if (++run > wlen && run <= ALCOR_TUNE_PHASES) {
					wlen = run;
					wstart = run_start;
				}
			} else {
				run = 0;
			}
		}
		if (wlen > best_len) {
			best_len = wlen;
			best_start = wstart;
			wrapped = true;
		}
	}

	mutex_lock(&host->cmd_mutex);
	host->tuning = false;
	alcor_write8(priv, saved_cnt, AU6601_TIME_OUT_CTRL);
	if (best_len) {
		chosen = (best_start + (best_len - 1) / 2) % ALCOR_TUNE_PHASES;	/* (inicio + fin) >> 1 */
		alcor_write8(priv, base | chosen, AU6601_CLK_DELAY);
		dev_info(host->dev,
			 "alcor-fix: UHS: tuning CMD%u: fases buenas 0x%04x [%s] (0..15), tramo %d-%d%s, elegida %d (passes=%u)\n",
			 opcode, good, line, best_start % ALCOR_TUNE_PHASES,
			 (best_start + best_len - 1) % ALCOR_TUNE_PHASES, wrapped ? " (circular)" : "",
			 chosen, passes);
	} else {
		alcor_write8(priv, base, AU6601_CLK_DELAY);
		dev_err(host->dev, "alcor-fix: UHS: tuning CMD%u FALLIDO: ninguna de las 16 fases es buena\n",
			opcode);
		if (mmc->ios.timing == MMC_TIMING_UHS_SDR104 && !host->no104) {
			/* SDR104 -> SDR50: el nucleo apaga y reintenta la tarjeta sin el cap SDR104 */
			host->no104 = true;
			mmc->caps &= ~MMC_CAP_UHS_SDR104;
			dev_warn(host->dev, "alcor-fix: UHS: SDR104 sin fase buena: se reintenta en SDR50\n");
		} else {
			alcor_uhs_disable(host, "tuning fallido");
		}
		ret = -EIO;	/* el nucleo apaga y reintenta; ya sin el cap (SDR104) o sin caps UHS */
	}
	mutex_unlock(&host->cmd_mutex);

	return ret;
}

static bool alcor_cd_raw(struct alcor_sdmmc_host *host)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	u8 detect;

	detect = alcor_read8(priv, AU6601_DETECT_STATUS)
		& AU6601_DETECT_STATUS_M;
	return detect == AU6601_SD_DETECTED;
}

/*
 * alcor-fix: devuelve el estado CONFIRMADO tras el debounce, no el pin en
 * crudo: durante un rebote mecanico (~13 ms en las pruebas) el pin se lee
 * «ausente» y los comandos en curso fallaban con -ENOMEDIUM.
 */
static int alcor_get_cd(struct mmc_host *mmc)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);

	return READ_ONCE(host->cd_state);
}

static int alcor_get_ro(struct mmc_host *mmc)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);
	struct alcor_pci_priv *priv = host->alcor_pci;
	u8 status;

	/* get write protect pin status */
	status = alcor_read8(priv, AU6601_INTERFACE_MODE_CTRL);

	return !!(status & AU6601_SD_CARD_WP);
}

static void alcor_request(struct mmc_host *mmc, struct mmc_request *mrq)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);

	mutex_lock(&host->cmd_mutex);

	host->mrq = mrq;
	/* estado de DMA de la peticion anterior: no debe verlo un comando sin datos (CMD13, etc.) */
	host->dma_used = 0;
	host->dma_run_max = 1;
	alcor_bounce_start(host, mrq);
	if (dma_timing) {
		host->tm_req0 = ktime_get_ns();
		/* intervalo entre peticiones de datos (se ignora si > 1 s: usuario parado) */
		if (mrq->data && host->tm_done && host->tm_req0 - host->tm_done < 1000000000ULL) {
			st.tm_gap_n++;
			st.tm_gap_ns += host->tm_req0 - host->tm_done;
		}
	}

	alcor_trace(host->alcor_pci, "request: CMD%u arg=0x%08x", mrq->cmd->opcode,
		    mrq->cmd->arg);

	if (mrq->cmd->opcode == SD_SWITCH_VOLTAGE && uhs_tries && host->uhs_fails >= uhs_tries) {
		dev_warn(host->dev, "alcor-fix: UHS: %u cambios a 1,8 V fallidos (uhs_tries): no se envia CMD11, la tarjeta sigue en High Speed a 3,3 V\n",
			 host->uhs_fails);
		mrq->cmd->error = -EOPNOTSUPP;
		alcor_request_complete(host, 1);
	} else if (alcor_get_cd(mmc)) {
		/* check if card is present then send command and data */
		alcor_send_cmd(host, mrq->cmd, true);
	} else {
		mrq->cmd->error = -ENOMEDIUM;
		alcor_request_complete(host, 1);
	}

	mutex_unlock(&host->cmd_mutex);
}

static void alcor_pre_req(struct mmc_host *mmc,
			   struct mmc_request *mrq)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);
	struct mmc_data *data = mrq->data;
	struct mmc_command *cmd = mrq->cmd;
	struct scatterlist *sg;
	unsigned int i, sg_len;

	if (!data || !cmd)
		return;

	data->host_cookie = COOKIE_UNMAPPED;

	/* dma_bounce: no se mapea nada aqui (el bufer es unico y la peticion anterior aun lo puede estar usando) */
	if (host->bounce_buf)
		return;

	/* alcor-fix, NOTAS.md 7.C.18 y 4: PIO salvo use_dma (o force_pio=0, como antes) */
	if (use_dma == 0 && force_pio)
		return;
	if (use_dma == 2 && cmd->opcode != MMC_READ_MULTIPLE_BLOCK) {
		/* escritura armada (diagnostico): solo CMD25 y solo si dma_arm_write == 1 */
		if (!(cmd->opcode == MMC_WRITE_MULTIPLE_BLOCK &&
		      alcor_dma_solo_armado() && READ_ONCE(dma_arm_write) == 1))
			return;
	}

	/* FIXME: looks like the DMA engine works only with CMD18 */
	if (cmd->opcode != MMC_READ_MULTIPLE_BLOCK
			&& cmd->opcode != MMC_WRITE_MULTIPLE_BLOCK)
		return;
	/*
	 * We don't do DMA on "complex" transfers, i.e. with
	 * non-word-aligned buffers or lengths. A future improvement
	 * could be made to use temporary DMA bounce-buffers when these
	 * requirements are not met.
	 *
	 * Also, we don't bother with all the DMA setup overhead for
	 * short transfers.
	 */
	if (data->blocks * data->blksz < AU6601_MAX_DMA_BLOCK_SIZE)
		return;

	if (data->blksz & 3)
		return;

	for_each_sg(data->sg, sg, data->sg_len, i) {
		/* modo 0: una pagina por segmento; dma_mode=2: tiradas de paginas enteras (el bloque puede unir paginas contiguas) */
		if (host->dma_m2 ? (!sg->length || sg->length & (AU6601_MAX_DMA_BLOCK_SIZE - 1))
				 : sg->length != AU6601_MAX_DMA_BLOCK_SIZE)
			return;
		if (sg->offset != 0)
			return;
	}

	/* This data might be unmapped at this time */

	/*
	 * dma_mode=2: el hijo de plataforma comparte el dma_parms del PCI (mfd_add_device) y el nucleo MMC
	 * fija en mmc_init_queue() el segmento maximo de ese dispositivo a mmc->max_seg_size cada vez que
	 * crea la cola de una tarjeta. Por eso en modo 2 mmc->max_seg_size = max_blk_count * 512 (ver
	 * alcor_init_mmc) y el IOMMU puede fusionar (__finalise_sg usa dma_get_max_seg_size()). Si algo lo
	 * pisara, no habria error (los segmentos se parten en paginas): solo se avisa una vez.
	 */
	if (host->dma_m2 && dma_get_max_seg_size(alcor_dma_dev(host)) < max_blk_count * 512)
		dev_warn_once(host->dev, "alcor-fix: dma_mode=2: el segmento DMA maximo del PCI es %u B (< %u): el IOMMU no fusionara\n",
			      dma_get_max_seg_size(alcor_dma_dev(host)), max_blk_count * 512);
	sg_len = dma_map_sg(alcor_dma_dev(host), data->sg, data->sg_len,
			    mmc_get_dma_dir(data));
	if (READ_ONCE(dma_map_dbg) > 0) {
		struct scatterlist *dsg;
		int di;

		dma_map_dbg--;
		dev_info(host->dev,
			 "alcor-fix: dma_map_sg: CMD%u nents=%u devuelto=%d max_seg=%u boundary=0x%lx modo efectivo: %s (mmc->max_seg_size=%u)\n",
			 cmd->opcode, data->sg_len, sg_len,
			 dma_get_max_seg_size(alcor_dma_dev(host)),
			 dma_get_seg_boundary(alcor_dma_dev(host)),
			 host->dma_m2 ? "tramos (dma_mode=2)" : "una pagina (dma_mode=0)", mmc->max_seg_size);
		for_each_sg(data->sg, dsg, min_t(int, sg_len, 4), di)
			dev_info(host->dev, "alcor-fix: dma_map_sg:   [%d] dma=0x%llx len=%u\n",
				 di, (u64)sg_dma_address(dsg), sg_dma_len(dsg));
	}
	if (!sg_len)
		return;

	if (host->dma_m2) {
		/*
		 * dma_mode=2: el IOMMU puede haber fusionado paginas en segmentos DMA largos
		 * (menos segmentos que paginas). Cada segmento debe tener direccion y longitud
		 * multiplos de 4 KiB, ser de 32 bits y no cruzar 4 GiB (el contador es de
		 * paginas y la direccion de 32 bits); el total debe ser exactamente la
		 * peticion. Si no, la peticion entera va por PIO (los segmentos ya estan
		 * mapeados y no se pueden rehacer sin fusion).
		 */
		unsigned long total = 0;

		for_each_sg(data->sg, sg, sg_len, i) {
			u64 a = sg_dma_address(sg), l = sg_dma_len(sg);

			if (!l || (l | a) & (AU6601_MAX_DMA_BLOCK_SIZE - 1) ||
			    a + l > BIT_ULL(32))
				goto unmap;
			total += l;
		}
		if (total != data->blocks * data->blksz)
			goto unmap;
	} else {
		/*
		 * El motor mueve exactamente una pagina de 4 KiB alineada por direccion.
		 * Si el mapeo (IOMMU/swiotlb) no deja segmentos asi, se usa PIO.
		 */
		if (sg_len != data->sg_len)
			goto unmap;
		for_each_sg(data->sg, sg, sg_len, i) {
			if (sg_dma_len(sg) != AU6601_MAX_DMA_BLOCK_SIZE ||
			    (sg_dma_address(sg) & (AU6601_MAX_DMA_BLOCK_SIZE - 1)))
				goto unmap;
		}
	}

	data->host_cookie = COOKIE_MAPPED;
	data->sg_count = sg_len;
	return;

unmap:
	dma_unmap_sg(alcor_dma_dev(host), data->sg, data->sg_len,
		     mmc_get_dma_dir(data));
}

static void alcor_post_req(struct mmc_host *mmc,
			    struct mmc_request *mrq,
			    int err)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);
	struct mmc_data *data = mrq->data;

	if (!data)
		return;

	if (data->host_cookie == COOKIE_MAPPED) {
		dma_unmap_sg(alcor_dma_dev(host),
			     data->sg,
			     data->sg_len,
			     mmc_get_dma_dir(data));
	}

	data->host_cookie = COOKIE_UNMAPPED;
}

/*
 * alcor-fix, NOTAS.md 2.6: secuencia de encendido de la familia 6625.
 * Cada paso va seguido de una traza BAR0/COMMAND; ademas, cada escritura
 * MMIO comprueba BAR0 (alcor_pci) para localizar el registro del reinicio.
 */
static void alcor_power_on_6625(struct alcor_sdmmc_host *host,
				struct mmc_ios *ios)
{
	struct alcor_pci_priv *priv = host->alcor_pci;

	host->vchk = ALCOR_VCHK_NONE;
	host->clk_cap = false;	/* un encendido nuevo reinicia la tarjeta: sin limite */
	alcor_aspm_off(priv, "power on");
	alcor_trace(priv, "power_on: inicio (clock=%u)", ios->clock);

	/* 1. apagado previo */
	alcor_rmw8(host, AU6601_OUTPUT_ENABLE, AU6601_SD_CARD, 0);
	alcor_rmw8(host, AU6601_POWER_CONTROL, AU6601_SD_CARD, 0);
	alcor_write8(priv, 0, AU6601_OPT);
	msleep(min(READ_ONCE(pwr_off_ms), 2000u));
	alcor_trace(priv, "power_on 1: apagado previo + %u ms", pwr_off_ms);

	/* 2-3 */
	alcor_write8(priv, AU6601_SD_CARD, AU6601_ACTIVE_CTRL);
	alcor_trace(priv, "power_on 2: ACTIVE_CTRL=1");
	alcor_write8(priv, 0, AU6601_OPT);
	alcor_trace(priv, "power_on 3: OPT=0 (3,3 V)");

	/* 4. CLK_DELAY segun variante (A: 0x10, B: 0x00) */
	alcor_write8(priv, priv->variant == ALCOR_VAR_A ? 0x10 : 0x00,
		     AU6601_CLK_DELAY);
	alcor_trace(priv, "power_on 4: CLK_DELAY");

	/* 5-6 */
	alcor_write8(priv, 0, AU6601_REG_BUS_CTRL);
	alcor_rmw8(host, AU6601_CLK_DELAY, AU6601_CLK_POSITIVE_EDGE_ALL, 0);
	alcor_trace(priv, "power_on 5-6: BUS_CTRL=0, CLK_DELAY &= 0x3f");

	/* 7. reloj de identificacion (pads Sdr25, PLL 400, 0x72=0xC701, 0x88=0) */
	host->last_sel = 0;	/* forzar la reprogramacion tras el encendido */
	alcor_set_clock(host, ios->clock);
	alcor_trace(priv, "power_on 7: reloj de identificacion");

	/* 8. POWER, 20 ms, OUTPUT, DATA_XFER_CTRL=0x80, 20 ms */
	alcor_rmw8(host, AU6601_POWER_CONTROL, 0, AU6601_SD_CARD);
	alcor_trace(priv, "power_on 8a: POWER_CONTROL |= 1");
	msleep(20);
	alcor_rmw8(host, AU6601_OUTPUT_ENABLE, 0, AU6601_SD_CARD);
	alcor_trace(priv, "power_on 8b: OUTPUT_ENABLE |= 1");
	alcor_write8(priv, AU6601_DATA_WRITE, AU6601_DATA_XFER_CTRL);
	alcor_trace(priv, "power_on 8c: DATA_XFER_CTRL=0x80");
	msleep(20);

	/* 9 */
	alcor_write8(priv, 0x7d, AU6601_TIME_OUT_CTRL);
	if (pwr_settle_ms)
		msleep(min(READ_ONCE(pwr_settle_ms), 2000u));
	alcor_trace(priv, "power_on 9: TIME_OUT_CTRL=0x7d (fin)");
}

static void alcor_set_power_mode(struct mmc_host *mmc, struct mmc_ios *ios)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);
	struct alcor_pci_priv *priv = host->alcor_pci;

	switch (ios->power_mode) {
	case MMC_POWER_OFF:
		host->vchk = ALCOR_VCHK_NONE;
		alcor_set_clock(host, ios->clock);
		/* set all pins to input */
		alcor_write8(priv, 0, AU6601_OUTPUT_ENABLE);
		/* turn of VDD */
		alcor_write8(priv, 0, AU6601_POWER_CONTROL);
		break;
	case MMC_POWER_UP:
		break;
	case MMC_POWER_ON:
		if (priv->variant != ALCOR_VAR_NONE) {
			alcor_power_on_6625(host, ios);
			break;
		}
		/* This is most trickiest part. The order and timings of
		 * instructions seems to play important role. Any changes may
		 * confuse internal state engine if this HW.
		 * FIXME: If we will ever get access to documentation, then this
		 * part should be reviewed again.
		 */

		/* enable SD card mode */
		alcor_write8(priv, AU6601_SD_CARD,
			      AU6601_ACTIVE_CTRL);
		/* set signal voltage to 3.3V */
		alcor_write8(priv, 0, AU6601_OPT);
		/* no documentation about clk delay, for now just try to mimic
		 * original driver.
		 */
		alcor_write8(priv, 0x20, AU6601_CLK_DELAY);
		/* set BUS width to 1 bit */
		alcor_write8(priv, 0, AU6601_REG_BUS_CTRL);
		/* set CLK first time */
		alcor_set_clock(host, ios->clock);
		/* power on VDD */
		alcor_write8(priv, AU6601_SD_CARD,
			      AU6601_POWER_CONTROL);
		/* wait until the CLK will get stable */
		mdelay(20);
		/* set CLK again, mimic original driver. */
		alcor_set_clock(host, ios->clock);

		/* enable output */
		alcor_write8(priv, AU6601_SD_CARD,
			      AU6601_OUTPUT_ENABLE);
		/* The clk will not work on au6621. We need to trigger data
		 * transfer.
		 */
		alcor_write8(priv, AU6601_DATA_WRITE,
			      AU6601_DATA_XFER_CTRL);
		/* configure timeout. Not clear what exactly it means. */
		alcor_write8(priv, 0x7d, AU6601_TIME_OUT_CTRL);
		mdelay(100);
		break;
	default:
		dev_err(host->dev, "Unknown power parameter\n");
	}
}

static void alcor_set_ios(struct mmc_host *mmc, struct mmc_ios *ios)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);

	mutex_lock(&host->cmd_mutex);

	host->uhs_mode = !host->clk_cap && (ios->timing == MMC_TIMING_UHS_SDR50 ||
					    ios->timing == MMC_TIMING_UHS_SDR104) &&
			 ios->clock > ALCOR_UHS_FALLBACK_HZ;
	dev_dbg(host->dev, "set ios. bus width: %x, power mode: %x\n",
		ios->bus_width, ios->power_mode);
	alcor_trace(host->alcor_pci, "set_ios: power=%u clock=%u bus=%u timing=%u",
		    ios->power_mode, ios->clock, ios->bus_width, ios->timing);

	if (ios->power_mode != host->cur_power_mode) {
		alcor_set_power_mode(mmc, ios);
		host->cur_power_mode = ios->power_mode;
	} else {
		alcor_set_timing(mmc, ios);
		alcor_set_bus_width(mmc, ios);
		alcor_set_clock(host, ios->clock);
	}

	mutex_unlock(&host->cmd_mutex);
}

static int alcor_signal_voltage_switch(struct mmc_host *mmc,
				       struct mmc_ios *ios)
{
	struct alcor_sdmmc_host *host = mmc_priv(mmc);
	struct alcor_pci_priv *priv = host->alcor_pci;
	int ret = 0;

	mutex_lock(&host->cmd_mutex);

	switch (ios->signal_voltage) {
	case MMC_SIGNAL_VOLTAGE_330:
		host->vchk = ALCOR_VCHK_NONE;
		alcor_rmw8(host, AU6601_OPT, AU6601_OPT_SD_18V, 0);
		break;
	case MMC_SIGNAL_VOLTAGE_180:
		/*
		 * NOTAS 8.1 pasos 4-5. El nucleo ya paro el reloj (0x72 = 0) antes de
		 * llamar aqui: pads Sdr100 para el cambio, DATA_XFER_CTRL (0x83) = 0,
		 * 1 ms, OPT = 0x01 (byte completo, solo 1,8 V), 1 ms, 0x83 = 0x80.
		 * Cuando el nucleo reanude el reloj, set_clock() reescribe los pads
		 * Sdr25 y el reloj de identificacion (como el paso 5 de Windows) y
		 * despues llama a card_busy() para la comprobacion "todo en alto".
		 * Diferencia con Windows: este mantiene el reloj ~10 ms parado y
		 * lo reanuda 10 ms antes de comprobar; el nucleo espera 10 ms parado
		 * y 1 ms despues. [HIPOTESIS] que el chip tolera ese reparto.
		 */
		host->uhs_bypass = false;
		alcor_write8(priv, 0x43, AU6601_PAD_DRIVE0);
		alcor_write8(priv, 0x04, AU6601_PAD_DRIVE1);
		alcor_write8(priv, 0x00, AU6601_PAD_DRIVE2);
		alcor_write8(priv, 0, AU6601_DATA_XFER_CTRL);
		msleep(1);
		alcor_write8(priv, AU6601_OPT_SD_18V, AU6601_OPT);
		msleep(1);
		alcor_write8(priv, AU6601_DATA_WRITE, AU6601_DATA_XFER_CTRL);
		host->last_sel = 0;	/* los pads cambiaron: forzar la reprogramacion del reloj */
		if ((uhs_win & 1) && host->last_clock)
			alcor_set_clock(host, host->last_clock);	/* NOTAS 8.9: como Windows, sin dejar 0x72 a 0 */
		if (uhs_diag) {
			/* tiempos desde la reanudacion de 0x83: 1, 5, 10 y 20 ms */
			msleep(1);
			alcor_uhs_dump(host, "+1 ms del cambio");
			msleep(4);
			alcor_uhs_dump(host, "+5 ms del cambio");
			msleep(5);
			alcor_uhs_dump(host, "+10 ms del cambio");
			msleep(10);
			alcor_uhs_dump(host, "+20 ms del cambio");
			alcor_uhs_clkdump(host, "+20 ms del cambio (reloj parado por el nucleo)");
		}
		host->vchk = ALCOR_VCHK_HIGH;
		if (!(alcor_read8(priv, AU6601_OPT) & AU6601_OPT_SD_18V)) {
			dev_err(host->dev, "alcor-fix: UHS: OPT no quedo en 1,8 V\n");
			host->vchk = ALCOR_VCHK_NONE;
			host->uhs_fails++;
			ret = -EIO;	/* el nucleo hace el ciclo de alimentacion (3,3 V) */
		}
		break;
	default:
		/* No signal voltage switch required */
		break;
	}

	mutex_unlock(&host->cmd_mutex);
	return ret;
}

static const struct mmc_host_ops alcor_sdc_ops = {
	.card_busy	= alcor_card_busy,
	.get_cd		= alcor_get_cd,
	.get_ro		= alcor_get_ro,
	.post_req	= alcor_post_req,
	.pre_req	= alcor_pre_req,
	.request	= alcor_request,
	.set_ios	= alcor_set_ios,
	.start_signal_voltage_switch = alcor_signal_voltage_switch,
	.execute_tuning = alcor_execute_tuning,
};

static void alcor_timeout_timer(struct work_struct *work)
{
	struct delayed_work *d = to_delayed_work(work);
	struct alcor_sdmmc_host *host = container_of(d, struct alcor_sdmmc_host,
						timeout_work);
	mutex_lock(&host->cmd_mutex);

	/*
	 * Stale run: the timer expired while another path held cmd_mutex and
	 * completed the request (its cancel_delayed_work() cannot stop a work
	 * that is already running). If a new request, or DMA progress, has
	 * armed the timeout again meanwhile, the work is pending: this run
	 * belongs to the old arming and must not time out host->mrq.
	 */
	if (delayed_work_pending(&host->timeout_work)) {
		mutex_unlock(&host->cmd_mutex);
		return;
	}

	dev_dbg(host->dev, "triggered timeout\n");
	if (host->mrq) {
		dev_err(host->dev, "Timeout waiting for hardware interrupt.\n");

		if (host->data) {
			host->data->error = -ETIMEDOUT;
		} else {
			if (host->cmd)
				host->cmd->error = -ETIMEDOUT;
			else
				host->mrq->cmd->error = -ETIMEDOUT;
		}

		alcor_reset(host, AU6601_RESET_CMD | AU6601_RESET_DATA);
		alcor_request_complete(host, 0);
	}

	mutex_unlock(&host->cmd_mutex);
}

static void alcor_hw_init(struct alcor_sdmmc_host *host)
{
	struct alcor_pci_priv *priv = host->alcor_pci;
	struct alcor_dev_cfg *cfg = priv->cfg;

	/* FIXME: This part is a mimics HW init of original driver.
	 * If we will ever get access to documentation, then this part
	 * should be reviewed again.
	 */

	alcor_trace(priv, "hw_init: inicio");
	host->last_sel = 0;	/* tras reset/resume el reloj hay que reprogramarlo */

	/* reset command state engine */
	alcor_reset(host, AU6601_RESET_CMD);
	alcor_trace(priv, "hw_init: tras reset CMD");

	alcor_write8(priv, 0, AU6601_DMA_BOUNDARY);
	/* enable sd card mode */
	alcor_write8(priv, AU6601_SD_CARD, AU6601_ACTIVE_CTRL);

	/* set BUS width to 1 bit */
	alcor_write8(priv, 0, AU6601_REG_BUS_CTRL);

	/* reset data state engine */
	alcor_reset(host, AU6601_RESET_DATA);
	/* Not sure if a voodoo with AU6601_DMA_BOUNDARY is really needed */
	alcor_write8(priv, 0, AU6601_DMA_BOUNDARY);

	if (priv->variant != ALCOR_VAR_NONE) {
		/* NOTAS.md 2.10 y 2.2: 0x74 = 0x30; pads de baja velocidad (Sdr25) */
		alcor_write8(priv, 0x30, AU6601_INTERFACE_MODE_CTRL);
		alcor_write8(priv, 0x01, AU6601_PAD_DRIVE0);
		alcor_write8(priv, 0x00, AU6601_PAD_DRIVE1);
		alcor_write8(priv, 0x00, AU6601_PAD_DRIVE2);
	} else {
		alcor_write8(priv, 0, AU6601_INTERFACE_MODE_CTRL);
		/* not clear what we are doing here. */
		alcor_write8(priv, 0x44, AU6601_PAD_DRIVE0);
		alcor_write8(priv, 0x44, AU6601_PAD_DRIVE1);
		alcor_write8(priv, 0x00, AU6601_PAD_DRIVE2);
	}
	alcor_trace(priv, "hw_init: tras 0x74 y pads");

	/* for 6601 - dma_boundary; for 6621 - dma_page_cnt
	 * exact meaning of this register is not clear.
	 */
	alcor_write8(priv, alcor_dma6625(host) ? 1 : cfg->dma, AU6601_DMA_BOUNDARY);

	/* make sure all pins are set to input and VDD is off */
	alcor_write8(priv, 0, AU6601_OUTPUT_ENABLE);
	alcor_write8(priv, 0, AU6601_POWER_CONTROL);

	/* NOTAS.md 7.A.5: DETECT_STATUS 0x00 y luego 0x80 (solo familia 6625) */
	if (priv->variant != ALCOR_VAR_NONE) {
		alcor_write8(priv, 0x00, AU6601_DETECT_STATUS);
		alcor_trace(priv, "hw_init: tras DETECT_STATUS=0x00");
	}
	alcor_write8(priv, AU6601_DETECT_EN, AU6601_DETECT_STATUS);
	alcor_trace(priv, "hw_init: tras DETECT_STATUS=0x80 (DETECT_STATUS=0x%02x)",
		    alcor_read8(priv, AU6601_DETECT_STATUS));
	/* now we should be safe to enable IRQs */
	alcor_unmask_sd_irqs(host);
	/* estado inicial; se vuelve a comprobar tras la ventana de debounce */
	WRITE_ONCE(host->cd_state, alcor_cd_raw(host));
	queue_delayed_work(system_dfl_wq, &host->cd_work,
			   msecs_to_jiffies(detect_delay_ms));
	alcor_trace(priv, "hw_init: fin");
}

static void alcor_hw_uninit(struct alcor_sdmmc_host *host)
{
	struct alcor_pci_priv *priv = host->alcor_pci;

	alcor_mask_sd_irqs(host);
	alcor_reset(host, AU6601_RESET_CMD | AU6601_RESET_DATA);

	alcor_write8(priv, 0, AU6601_DETECT_STATUS);

	alcor_write8(priv, 0, AU6601_OUTPUT_ENABLE);
	alcor_write8(priv, 0, AU6601_POWER_CONTROL);

	alcor_write8(priv, 0, AU6601_OPT);
}

static void alcor_init_mmc(struct alcor_sdmmc_host *host)
{
	struct mmc_host *mmc = mmc_from_priv(host);

	mmc->f_min = AU6601_MIN_CLOCK;
	mmc->f_max = AU6601_MAX_CLOCK;
	mmc->ocr_avail = MMC_VDD_33_34;
	if (host->alcor_pci->variant != ALCOR_VAR_NONE) {
		/*
		 * alcor-fix, NOTAS.md 7.B.8 y 7.B.13: sin MMC y sin UHS.
		 * Se quitan TODOS los caps UHS (tambien SDR12/SDR25): con
		 * cualquiera de ellos el nucleo pide S18R en ACMD41 y
		 * negociaria 1,8 V (CMD11), que aun no esta implementado como
		 * en Windows.
		 */
		mmc->caps = MMC_CAP_4_BIT_DATA | MMC_CAP_SD_HIGHSPEED;
		mmc->caps2 = MMC_CAP2_NO_SDIO | MMC_CAP2_NO_MMC;
		/*
		 * Con uhs=50 (o 104) se habilitan SDR12/25/50: ahora si hay
		 * conmutacion a 1,8 V como Windows (NOTAS 8.1) y tuning (8.5).
		 */
		if (uhs == 50 || uhs == 104) {
			host->uhs_caps = MMC_CAP_UHS_SDR12 | MMC_CAP_UHS_SDR25 | MMC_CAP_UHS_SDR50;
			if (uhs == 104)
				host->uhs_caps |= MMC_CAP_UHS_SDR104;
			mmc->caps |= host->uhs_caps;
			dev_info(host->dev, "alcor-fix: UHS-I habilitado (SDR12/SDR25/SDR50%s), experimental\n",
				 uhs == 104 ? "/SDR104" : "");
		} else if (uhs) {
			dev_warn(host->dev, "alcor-fix: uhs=%d no valido (0, 50 o 104): UHS desactivado\n", uhs);
		}
	} else {
		mmc->caps = MMC_CAP_4_BIT_DATA | MMC_CAP_SD_HIGHSPEED
			| MMC_CAP_UHS_SDR12 | MMC_CAP_UHS_SDR25 | MMC_CAP_UHS_SDR50
			| MMC_CAP_UHS_SDR104 | MMC_CAP_UHS_DDR50;
		mmc->caps2 = MMC_CAP2_NO_SDIO;
	}
	mmc->ops = &alcor_sdc_ops;

	/* The hardware does DMA data transfer of 4096 bytes to/from a single
	 * buffer address. Scatterlists are not supported at the hardware
	 * level, however we can work with them at the driver level,
	 * provided that each segment is exactly 4096 bytes in size.
	 * Upon DMA completion of a single segment (signalled via IRQ), we
	 * immediately proceed to transfer the next segment from the
	 * scatterlist.
	 *
	 * The overall request is limited to 240 sectors, matching the
	 * original vendor driver.
	 */
	if (max_blk_count != ALCOR_BLK_COUNT_DEF) {
		uint tope = host->dma_m2 ? ALCOR_BLK_COUNT_MAX_M2 : ALCOR_BLK_COUNT_MAX;
		uint v = clamp(round_down(max_blk_count, 8u), 8u, tope);

		if (v != max_blk_count) {
			dev_warn(host->dev, "alcor-fix: max_blk_count=%u no valido (multiplo de 8, 8..%u%s); uso %u\n",
				 max_blk_count, tope, host->dma_m2 ? "" : "; mas de 2048 solo con dma_mode=2", v);
			max_blk_count = v;
		}
		if (v > ALCOR_BLK_COUNT_DEF && mbc_auto)
			dev_info(host->dev, "alcor-fix: max_blk_count=%u (automatico): peticiones de hasta %u KiB\n", v, v / 2);
		else if (v > ALCOR_BLK_COUNT_DEF)
			dev_warn(host->dev, "alcor-fix: max_blk_count=%u (> %d del driver original): peticiones de hasta %u KiB, EXPERIMENTAL\n",
				 v, ALCOR_BLK_COUNT_DEF, v / 2);
	}
	if (host->bounce_buf && max_blk_count * 512 > host->bounce_size) {
		dev_warn(host->dev, "alcor-fix: dma_bounce: el bufer es de %u KiB: max_blk_count %u -> %u\n",
			 host->bounce_size / 1024, max_blk_count, host->bounce_size / 512);
		max_blk_count = host->bounce_size / 512;
	}
	/* una pagina de 4 KiB por segmento: max_segs debe cubrir la peticion entera */
	mmc->max_segs = max_t(uint, AU6601_MAX_DMA_SEGMENTS, max_blk_count / 8);
	/*
	 * dma_mode=2: el bloque puede unir paginas fisicamente contiguas hasta una peticion entera, y el nucleo
	 * MMC copia este valor al segmento maximo de DMA del PCI (ver alcor_pre_req). Modo 0: una pagina.
	 */
	mmc->max_seg_size = host->dma_m2 ? max_blk_count * 512 : AU6601_MAX_DMA_BLOCK_SIZE;
	mmc->max_blk_count = max_blk_count;
	mmc->max_req_size = mmc->max_blk_count * mmc->max_blk_size;
	dma_set_max_seg_size(host->dev, mmc->max_seg_size);
	if (use_dma || !force_pio) {
		/* limites del DMA en el dispositivo que realmente lo hace (PCI) */
		if (host->dma_m2) {
			/*
			 * dma_mode=2: __finalise_sg() del IOMMU solo concatena paginas con IOVA contigua
			 * mientras el segmento no pase de dma_get_max_seg_size() del dispositivo del
			 * mapeo (el PCI, que si tiene dma_parms; el hijo de plataforma no importa) y no
			 * cruce dma_get_seg_boundary(). Se deja crecer el segmento hasta una peticion
			 * entera y se fija el limite de 4 GiB (el chip solo direcciona 32 bits; el
			 * valor ya es el de por defecto, pero no se depende de eso).
			 */
			unsigned int lim = max_blk_count * 512;

			/* ambas son void (y avisan con WARN si el dispositivo no tiene dma_parms): se comprueba leyendo */
			dma_set_max_seg_size(alcor_dma_dev(host), lim);
			dma_set_seg_boundary(alcor_dma_dev(host), 0xffffffff);
			if (dma_get_max_seg_size(alcor_dma_dev(host)) != lim ||
			    dma_get_seg_boundary(alcor_dma_dev(host)) != 0xffffffff) {
				dev_warn(host->dev, "alcor-fix: dma_mode=2: no se pudo fijar el segmento maximo de DMA a %u B; uso dma_mode=0\n", lim);
				host->dma_m2 = 0;
				mmc->max_seg_size = AU6601_MAX_DMA_BLOCK_SIZE;
				dma_set_max_seg_size(alcor_dma_dev(host), mmc->max_seg_size);
				if (max_blk_count > ALCOR_BLK_COUNT_MAX) {	/* sin dma_mode=2 el tope vuelve a 1 MiB */
					max_blk_count = ALCOR_BLK_COUNT_MAX;
					mmc->max_blk_count = max_blk_count;
					mmc->max_req_size = max_blk_count * mmc->max_blk_size;
					mmc->max_segs = max_t(uint, AU6601_MAX_DMA_SEGMENTS, max_blk_count / 8);
				}
			} else {
				dev_info(host->dev, "alcor-fix: dma_mode=2: segmento DMA maximo %u B, limite de segmento 0x%lx\n",
					 lim, dma_get_seg_boundary(alcor_dma_dev(host)));
			}
		} else {
			dma_set_max_seg_size(alcor_dma_dev(host), mmc->max_seg_size);
		}
		/* si swiotlb rebota (>4 GiB con mascara de 32 bits), conservar la alineacion de 4 KiB */
		dma_set_min_align_mask(alcor_dma_dev(host), AU6601_MAX_DMA_BLOCK_SIZE - 1);
	}
}

static int alcor_pci_sdmmc_drv_probe(struct platform_device *pdev)
{
	struct alcor_pci_priv *priv = pdev->dev.platform_data;
	struct mmc_host *mmc;
	struct alcor_sdmmc_host *host;
	bool bounce_want = false, sin_traduccion = false;
	int ret;

	/* valores automaticos (NOTAS 11.7): se resuelven una vez, por familia de chip; lo puesto a mano manda */
	{
		bool f6625 = priv->variant != ALCOR_VAR_NONE;

		if (use_dma == -1)
			use_dma = f6625 ? 1 : 0;
		if (uhs == -1)
			uhs = f6625 ? 104 : 0;
		if (dma_mode == -1)
			dma_mode = (f6625 && use_dma) ? 2 : 0;
		if (dma_bounce == -1)
			dma_bounce = use_dma == 1 ? 2 : 0;
		if (dma_mode2_writes == -1)
			dma_mode2_writes = dma_mode == 2;
		if (dma_seg_max_pages == 0)
			dma_seg_max_pages = dma_mode == 2 ? 1024 : 1;
		if (max_blk_count == 0) {
			max_blk_count = dma_mode == 2 ? ALCOR_BLK_COUNT_MAX_M2 : ALCOR_BLK_COUNT_DEF;
			mbc_auto = true;
		}
		dev_info(&pdev->dev, "alcor-fix: parametros efectivos: use_dma=%d uhs=%d dma_mode=%d dma_bounce=%d max_blk_count=%u dma_seg_max_pages=%u dma_mode2_writes=%d\n",
			 use_dma, uhs, dma_mode, dma_bounce, max_blk_count, dma_seg_max_pages, dma_mode2_writes);
	}

	/* use_dma: 0=PIO, 1=DMA lecturas y escrituras, 2=DMA solo lecturas */
	if (use_dma < 0 || use_dma > 2) {
		dev_warn(&pdev->dev, "alcor-fix: use_dma=%d no valido (0=PIO, 1=DMA lectura y escritura, 2=DMA solo lectura); uso use_dma=0\n", use_dma);
		use_dma = 0;
	}
	if (dma_bounce < 0 || dma_bounce > 2) {
		dev_warn(&pdev->dev, "alcor-fix: dma_bounce=%d no valido (0=no, 1=siempre, 2=solo sin IOMMU de traduccion); uso 0\n", dma_bounce);
		dma_bounce = 0;
	}
	if (dma_bounce && use_dma != 1) {
		dev_warn(&pdev->dev, "alcor-fix: dma_bounce=%d exige use_dma=1 (use_dma=%d); uso dma_bounce=0\n", dma_bounce, use_dma);
		dma_bounce = 0;
	}
	if (use_dma) {
		struct device *dd = &priv->pdev->dev;
		struct iommu_domain *dom = iommu_get_domain_for_dev(dd);
		bool traduce = dom && (dom->type & __IOMMU_DOMAIN_DMA_API);

		bounce_want = dma_bounce == 1 || (dma_bounce == 2 && !traduce);
		sin_traduccion = !traduce;
		if (traduce) {
			dev_info(&pdev->dev, "alcor-fix: IOMMU en traduccion (dominio tipo 0x%x); DMA permitido\n", dom->type);
		} else if (bounce_want) {
			dev_info(&pdev->dev, "alcor-fix: sin IOMMU de traduccion (%s): el DMA ira por el bufer intermedio (dma_bounce=%d) si se puede reservar\n",
				 dom ? "dominio identity u otro" : "sin IOMMU", dma_bounce);
		} else if (dma_sin_iommu) {
			dev_warn(&pdev->dev, "alcor-fix: use_dma=%d SIN IOMMU de traduccion (%s) por dma_sin_iommu=1: un DMA con direccion equivocada escribiria en RAM\n",
				 use_dma, dom ? "dominio identity u otro" : "sin IOMMU");
		} else {
			dev_warn(&pdev->dev, "alcor-fix: use_dma=%d pero %s no tiene un dominio IOMMU de traduccion (%s); uso use_dma=0. Activa la IOMMU (intel_iommu=on) o pasa dma_sin_iommu=1 bajo tu responsabilidad\n",
				 use_dma, dev_name(dd), dom ? "dominio identity u otro" : "sin IOMMU");
			use_dma = 0;
		}
	}

	mmc = devm_mmc_alloc_host(&pdev->dev, sizeof(*host));
	if (!mmc) {
		dev_err(&pdev->dev, "Can't allocate MMC\n");
		return -ENOMEM;
	}

	if (strcmp(alcor_fix_abi, ALCOR_FIX_ABI)) {
		dev_err(&pdev->dev,
			"alcor-fix: alcor_pci incompatible (ABI '%s', alcor espera '%s'): modulos de compilaciones distintas\n",
			alcor_fix_abi, ALCOR_FIX_ABI);
		return -ENODEV;
	}

	host = mmc_priv(mmc);
	host->dev = &pdev->dev;
	host->cur_power_mode = MMC_POWER_UNDEFINED;
	host->alcor_pci = priv;
	INIT_WORK(&host->bounce_work, alcor_bounce_work);

	if (bounce_want) {
		/* tamano pedido: lo que max_blk_count dara (8192 solo si se pide dma_mode=2), con 1 MiB de segunda opcion */
		unsigned int blk = clamp(round_down(max_blk_count, 8u), 8u, dma_mode == 2 ? (uint)ALCOR_BLK_COUNT_MAX_M2 : (uint)ALCOR_BLK_COUNT_MAX);

		if (alcor_bounce_alloc(host, blk * 512)) {
			dev_info(&pdev->dev, "alcor-fix: bufer intermedio de %u KiB (dma 0x%llx, por debajo de 4 GiB); las peticiones se copian de/hacia el\n",
				 host->bounce_size / 1024, (u64)host->bounce_addr);
		} else if (sin_traduccion && !dma_sin_iommu) {
			dev_warn(&pdev->dev, "alcor-fix: no se pudo reservar el bufer intermedio y no hay IOMMU de traduccion: uso use_dma=0 (PIO)\n");
			use_dma = 0;
		} else {
			dev_warn(&pdev->dev, "alcor-fix: no se pudo reservar el bufer intermedio: sigo con el camino normal%s\n",
				 sin_traduccion ? " (dma_sin_iommu=1)" : " (IOMMU en traduccion)");
		}
	}

	/* dma_mode=2 solo con DMA, familia 6625 e IOMMU en traduccion (dma_sin_iommu NO lo permite) */
	if (dma_mode != 0 && dma_mode != 2) {
		dev_warn(&pdev->dev, "alcor-fix: dma_mode=%d no valido (0=una pagina por IRQ, 2=tramos; 1 reservado para ADMA, no implementado); uso 0\n", dma_mode);
		dma_mode = 0;
	}
	if (dma_mode == 2) {
		struct iommu_domain *dom = iommu_get_domain_for_dev(&priv->pdev->dev);

		if (!use_dma)
			dev_warn(&pdev->dev, "alcor-fix: dma_mode=2 necesita use_dma != 0; uso dma_mode=0\n");
		else if (priv->variant == ALCOR_VAR_NONE)
			dev_warn(&pdev->dev, "alcor-fix: dma_mode=2 solo en la familia 6625; uso dma_mode=0\n");
		else if (!host->bounce_buf && (!dom || !(dom->type & __IOMMU_DOMAIN_DMA_API)))
			dev_warn(&pdev->dev, "alcor-fix: dma_mode=2 necesita un dominio IOMMU de traduccion o dma_bounce; uso dma_mode=0\n");
		else {
			host->dma_m2 = 1;
			dev_info(&pdev->dev, "alcor-fix: dma_mode=2: tramos de hasta %u paginas%s; lecturas%s\n",
				 clamp_t(uint, dma_seg_max_pages, 1, ALCOR_DMA_SEG_HARD_MAX),
				 dma_seg_max_pages > ALCOR_DMA_SEG_HARD_MAX ? " (limitado al tope)" : "",
				 dma_mode2_writes ? " y escrituras" : " solamente");
		}
	}

	/* max_blk_count automatico: 4 MiB solo si dma_mode=2 quedo efectivo; si no, 240 (sin avisos de tope) */
	if (mbc_auto && !host->dma_m2)
		max_blk_count = ALCOR_BLK_COUNT_DEF;

	dev_dbg(&pdev->dev, "alcor-fix: %s sdmmc probe, CHIP=0x%02x REV=0x%02x variante=%d\n",
		ALCOR_FIX_VERSION, priv->chip, priv->rev, priv->variant);
	alcor_trace(priv, "sdmmc probe: inicio");
	if (!dma_verify_addr && use_dma != 2)
		dev_warn(&pdev->dev, "alcor-fix: dma_verify_addr=0 solo vale con use_dma=2; se ignora y se verifica la direccion\n");
	else if (!dma_verify_addr)
		dev_warn(&pdev->dev, "alcor-fix: PRUEBA DMA: direccion sin verificar, DMA solo en la peticion armada (dma_arm=1)\n");

	/* make sure irqs are disabled */
	alcor_write32(priv, 0, AU6601_REG_INT_ENABLE);
	alcor_write32(priv, 0, AU6601_MS_INT_ENABLE);

	/* por si un 0xffffffff anterior dejo INTx desactivada */
	pci_intx(priv->pdev, 1);

	/*
	 * Upstream c688a972baa9 ("mmc: alcor: init cmd_mutex and timeout_work
	 * before requesting the IRQ"): the line is IRQF_SHARED, so the handler
	 * can run as soon as it is requested. alcor_irq_thread() takes
	 * cmd_mutex at once, and alcor_cd_irq() schedules cd_work, so both
	 * (and timeout_work) must be initialised first.
	 */
	mutex_init(&host->cmd_mutex);
	INIT_DELAYED_WORK(&host->timeout_work, alcor_timeout_timer);
	INIT_DELAYED_WORK(&host->cd_work, alcor_cd_work);

	ret = devm_request_threaded_irq(&pdev->dev, priv->irq,
			alcor_irq, alcor_irq_thread, IRQF_SHARED,
			DRV_NAME_ALCOR_PCI_SDMMC, host);
	if (ret)
		return ret;

	alcor_init_mmc(host);
	alcor_hw_init(host);

	dev_set_drvdata(&pdev->dev, host);

	ret = mmc_add_host(mmc);
	if (ret) {
		/*
		 * hw_init() unmasked the card-detect IRQ: quiesce the chip and
		 * flush the works before devm frees host (and the IRQ).
		 */
		alcor_hw_uninit(host);
		synchronize_irq(priv->irq);
		cancel_delayed_work_sync(&host->cd_work);
		cancel_delayed_work_sync(&host->timeout_work);
		cancel_work_sync(&host->bounce_work);
	}
	return ret;
}

static void alcor_pci_sdmmc_drv_remove(struct platform_device *pdev)
{
	struct alcor_sdmmc_host *host = dev_get_drvdata(&pdev->dev);
	struct mmc_host *mmc = mmc_from_priv(host);

	/* sin detecciones nuevas mientras se quita el host */
	cancel_delayed_work_sync(&host->cd_work);

	/*
	 * Primero se quita el host del nucleo MMC, con las IRQ todavia activas:
	 * mmc_remove_host() envia comandos (CMD7 de deseleccion...) y, si hay una
	 * inicializacion en curso, espera a que termine. Con las IRQ ya
	 * enmascaradas, cada comando esperaba 10 s al timeout_work (4 reintentos
	 * = ~41 s por rmmod con tarjeta; hasta ~267 s con una inicializacion en curso).
	 */
	mmc_remove_host(mmc);

	/* ahora si: apagar el hardware, esperar a que acabe cualquier IRQ y cancelar trabajos */
	alcor_hw_uninit(host);
	synchronize_irq(host->alcor_pci->irq);
	cancel_work_sync(&host->bounce_work);
	cancel_delayed_work_sync(&host->cd_work);
	if (cancel_delayed_work_sync(&host->timeout_work))
		alcor_request_complete(host, 0);
}

static int alcor_pci_sdmmc_suspend(struct device *dev)
{
	struct alcor_sdmmc_host *host = dev_get_drvdata(dev);

	cancel_delayed_work_sync(&host->cd_work);
	if (cancel_delayed_work_sync(&host->timeout_work))
		alcor_request_complete(host, 0);

	alcor_hw_uninit(host);

	return 0;
}

static int alcor_pci_sdmmc_resume(struct device *dev)
{
	struct alcor_sdmmc_host *host = dev_get_drvdata(dev);

	alcor_hw_init(host);

	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(alcor_mmc_pm_ops, alcor_pci_sdmmc_suspend,
				alcor_pci_sdmmc_resume);

static const struct platform_device_id alcor_pci_sdmmc_ids[] = {
	{
		.name = DRV_NAME_ALCOR_PCI_SDMMC,
	}, {
		/* sentinel */
	}
};
MODULE_DEVICE_TABLE(platform, alcor_pci_sdmmc_ids);

static struct platform_driver alcor_pci_sdmmc_driver = {
	.probe		= alcor_pci_sdmmc_drv_probe,
	.remove		= alcor_pci_sdmmc_drv_remove,
	.id_table	= alcor_pci_sdmmc_ids,
	.driver		= {
		.name	= DRV_NAME_ALCOR_PCI_SDMMC,
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
		.pm	= pm_sleep_ptr(&alcor_mmc_pm_ops),
	},
};
module_platform_driver(alcor_pci_sdmmc_driver);

MODULE_AUTHOR("Oleksij Rempel <linux@rempel-privat.de>");
MODULE_DESCRIPTION("PCI driver for Alcor Micro AU6601 Secure Digital Host Controller Interface");
MODULE_VERSION(ALCOR_FIX_VERSION);
MODULE_LICENSE("GPL");
