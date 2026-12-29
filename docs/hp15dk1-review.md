# Code review and fixes for an HP Pavilion Gaming 15-dk1xxx (branch `hp15dk1-fixes`)

**Machine:** HP Pavilion Gaming 15-dk1xxx, board 8742, BIOS T.01; LMDE 7 (Debian 13), kernel 6.12.122.
- **Reader:** AU6625 `1aea:6625` at `08:00.0`, behind root port `00:1d.6`; CHIP 0x25, REV 0xb8 (variant B2).
- **IOMMU:** translating (DMA-FQ).

**Baseline:** alcor-fix 0.7 (`037991c`). On this machine it works with the default settings (SDR104, `dma_mode=2`): a 512 MiB file was written at 51.9 MB/s and read at 87.5 MB/s, and its sha256 matched. Upstream report: SrNe0/alcor-fix#1.

## 1. Documentation available for the AU6625

There is **no public datasheet or register manual**: the vendor gives it only under NDA. What exists:

| Source | What it gives |
|---|---|
| Alcorlink product page (`alcorlink.com/webls-en-us/CARD-READER-AU6625.html`) | Feature list: PCIe 1.1, ASPM, L1 PM substates, LTR, OBFF, SD 3.0 SDR104/DDR50, MMC 4.4, MS, hardware DMA |
| `NOTAS.md` (this repo) | The author's analysis of the Windows driver AmPeStorU.sys 1.17.2.2300: chip ID, PLL, clock tables, init sequence, CMD11, tuning, DMA modes, ASPM. The most complete register description there is |
| `include/linux/alcor_pci.h`, `drivers/mmc/host/alcor.c`, `drivers/misc/cardreader/alcor_pci.c` | Register names from the original reverse engineering (O. Rempel, 2018; AU6625 ID added in 444972b2b268, 2019) |
| linux-mmc history | `8efc52743ecb` (2023) moved ASPM to the PCI core, which broke the AU6625 on firmware that keeps ASPM control (FADT). `c688a972baa9` (2026-12-07) fixes the IRQ-before-init order (ported here) |
| SD Physical Layer Simplified Specification (sdcard.org) | CMD11 voltage switch, CMD19 tuning, timing modes: the protocol the driver follows |
| PCIe Base Specification, Link Control register | ASPM bits LnkCtl[1:0], which `alcor_aspm_off()` clears on the reader and on its root port |

## 2. Review findings

**Fixed on this branch** (one commit each, every one built against 6.12.122 with `W=1`, no warnings):

| # | Finding | Effect | Commit |
|---|---|---|---|
| 1 | `cmd_mutex`, `timeout_work` and `cd_work` were initialised **after** `devm_request_threaded_irq()` on a shared line. The IRQ thread takes the mutex at once, and the card-detect IRQ schedules `cd_work`. Upstream fixed the mutex half in c688a972baa9 | Zeroed mutex or uninitialised delayed_work if an IRQ arrives during probe | `404db02` |
| 1b | `mmc_add_host()` failure left the card-detect IRQ unmasked and the works pending before devm freed `host` | Use-after-free on a failed probe | `404db02` |
| 2 | `alcor_bounce_work()` read `host->mrq` and completed the request **without `cmd_mutex`**. If the card was removed or a timeout hit first, the copy could go into the **next** request's pages | Data in the wrong request (only without a translating IOMMU) | `8e2fc36`, `43a5d33` |
| 3 | The bounce buffer is mapped `DMA_BIDIRECTIONAL`, but three syncs used `DMA_TO_DEVICE` / `DMA_FROM_DEVICE`. The DMA API requires the direction to match | DMA-API-debug warnings; undefined on non-coherent platforms | `8e2fc36` |
| 4 | A `timeout_work` run blocked on `cmd_mutex` while the request completed could then time out the **next** request (`cancel_delayed_work()` cannot stop a running work). Upstream has the same pattern | Spurious "Timeout waiting for hardware interrupt." and -ETIMEDOUT on a healthy request | `d08de60` |
| 5 | The test scripts hardcoded the test laptop (02:00.0, 00:1b.0, BAR0 b4400004) | Wrong device or abort on any other machine | `f9b7a2e` |

**Not changed** (judgement or upstream scope):
- **Lock-free hardirq fast path:** `alcor_irq()` touches `host->cmd`, `data`, `dma_*` without `cmd_mutex` while process paths (timeout, `cd_work`) can hold it. This design is inherited from upstream and needs a redesign, not a patch.
- **Writable settings read at several points:** runtime-writable parameters (`dma_seg_max_pages`, `dma_mode2_writes`, ...) are read with `READ_ONCE` once per request. Root only; a change mid-session takes effect at the next request.
- **Global settings:** module parameters are global, and probe writes the resolved values into them. A second reader in one machine would inherit them. Harmless with one reader.
- **`pci_intx()` deprecated:** the author already lists it in `UPSTREAM.md` A.4.
- **Style:** `checkpatch --strict` reports style only (long lines, `} else`, Spanish words flagged as misspellings). It was left alone to keep the diff mergeable.
- **MSI:** Windows uses MSI (NOTAS 3.3); Linux uses legacy INTx, which here is IRQ 18 and not shared. Not needed.

## 3. Tuning options (new, off by default)

| Parameter | Default | Meaning |
|---|---|---|
| `tune_passes` | 1 | CMD19 tests that must pass in a row for a phase to count (1..4) |
| `tune_wrap` | 0 | Treat the 16 phases as a circle when choosing the window |

This card's scan was `0xfe67 [XXX--XX--XXXXXXX]`:
- linear selection picks phase 12 (window 9-15, 3 phases from the edge);
- `tune_wrap=1` sees 9..2 (10 phases) and picks 13.

Whether the phases really wrap is an **assumption**: Windows does not wrap. Both settings are runtime-writable, and tuning runs at every card insertion, so they can be tried **without reloading the module**:

```
echo 1 | sudo tee /sys/module/alcor/parameters/tune_wrap
echo 2 | sudo tee /sys/module/alcor/parameters/tune_passes
# eject + re-insert the card, then:
journalctl -k -b | grep 'tuning CMD19' | tail -1
```

Keep them only if the result is stable: the same window on several insertions, no `UHS desactivado` / `-EILSEQ` lines, and the same speed. To make them permanent, put `options alcor tune_wrap=1 tune_passes=2` in `/etc/modprobe.d/alcor-fix.conf`, then run `sudo update-initramfs -u`.

## 4. hp15dk1 settings: keep, avoid, verify

**Keep:**
- the automatic defaults (`use_dma=1 uhs=104 dma_mode=2`): they are the measured best, and the reads (87.5 MB/s) are close to the SDR104 limit;
- the IOMMU in translation mode. `iommu=pt` or `intel_iommu=off` would switch the driver to the bounce buffer (copying) or to PIO.

**Never set on this machine:** `dma_sin_iommu=1`, `force_variant`, `uhs_win`, or the `dma_arm*` diagnostics.

**Card removal:** eject (unmount) before pulling the card. Hot-unplug while mounted and suspend/resume are **untested** here.

**`pcie_aspm=off` on the command line:** it no longer matters for the reader, because the driver clears ASPM itself. Leave it as it is.

**After a kernel update:** check `cat /sys/module/alcor/version`. DKMS `AUTOINSTALL=yes` rebuilds the module; if the build fails, the stock module (broken here) comes back.

## 5. Install 0.7.1 over 0.7 (Debian/LMDE), and roll back

```
sudo dkms remove alcor-au6625/0.7 --all
sudo dkms add ~/Projects/alcor-fix/dkms/alcor-au6625-0.7.1
sudo dkms build alcor-au6625/0.7.1 && sudo dkms install alcor-au6625/0.7.1
sudo update-initramfs -u            # the stock modules are in Debian's initramfs
# unmount in the SAME command line: the desktop auto-mounts the card as soon as it is detected
udisksctl unmount -b /dev/mmcblk0p1; sudo rmmod alcor alcor_pci && sudo modprobe alcor
cat /sys/module/alcor/version       # alcor-fix-0.7.1
```

**Roll back to 0.7:** `sudo dkms remove alcor-au6625/0.7.1 --all`, then `sudo dkms add`, `build` and `install` the 0.7 folder the same way, then `sudo update-initramfs -u` and reload.

**Acceptance test after installing:**
1. Insert the card: the log shows `SDR104` and one `tuning` line.
2. Write a 512 MiB file with `dd oflag=direct conv=fsync`, read it with `iflag=direct`, and compare the sha256.
3. Eject and re-insert three times.
4. `journalctl -k -b | grep -E 'alcor|mmc0'` has no `Timeout`, `anomalia`, `DMAR` or `AER` lines.

## 6. Validation against current kernel practice (0.7.2)

**Baseline:** mainline 7.4 (2026-12-20). The target is 6.12 LTS (hp15dk1 runs 6.12.122; 6.12.123 is out). The behaviour below was checked in the 6.12.122 and 7.4 sources, not assumed.

| Rule | Result | Notes |
|---|---|---|
| No sleeping in atomic context | **OK** | The hardirq fast path (`alcor_irq` → `alcor_cmd_irq_done` / `alcor_data_irq_done` → `alcor_trigger_data_transfer`) only does MMIO, `sg_miter` with `SG_MITER_ATOMIC`, `mod_delayed_work` and `udelay(1)`. Every `msleep`, the clock code and request completion run from the IRQ thread or process context |
| `pci_intx()` from hardirq | **OK** | In 6.12.122 and 7.4 it is a plain config write: no devres, no allocation |
| ASPM handling | **Fixed** (`efc694a`) | `pci_disable_link_state()` returns `-EPERM` / `-EINVAL` when the OS lacks ASPM control (FADT / `pcie_aspm=off`). The core then asks first; the manual LnkCtl clear runs only if it refuses. LnkCtl writes are locked (`pcie_cap_lock`) |
| PM ops | **Fixed** (`efc694a`) | `DEFINE_SIMPLE_DEV_PM_OPS` + `pm_sleep_ptr()` in both modules |
| Bounded user input (sysfs parameters) | **Fixed** (`3a6624b`) | The delay parameters are clamped. The others were already clamped, `0444`, or diagnostics. All are root-only |
| DMA API | **OK** (after `8e2fc36`) | 32-bit mask set, every `dma_map_sg` result checked, each segment checked for 4 KiB alignment and for not crossing 4 GiB, IOVA truncation safe under the mask, syncs match the mapping direction. Without a translating IOMMU: bounce buffer or PIO, never direct DMA (unless the explicit `dma_sin_iommu=1`) |
| Integer overflow | **OK** | Lengths are `blocks * blksz` ≤ `max_blk_count` × 512 (4 MiB); page counts fit the 16-bit counter (≤ 4096) |
| Init order / teardown | **OK** (after `404db02`) | Locks and works are set up before the IRQ; remove: host first, then hardware, `synchronize_irq`, then the works |
| Managed resources | **Mostly** | `pcim_*`, `devm_kzalloc`, `devm_mmc_alloc_host`, `devm_request_threaded_irq`. `mfd_add_devices()` stays unmanaged **on purpose**: with `devm_mfd_add_devices()` the children would be removed after `alcor_pci_remove()` has cleared bus mastering, so `mmc_remove_host()` would run with DMA off |
| `dev_err_probe()` | Not used | Cosmetic here: no deferrable resources (clocks, regulators, GPIOs) |
| Export namespaces | Not used | 12 `EXPORT_SYMBOL_GPL` between the two modules. Docs recommend `EXPORT_SYMBOL_NS_GPL`, but the macro changed from a bare identifier (≤ 6.12) to a string literal (6.13+), so an out-of-tree module built for both needs `#if` glue. Worth doing when upstreaming, not for DKMS |
| Static `mfd_cell` written in probe | Inherited | `alcor_pci_cells[].platform_data = priv` patches a static array (upstream does the same). Harmless with one reader |
| Lockless hardirq fast path | Inherited | See section 2 |
| `mdelay(20)` / `mdelay(100)` | Inherited | Only in the AU6601/AU6621 power-on path (not used on the AU6625). Upstream original, timing-sensitive per its comment |
| Style (checkpatch `--strict`) | Style only | Long lines (the limit has been 100 columns since 2020), `} else`, Spanish words flagged as misspellings |
| Static analysis | **Clean** | See the table below |

### Install 0.7.2 over 0.7.1

Same steps as section 5, with `0.7.1` → `0.7.2`. **Eject the card before `rmmod`**: at 22:40:15 a reload with the card mounted left the FAT volume dirty (`Volume was not properly unmounted`).

### Result on hp15dk1 (2026-12-29 23:01)

0.7.2 is installed via DKMS, and the initramfs was rebuilt.
- **Load:** `alcor-fix-0.7.2` from `updates/dkms`; CHIP 0x25 REV 0xb8; IOMMU translating; `dma_mode=2`.
- **Card:** SDR104. Tuning gave 0xfe67 and 0xfe63: the window 9-15 and phase 12 were stable, and edge phase 2 flickers.
- **Speed and data:** 512 MiB written at 51.5 MB/s and read at 87.5 MB/s with direct I/O; `cmp` identical.
- **Errors:** 0 `Timeout`, `anomalia`, `DMAR` or `AER` lines.

The only problem was a reload done while the card was mounted, because the desktop had auto-mounted it again after `fsck`. That left the FAT dirty flag set; `fsck.fat -a` clears it.

### Static analysis loop (2026-12-29, sources = `dkms/alcor-au6625-0.7.2`)

Each tool was first proven able to see a planted bug in a small test module, so "0 findings" is not a tool that ran without checking anything.

| Step | Command (out-of-tree form) | Tool version | Control | Result |
|---|---|---|---|---|
| 1 | `make -C $K M=$M W=1 C=1 CHECK=sparse modules` | sparse 0.6.4 (Debian) | `__iomem` cast flagged | **0 warnings** |
| 2 | `make -C $K M=$M C=2 CHECK="smatch -p=kernel" modules` | smatch v0.5.0-9187-g5189e3fb (built from source) | lock held on one return path flagged | **0 warnings** |
| 3 | `spatch -D report --no-show-diff --very-quiet --no-includes --include-headers --cocci-file R --dir src/`, for every rule `R` in `scripts/coccinelle` of Linux 7.4 (`87b6975`), i.e. what `make coccicheck MODE=report` runs | Coccinelle 1.3 | `ifnullfree` flagged `if (p) kfree(p)` | **77 rules, 0 findings**. `stream_open` prints notes about its own rule file only. 2 rules (`kmalloc_objs`, `devm_kmalloc_objs`) have no report mode and convert to the 7.x `kmalloc_obj()` API, which 6.12 lacks |

Here `K=/usr/lib/modules/$(uname -r)/build` and `M` = a copy of `src/`.

**Limits:**
- smatch ran without its cross-function database (that needs a full kernel source build), so its interprocedural checks did not run. In the control it did not flag an unchecked `kmalloc()` or an uninitialised variable.
- Coccinelle ran with `--no-includes`, as coccicheck does by default.
