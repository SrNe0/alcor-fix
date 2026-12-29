// SPDX-License-Identifier: GPL-2.0+
/*
 * Copyright (C) 2018 Oleksij Rempel <linux@rempel-privat.de>
 *
 * Driver for Alcor Micro AU6601 and AU6621 controllers
 */

#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/mfd/core.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/ktime.h>

#include "alcor_pci.h"

static DEFINE_IDA(alcor_pci_idr);

static struct mfd_cell alcor_pci_cells[] = {
	[ALCOR_SD_CARD] = {
		.name = DRV_NAME_ALCOR_PCI_SDMMC,
	},
	[ALCOR_MS_CARD] = {
		.name = DRV_NAME_ALCOR_PCI_MS,
	},
};

static const struct alcor_dev_cfg alcor_cfg = {
	.dma = 0,
};

static const struct alcor_dev_cfg au6621_cfg = {
	.dma = 1,
};

static const struct alcor_dev_cfg au6625_cfg = {
	.dma = 0,
};

static const struct pci_device_id pci_ids[] = {
	{ PCI_DEVICE(PCI_ID_ALCOR_MICRO, PCI_ID_AU6601),
		.driver_data = (kernel_ulong_t)&alcor_cfg },
	{ PCI_DEVICE(PCI_ID_ALCOR_MICRO, PCI_ID_AU6621),
		.driver_data = (kernel_ulong_t)&au6621_cfg },
	{ PCI_DEVICE(PCI_ID_ALCOR_MICRO, PCI_ID_AU6625),
		.driver_data = (kernel_ulong_t)&au6625_cfg },
	{ }
};
MODULE_DEVICE_TABLE(pci, pci_ids);

/* ------------------------------------------------------------------ */
/* alcor-fix: parametros y trazas                                      */
/* ------------------------------------------------------------------ */

const char alcor_fix_abi[] = ALCOR_FIX_ABI;
EXPORT_SYMBOL_GPL(alcor_fix_abi);

static bool trace;
module_param(trace, bool, 0644);
MODULE_PARM_DESC(trace, "Leer BAR0/COMMAND en cada paso y tras cada escritura MMIO; se ve con dyndbg (def. 0)");

static int force_variant;
module_param(force_variant, int, 0444);
MODULE_PARM_DESC(force_variant, "0=auto por REV/CHIP, 1=variante A, 2=variante B (para pruebas)");

static void alcor_report_reset(struct alcor_pci_priv *priv, u32 bar0,
			       const char *where)
{
	struct alcor_dbg *d = priv->dbg;
	unsigned long flags;
	u64 now = ktime_get_ns();
	unsigned int i, n;

	raw_spin_lock_irqsave(&d->lock, flags);
	if (d->reset_seen) {
		raw_spin_unlock_irqrestore(&d->lock, flags);
		return;
	}
	d->reset_seen = true;
	dev_err(&priv->pdev->dev,
		"alcor-fix: *** REINICIO DEL CHIP detectado en '%s': BAR0 %08x -> %08x\n",
		where, d->bar0_init, bar0);
	n = min_t(unsigned int, d->head, 4);
	for (i = 0; i < n; i++) {
		struct alcor_wr_rec *r =
			&d->ring[(d->head - 1 - i) % ALCOR_TRACE_RING];

		dev_err(&priv->pdev->dev,
			"alcor-fix: ***   escritura -%u: reg 0x%03x w%u val 0x%x (hace %llu us)\n",
			i, r->addr, r->width, r->val,
			(now - r->ns) / 1000);
	}
	raw_spin_unlock_irqrestore(&d->lock, flags);
}

/*
 * Registro de accesos MMIO (alcor-fix, diagnostico UHS): anillo global pequeno,
 * sin printk durante la captura para no distorsionar los tiempos. Se escribe
 * una sola vez por entrada (indice atomico); el volcado se hace al final.
 */
#define ALCOR_MMIO_REC_MAX	512
struct alcor_mmio_ent {
	u64 ns;
	u32 val;
	u16 addr;
	u8 width;
	u8 rd;
};
static struct alcor_mmio_ent mmio_rec[ALCOR_MMIO_REC_MAX];
static atomic_t mmio_rec_n = ATOMIC_INIT(0);
static bool mmio_rec_on;

static inline void alcor_mmio_rec_add(unsigned int addr, u8 width, u8 rd, u32 val)
{
	int i;

	if (likely(!READ_ONCE(mmio_rec_on)))
		return;
	i = atomic_fetch_add(1, &mmio_rec_n);
	if (i < ALCOR_MMIO_REC_MAX)
		mmio_rec[i] = (struct alcor_mmio_ent) {
			.ns = ktime_get_ns(), .val = val, .addr = addr, .width = width, .rd = rd };
}

void alcor_mmio_rec_start(void)
{
	WRITE_ONCE(mmio_rec_on, false);
	atomic_set(&mmio_rec_n, 0);
	WRITE_ONCE(mmio_rec_on, true);
}
EXPORT_SYMBOL_GPL(alcor_mmio_rec_start);

void alcor_mmio_rec_dump(struct device *dev, const char *tag)
{
	int i, n;
	u64 t0, prev;

	if (!READ_ONCE(mmio_rec_on))
		return;
	WRITE_ONCE(mmio_rec_on, false);
	n = atomic_read(&mmio_rec_n);
	dev_info(dev, "alcor-fix: MMIO [%s]: %d accesos%s (t en us desde el primero, +delta)\n", tag, n,
		 n > ALCOR_MMIO_REC_MAX ? " (anillo lleno: solo los primeros)" : "");
	if (n > ALCOR_MMIO_REC_MAX)
		n = ALCOR_MMIO_REC_MAX;
	if (!n)
		return;
	t0 = prev = mmio_rec[0].ns;
	for (i = 0; i < n; i++) {
		const struct alcor_mmio_ent *e = &mmio_rec[i];

		dev_info(dev, "alcor-fix: MMIO t=%8llu +%-7llu %s%-2u 0x%03x %s 0x%0*x\n",
			 (e->ns - t0) / 1000, (e->ns - prev) / 1000, e->rd ? "R" : "W", e->width,
			 e->addr, e->rd ? "->" : "<-", e->width / 4, e->val);
		prev = e->ns;
	}
}
EXPORT_SYMBOL_GPL(alcor_mmio_rec_dump);

/* Comprobacion barata tras una escritura: solo BAR0. */
static void alcor_after_write(struct alcor_pci_priv *priv, unsigned int addr,
			      u8 width, u32 val)
{
	struct alcor_dbg *d = priv->dbg;
	unsigned long flags;
	u32 bar0;

	alcor_mmio_rec_add(addr, width, 0, val);

	/* sin trace nadie lee el anillo: no pagar spinlock + ktime en cada escritura */
	if (!d || !trace)
		return;

	raw_spin_lock_irqsave(&d->lock, flags);
	d->ring[d->head % ALCOR_TRACE_RING] = (struct alcor_wr_rec) {
		.addr = addr, .width = width, .val = val,
		.ns = ktime_get_ns(),
	};
	d->head++;
	raw_spin_unlock_irqrestore(&d->lock, flags);

	if (d->reset_seen)
		return;

	pci_read_config_dword(priv->pdev, PCI_BASE_ADDRESS_0, &bar0);
	if ((bar0 & PCI_BASE_ADDRESS_MEM_MASK) !=
	    (d->bar0_init & PCI_BASE_ADDRESS_MEM_MASK))
		alcor_report_reset(priv, bar0, "tras escritura MMIO");
}

void alcor_trace(struct alcor_pci_priv *priv, const char *fmt, ...)
{
	struct alcor_dbg *d = priv->dbg;
	struct va_format vaf;
	va_list args;
	u32 bar0 = ~0;
	u16 cmd = ~0;
	bool changed;

	if (!trace || !d)
		return;

	pci_read_config_dword(priv->pdev, PCI_BASE_ADDRESS_0, &bar0);
	pci_read_config_word(priv->pdev, PCI_COMMAND, &cmd);
	changed = (bar0 & PCI_BASE_ADDRESS_MEM_MASK) !=
		  (d->bar0_init & PCI_BASE_ADDRESS_MEM_MASK);

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	dev_dbg(&priv->pdev->dev, "alcor-fix: [%pV] BAR0=%08x COMMAND=%04x%s\n",
		 &vaf, bar0, cmd, changed ? " <<< BAR0 DISTINTO DEL INICIAL" : "");
	va_end(args);

	if (changed)
		alcor_report_reset(priv, bar0, "alcor_trace");
}
EXPORT_SYMBOL_GPL(alcor_trace);

/*
 * NOTAS.md 3.1 y 7.A.1: ASPM off BEFORE touching the card.
 *
 * The PCI core is asked first (once per probe; it warns on every refusal): when the OS owns
 * ASPM, pci_disable_link_state() turns L0s/L1 off on both ends AND records it, so the ASPM core
 * will not re-enable it later (policy change, restore of LnkCtl). Only if the core refuses
 * (FADT ACPI_FADT_NO_ASPM / no _OSC control / pcie_aspm=off: -EPERM or -EINVAL, the case on HP
 * Pavilion 15) or the bits are still set are LnkCtl[1:0] cleared by hand: device first, then the
 * upstream port, as the Windows driver does. pcie_capability_clear_word() on PCI_EXP_LNKCTL takes
 * pcie_cap_lock (6.5+), so it does not race the ASPM core or other LnkCtl writers.
 * Re-run at power on and resume: firmware may set ASPM again.
 */
void alcor_aspm_off(struct alcor_pci_priv *priv, const char *why)
{
	struct pci_dev *pdev = priv->pdev;
	struct pci_dev *rp = priv->parent_pdev;
	u16 d = 0xffff, r = 0;
	int ret = 1;	/* 1 = core not asked in this call */

	if (!priv->dbg->aspm_fallback_done) {
		priv->dbg->aspm_fallback_done = true;
		ret = pci_disable_link_state(pdev, PCIE_LINK_STATE_L0S | PCIE_LINK_STATE_L1);
	}

	pcie_capability_read_word(pdev, PCI_EXP_LNKCTL, &d);
	if (rp)
		pcie_capability_read_word(rp, PCI_EXP_LNKCTL, &r);
	dev_dbg(&pdev->dev, "alcor-fix: ASPM off (%s): pci_disable_link_state=%d, LnkCtl dev=%04x rp=%04x\n",
		why, ret, d, r);

	/* direct clear only where the core could not (or did not) */
	if (d & PCI_EXP_LNKCTL_ASPMC) {
		pcie_capability_clear_word(pdev, PCI_EXP_LNKCTL, PCI_EXP_LNKCTL_ASPMC);
		udelay(1);
	}
	if (rp && (r & PCI_EXP_LNKCTL_ASPMC)) {
		pcie_capability_clear_word(rp, PCI_EXP_LNKCTL, PCI_EXP_LNKCTL_ASPMC);
		udelay(1);
	}

	if ((d | r) & PCI_EXP_LNKCTL_ASPMC) {
		d = 0xffff;
		r = 0;
		pcie_capability_read_word(pdev, PCI_EXP_LNKCTL, &d);
		if (rp)
			pcie_capability_read_word(rp, PCI_EXP_LNKCTL, &r);
		dev_dbg(&pdev->dev, "alcor-fix: ASPM off (%s): cleared by hand, LnkCtl final dev=%04x rp=%04x\n",
			why, d, r);
	}
}
EXPORT_SYMBOL_GPL(alcor_aspm_off);

void alcor_write8(struct alcor_pci_priv *priv, u8 val, unsigned int addr)
{
	writeb(val, priv->iobase + addr);
	alcor_after_write(priv, addr, 8, val);
}
EXPORT_SYMBOL_GPL(alcor_write8);

void alcor_write16(struct alcor_pci_priv *priv, u16 val, unsigned int addr)
{
	writew(val, priv->iobase + addr);
	alcor_after_write(priv, addr, 16, val);
}
EXPORT_SYMBOL_GPL(alcor_write16);

void alcor_write32(struct alcor_pci_priv *priv, u32 val, unsigned int addr)
{
	writel(val, priv->iobase + addr);
	alcor_after_write(priv, addr, 32, val);
}
EXPORT_SYMBOL_GPL(alcor_write32);

void alcor_write32be(struct alcor_pci_priv *priv, u32 val, unsigned int addr)
{
	iowrite32be(val, priv->iobase + addr);
	alcor_after_write(priv, addr, 32, val);
}
EXPORT_SYMBOL_GPL(alcor_write32be);

u8 alcor_read8(struct alcor_pci_priv *priv, unsigned int addr)
{
	u8 v = readb(priv->iobase + addr);

	alcor_mmio_rec_add(addr, 8, 1, v);
	return v;
}
EXPORT_SYMBOL_GPL(alcor_read8);

u32 alcor_read32(struct alcor_pci_priv *priv, unsigned int addr)
{
	u32 v = readl(priv->iobase + addr);

	alcor_mmio_rec_add(addr, 32, 1, v);
	return v;
}
EXPORT_SYMBOL_GPL(alcor_read32);

u32 alcor_read32be(struct alcor_pci_priv *priv, unsigned int addr)
{
	u32 v = ioread32be(priv->iobase + addr);

	alcor_mmio_rec_add(addr, 32, 1, v);
	return v;
}
EXPORT_SYMBOL_GPL(alcor_read32be);

/*
 * NOTAS.md 1: identificacion por MMIO 0x7f. 0 -> REV, 1 -> CHIP (queda en 1).
 */
static int alcor_identify(struct alcor_pci_priv *priv)
{
	u8 r77, reb, rf3;

	alcor_write8(priv, 0x00, AU6601_FUNCTION);
	priv->rev = alcor_read8(priv, AU6601_FUNCTION);
	alcor_write8(priv, 0x01, AU6601_FUNCTION);
	priv->chip = alcor_read8(priv, AU6601_FUNCTION);

	r77 = alcor_read8(priv, AU6625_REG_CAP77);
	reb = alcor_read8(priv, AU6625_REG_CFG_EB);
	rf3 = alcor_read8(priv, AU6625_REG_BIOS_F3);

	if (priv->chip == AU6625_CHIP_ID)
		priv->variant = priv->rev == 0x28 ? ALCOR_VAR_A : ALCOR_VAR_B;
	else
		priv->variant = ALCOR_VAR_NONE;

	if (force_variant == 1)
		priv->variant = ALCOR_VAR_A;
	else if (force_variant == 2)
		priv->variant = ALCOR_VAR_B;

	dev_dbg(&priv->pdev->dev,
		"alcor-fix: 0x77=0x%02x 0xeb=0x%02x 0xf3=0x%02x\n", r77, reb, rf3);
	dev_info(&priv->pdev->dev,
		 "alcor-fix: CHIP=0x%02x REV=0x%02x variante %s%s\n",
		 priv->chip, priv->rev,
		 priv->variant == ALCOR_VAR_A ? "A" :
		 priv->variant == ALCOR_VAR_B ? "B" : "NINGUNA",
		 priv->variant == ALCOR_VAR_B && priv->rev != 0xa8 ? " (B2)" : "");
	alcor_trace(priv, "tras identificar chip");

	if (priv->chip == 0xff) {
		dev_err(&priv->pdev->dev,
			"alcor-fix: CHIP lee 0xff: dispositivo no responde por MMIO, aborto el probe\n");
		return -ENODEV;
	}
	return 0;
}

/*
 * Ajustes de arranque de la familia 6625 (NOTAS.md 2.3, 2.10, 7.A.4, 7.B.11-12).
 * Se llama en probe y en resume, ANTES de activar DETECT_EN.
 */
static void alcor_chip_init(struct alcor_pci_priv *priv)
{
	u8 v;

	if (priv->variant == ALCOR_VAR_NONE) {
		alcor_trace(priv, "chip_init: sin variante, nada que hacer");
		return;
	}

	/* PLL (2.3): SSC activado = 0x03; step = 0x2de4 */
	alcor_write8(priv, 0x03, AU6625_REG_PLL_SSC);
	alcor_trace(priv, "chip_init: tras 0x1a5=0x03");
	alcor_write16(priv, 0x2de4, AU6625_REG_PLL_STEP);
	alcor_trace(priv, "chip_init: tras 0x1a8=0x2de4");

	if (priv->variant == ALCOR_VAR_A) {
		/* 2.1 pull-down de detección de tarjeta/WriteProtectPullUp: 0x5a bit7=0, bit6=1; luego 0x52 |= 4 */
		v = alcor_read8(priv, AU6625_REG_PULL_CTRL);
		v &= ~AU6625_PULL_CD_PULLDOWN;
		v |= AU6625_PULL_WP_PULLUP;
		alcor_write8(priv, v, AU6625_REG_PULL_CTRL);
		alcor_trace(priv, "chip_init A: tras 0x5a=0x%02x", v);
		v = alcor_read8(priv, AU6625_REG_UNK52);
		alcor_write8(priv, v | 0x04, AU6625_REG_UNK52);
		alcor_trace(priv, "chip_init A: tras 0x52=0x%02x", v | 0x04);
	} else {
		/* 2.10: 0xf1 a partir de 0xeb; 0x52 = 0x04 (sin RTD3) */
		u8 eb = alcor_read8(priv, AU6625_REG_CFG_EB);

		v = BIT(0) | BIT(2);	/* PmeCapEn=1, RetrainEn=1, LedPolarity=0 */
		if (eb & BIT(3))
			v |= BIT(4);
		if (eb & BIT(6))
			v |= BIT(5);
		if (eb & BIT(5))
			v |= BIT(7);
		if (eb & BIT(4))
			v |= BIT(6);
		alcor_write8(priv, v, AU6625_REG_OPT_F1);
		alcor_trace(priv, "chip_init B: tras 0xf1=0x%02x (0xeb=0x%02x)", v, eb);
		alcor_write8(priv, 0x04, AU6625_REG_UNK52);
		alcor_trace(priv, "chip_init B: tras 0x52=0x04");
	}

	/* 2.10: INTERFACE_MODE_CTRL = 0x30 (Linux escribia 0) */
	alcor_write8(priv, 0x30, AU6601_INTERFACE_MODE_CTRL);
	alcor_trace(priv, "chip_init: tras 0x74=0x30");
}

static int alcor_pci_probe(struct pci_dev *pdev,
			   const struct pci_device_id *ent)
{
	struct alcor_dev_cfg *cfg;
	struct alcor_pci_priv *priv;
	int ret, i, bar = 0;

	cfg = (void *)ent->driver_data;

	ret = pcim_enable_device(pdev);
	if (ret)
		return ret;

	priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	ret = ida_alloc(&alcor_pci_idr, GFP_KERNEL);
	if (ret < 0)
		return ret;
	priv->id = ret;

	priv->dbg = devm_kzalloc(&pdev->dev, sizeof(*priv->dbg), GFP_KERNEL);
	if (!priv->dbg) {
		ida_free(&alcor_pci_idr, priv->id);
		return -ENOMEM;
	}
	raw_spin_lock_init(&priv->dbg->lock);

	/* Si el chip se reinicio, BAR0 vuelve a 0: restaurarlo antes de usar MMIO */
	{
		u32 bar = 0, bar_hi = 0;
		resource_size_t start = pci_resource_start(pdev, 0);
		u32 want = lower_32_bits(start) & PCI_BASE_ADDRESS_MEM_MASK;

		pci_read_config_dword(pdev, PCI_BASE_ADDRESS_0, &bar);
		if ((bar & PCI_BASE_ADDRESS_MEM_MASK) != want) {
			u32 flags = bar & ~PCI_BASE_ADDRESS_MEM_MASK;

			dev_warn(&pdev->dev,
				 "alcor-fix: BAR0 del hardware (%08x) != pci_resource_start (%pa): restauro\n",
				 bar, &start);
			if ((flags & PCI_BASE_ADDRESS_MEM_TYPE_MASK) ==
			    PCI_BASE_ADDRESS_MEM_TYPE_64)
				pci_write_config_dword(pdev, PCI_BASE_ADDRESS_1,
						       upper_32_bits(start));
			pci_write_config_dword(pdev, PCI_BASE_ADDRESS_0, want | flags);
			pci_read_config_dword(pdev, PCI_BASE_ADDRESS_0, &bar);
			pci_read_config_dword(pdev, PCI_BASE_ADDRESS_1, &bar_hi);
			dev_warn(&pdev->dev,
				 "alcor-fix: BAR0 tras restaurar: %08x (BAR1 %08x)\n",
				 bar, bar_hi);
		}
	}
	pci_read_config_dword(pdev, PCI_BASE_ADDRESS_0, &priv->dbg->bar0_init);

	priv->pdev = pdev;
	priv->parent_pdev = pdev->bus->self;
	priv->dev = &pdev->dev;
	priv->cfg = cfg;
	priv->irq = pdev->irq;

	dev_dbg(&pdev->dev, "alcor-fix: %s probe (modulos modificados)\n",
		ALCOR_FIX_VERSION);
	alcor_trace(priv, "probe: inicio (tras enable_device)");

	/* ASPM fuera antes del primer acceso MMIO (NOTAS.md 3.1) */
	alcor_aspm_off(priv, "probe");
	alcor_trace(priv, "probe: tras ASPM off");

	ret = pcim_request_all_regions(pdev, DRV_NAME_ALCOR_PCI);
	if (ret) {
		dev_err(&pdev->dev, "Cannot request region\n");
		ret = -EBUSY;
		goto error_free_ida;
	}

	if (!(pci_resource_flags(pdev, bar) & IORESOURCE_MEM)) {
		dev_err(&pdev->dev, "BAR %d is not iomem. Aborting.\n", bar);
		ret = -ENODEV;
		goto error_free_ida;
	}

	priv->iobase = pcim_iomap(pdev, bar, 0);
	if (!priv->iobase) {
		ret = -ENOMEM;
		goto error_free_ida;
	}

	alcor_trace(priv, "probe: tras iomap");

	/* make sure irqs are disabled */
	alcor_write32(priv, 0, AU6601_REG_INT_ENABLE);
	alcor_trace(priv, "probe: tras INT_ENABLE=0");
	alcor_write32(priv, 0, AU6601_MS_INT_ENABLE);
	alcor_trace(priv, "probe: tras MS_INT_ENABLE=0");

	ret = alcor_identify(priv);
	if (ret)
		goto error_free_ida;
	alcor_chip_init(priv);

	ret = dma_set_mask_and_coherent(priv->dev, AU6601_SDMA_MASK);
	if (ret) {
		dev_err(priv->dev, "Failed to set DMA mask\n");
		goto error_free_ida;
	}

	pci_set_master(pdev);
	pci_set_drvdata(pdev, priv);
	alcor_trace(priv, "probe: tras set_master");

	for (i = 0; i < ARRAY_SIZE(alcor_pci_cells); i++) {
		alcor_pci_cells[i].platform_data = priv;
		alcor_pci_cells[i].pdata_size = sizeof(*priv);
	}
	ret = mfd_add_devices(&pdev->dev, priv->id, alcor_pci_cells,
			ARRAY_SIZE(alcor_pci_cells), NULL, 0, NULL);
	if (ret < 0)
		goto error_clear_drvdata;

	alcor_trace(priv, "probe: fin (mfd_add_devices hecho)");
	return 0;

error_clear_drvdata:
	pci_clear_master(pdev);
	pci_set_drvdata(pdev, NULL);
error_free_ida:
	ida_free(&alcor_pci_idr, priv->id);
	return ret;
}

static void alcor_pci_remove(struct pci_dev *pdev)
{
	struct alcor_pci_priv *priv;

	priv = pci_get_drvdata(pdev);

	mfd_remove_devices(&pdev->dev);

	ida_free(&alcor_pci_idr, priv->id);

	pci_clear_master(pdev);
	pci_set_drvdata(pdev, NULL);
}

static int alcor_suspend(struct device *dev)
{
	return 0;
}

static int alcor_resume(struct device *dev)
{
	struct alcor_pci_priv *priv = dev_get_drvdata(dev);

	alcor_trace(priv, "resume: inicio");
	alcor_aspm_off(priv, "resume");
	alcor_chip_init(priv);

	return 0;
}

/* modern form (upstream 80195a4358d0): no #ifdef, the compiler drops the ops when !CONFIG_PM_SLEEP */
static DEFINE_SIMPLE_DEV_PM_OPS(alcor_pci_pm_ops, alcor_suspend, alcor_resume);

static struct pci_driver alcor_driver = {
	.name	=	DRV_NAME_ALCOR_PCI,
	.id_table =	pci_ids,
	.probe	=	alcor_pci_probe,
	.remove =	alcor_pci_remove,
	.driver	=	{
		.pm	= pm_sleep_ptr(&alcor_pci_pm_ops),
	},
};

module_pci_driver(alcor_driver);

MODULE_AUTHOR("Oleksij Rempel <linux@rempel-privat.de>");
MODULE_DESCRIPTION("PCI driver for Alcor Micro AU6601 Secure Digital Host Controller Interface");
MODULE_VERSION(ALCOR_FIX_VERSION);
MODULE_LICENSE("GPL");
