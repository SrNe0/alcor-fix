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
# eject the card first, then:
sudo rmmod alcor alcor_pci && sudo modprobe alcor
cat /sys/module/alcor/version       # alcor-fix-0.7.1
```

**Roll back to 0.7:** `sudo dkms remove alcor-au6625/0.7.1 --all`, then `sudo dkms add`, `build` and `install` the 0.7 folder the same way, then `sudo update-initramfs -u` and reload.

**Acceptance test after installing:**
1. Insert the card: the log shows `SDR104` and one `tuning` line.
2. Write a 512 MiB file with `dd oflag=direct conv=fsync`, read it with `iflag=direct`, and compare the sha256.
3. Eject and re-insert three times.
4. `journalctl -k -b | grep -E 'alcor|mmc0'` has no `Timeout`, `anomalia`, `DMAR` or `AER` lines.
