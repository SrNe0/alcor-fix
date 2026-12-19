# AU6625 (1aea:6625): análisis del driver de Windows AmPeStorU.sys 1.17.2.2300

Fase 1: solo análisis. Este documento describe **comportamiento y registros**. No incluye
código descompilado. Lo que no quedó claro está marcado como **[NO CLARO]** y las
hipótesis como **[HIPÓTESIS]**.

## 0. Material y método

| Qué | Dónde |
|---|---|
| Proyecto Ghidra (12.2, analyzeHeadless) | `análisis local, no incluido` |
| Script de exportación | `análisis local, no incluido` |
| Código descompilado (338 funciones) | `análisis local, no incluido`, índice en `análisis local, no incluido` |
| Cadenas con sus referencias | `análisis local, no incluido` |
| Fuentes Linux v7.3.9 (kernel.org stable) | `linux-7.3.9/alcor.c`, `alcor_pci.c`, `alcor_pci.h` y `linux-7.3.9/core/` (núcleo MMC, solo para consultarlo) |

Las rutas internas del binario (`rutas internas de depuración del binario (no se reproducen)`)
sirven para saber de qué módulo es cada función. Comprobé con `objdump` el cálculo de 0x1a5 (§2.3).

Convenciones:
- «MMIO 0xNN» es un desplazamiento desde BAR0 (4 KiB). Nombre Linux = `alcor_pci.h` v7.3.9.
- «cfg 0xNN» es el espacio de configuración PCI.
- «Dispositivo» = 02:00.0 (lector). «Root port» = 00:1b.0.
- Las escrituras MMIO del driver de Windows van todas seguidas de una barrera (`lock or [rsp]`).

---

## 1. Identificación del chip: no se usa el device ID PCI

**No hay ninguna comparación con 0x6625 ni con 0x6627 en el binario.** Busqué las constantes
en hexadecimal y en decimal, y revisé todas las lecturas de configuración. En AddDevice se
lee el Hardware ID y se buscan "6601" y "6621", pero se descarta el resultado (código muerto).
La diferencia entre 6625 y 6627 la pone solo el INF: ambos usan la sección `sección de configuración común`
y las dos secciones (sección de configuración del 6625 y sección de configuración del 6627) son idénticas.

El chip se identifica **por MMIO 0x7f** (Linux: `AU6601_FUNCTION`, «read EEPROM?») en
START_DEVICE, justo después de mapear BAR0:

1. Escribe 0x00 en MMIO 0x7f y lee 0x7f → **byte de variante o revisión** (lo llamo `REV`).
2. Escribe 0x01 en MMIO 0x7f y lee 0x7f → **byte de familia** (lo llamo `CHIP`). El registro se queda en 0x01.

Valores de `CHIP` que reconoce:

| CHIP | Familia (deducida) | Efecto |
|---|---|---|
| 0x0a | AU6601 | Fuerza `control de señales`=0 |
| 0x21 | AU6621 | Marca «6621» (registro de DMA MMIO 0x05 = 1 en algunos casos) |
| **0x25** | **AU6625/6627** | Activa la familia nueva (ver abajo) |
| otro | — | Si `comprobar el ID de dispositivo`=1 (por defecto), START_DEVICE **falla** |

Si `CHIP` = 0x25:
- Marca «familia 6625», usada para el PLL externo, el retardo de reloj de MMC y el LTR.
- Si `REV` = 0x28 → **variante A**.
- Si `REV` ≠ 0x28 → **variante B**. Además, si `REV` ≠ 0xA8 → **variante B2**.
  - Solo en la variante B: guarda una copia de **MMIO 0xeb** (bits de configuración del chip, ver §2.10).
- Activa ADMA (DMA con lista de descriptores) y el «modo de contador de páginas» de DMA (como el 6621), salvo que el registro lo desactive.
- **[NO CLARO]** No sé qué variante corresponde a 6625 y cuál a 6627. Los nombres
  `retardo de reloj inicial (SD, 6625, variante A)` (variante A) y `la clave análoga de la variante B` (variante B) hacen pensar en dos
  revisiones del 6625 (¿«St» y «Mp», quizá muestra y producción en serie?). **Hay que leer `REV` en el
  hardware real**: en la fase 2 conviene que el driver Linux registre en el log `REV` y `CHIP`.

Diferencias entre las variantes A y B que aparecen en este análisis:

| Aspecto | Variante A (REV=0x28) | Variante B (REV≠0x28) |
|---|---|---|
| Pull de CD/WP (MMIO 0x5a) | sí | no |
| MMIO 0xf1 (opciones del chip) | no | sí |
| MMIO 0x52 | `|= 0x04` | `= 0x04` o `0x14` (según RTD3) |
| CLK_DELAY inicial de SD | `retardo de reloj inicial (SD, 6625, variante A)` (0x10) | `retardo de reloj inicial (SD, 6625, variante B)` (0x00) |
| Polaridad de WP en MMIO 0x74 bit0 | **invertida** (WP activo = bit a 0) | normal (WP activo = bit a 1) |
| L1SS Control1 del propio dispositivo | cfg 0x110 | cfg 0x118 (y toca también el L1SS del root port) |
| MMIO 0x53 (LTR) | 0x10 | 0x01 |
| RTD3 «wait-wake» | forzado a 0 | según el registro |

---

## 2. Tabla de los ajustes de sección de configuración del 6625

«Por defecto» es el valor que usa el driver si la clave no existe. Todas las claves `claves de configuración generales`
se leen en **AddDevice** (lectura de la configuración del dispositivo en `ext.c`). Las
`claves de configuración de SD` y `claves de configuración de Memory Stick` se leen al crear el contexto de SD y de MS (también en AddDevice).

### 2.1 Tabla resumen

| Clave | INF | Por defecto | Registro destino | Máscara / formato | Cuándo |
|---|---|---|---|---|---|
| RTD3 habilitado | 1 | 0 | (lógica de software: D3 en reposo) | — | AddDevice; se reevalúa en START y RESUME |
| comprobar el ajuste RTD3 externo | 1 | 0 | (decide si se respeta RTD3 habilitado o se usa MMIO 0xeb bit7) | — | START, RESUME |
| pad drive 0 de SD, banda Sdr25 | 0x01 | 0x00 | MMIO **0x7b** (`AU6601_PAD_DRIVE0`) | byte completo | En **cada cambio de reloj de SD** ≤ 50 MHz (incluido el de 400 kHz de la inicialización) |
| pad drive 1 de SD, banda Sdr25 | (no) | 0x00 | MMIO **0x7c** (`PAD_DRIVE1`) | byte | ídem |
| pad drive 2 de SD, banda Sdr25 | (no) | 0x00 | MMIO **0x7d** (`PAD_DRIVE2`) | byte | ídem |
| pad drive 0 de SD, banda Sdr50 | 0x22 | 0x41 | MMIO 0x7b | byte | Cambio de reloj de SD a 50–100 MHz |
| pad drive 1 de SD, banda Sdr50 | 0x02 | 0x44 | MMIO 0x7c | byte | ídem |
| pad drive 2 de SD, banda Sdr50 | (no) | 0x00 | MMIO 0x7d | byte | ídem |
| pad drive 0 de SD, banda Sdr100 | 0x43 | 0x44 | MMIO 0x7b | byte | Cambio de reloj > 100 MHz **y** antes de CMD11 (cambio a 1,8 V) |
| pad drive 1 de SD, banda Sdr100 | 0x04 | 0x44 | MMIO 0x7c | byte | ídem |
| pad drive 2 de SD, banda Sdr100 | (no) | 0x00 | MMIO 0x7d | byte | ídem |
| pad drive 0 de Memory Stick | 0x11 | 0x44 | MMIO 0x7b | byte | Cada cambio de reloj de Memory Stick |
| pad drive 1 de Memory Stick | 0x01 | 0x44 | MMIO 0x7c | byte | ídem |
| (pad drive 2 de Memory Stick) | (no) | 0x00 | MMIO 0x7d | byte | ídem |
| SSC del PLL habilitado | 1 | 1 | MMIO **0x1a5** | byte: **0x03** si está activado, **0x06** si no | START y RESUME, solo familia 6625 |
| paso del contador del PLL | 0x2de4 | 0x7de4 | MMIO **0x1a8** | 16 bits | START y RESUME, solo familia 6625 |
| contador inicial del PLL (perfil 416) | 0x6e98 | 0x1fbe | MMIO **0x1a6** | 16 bits | Cada cambio de reloj ≥ 208 MHz (familia 6625) |
| selección SDM del PLL (perfil 416) | 0x40 | 0x50 | MMIO **0x1aa** | byte | ídem |
| (contador inicial del PLL (perfil 400)) | (no) | 0x5e35 | MMIO 0x1a6 | 16 bits | **Cada cambio de reloj < 208 MHz** (familia 6625), también en la inicialización |
| (selección SDM del PLL (perfil 400)) | (no) | 0x40 | MMIO 0x1aa | byte | ídem |
| modo de temporización de 200 MHz | 1 | 0 | MMIO **0x86** (`AU6601_CLK_DELAY`) bits 7:6 | `0xC0` = «flanco positivo» de CMD y datos | Tras elegir el modo de bus, si la frecuencia final es > 130 MHz (SDR104) |
| retardo de reloj inicial | 0x10 | 0x30 | MMIO 0x86 | byte | Encendido o inicialización de la tarjeta. **En la familia 6625 lo sobrescribe enseguida el valor St/Mp** (ver §2.6) |
| pull-down de detección de tarjeta | 0 | 0 | MMIO **0x5a bit 7** | 1 = pull-down activado; INF → **bit a 0** | START y RESUME, **solo variante A** |
| pull-up de protección contra escritura | 1 | 0 | MMIO **0x5a bit 6** | 1 = pull-up activado; INF → **bit a 1** | ídem. A continuación, **MMIO 0x52 \|= 0x04** |
| desactivar MMC | 1 | 0 | (software) | — | Inicialización de la tarjeta: si falla la secuencia SD, **no se intenta MMC** |
| forzar la máscara AER del host (habilitación) | 1 | 0 | (decide si se escribe la máscara AER) | — | START y RESUME |
| valor forzado de la máscara AER del host | 0x1101 | 0 | **cfg del root port: AER + 0x14** (Correctable Error Mask) | escritura de **16 bits** del valor tal cual | START y cada RESUME |

### 2.2 Bandas de reloj y pad drive (función «poner reloj de SD»)

La función recibe la frecuencia en kHz:
- ≤ 50 000 kHz → escribe Sdr25 en 0x7b, 0x7c y 0x7d.
- 50 001–100 000 kHz → escribe Sdr50.
- > 100 000 kHz → escribe Sdr100.
- Después programa el reloj (§2.4) con el valor en MHz. Si la frecuencia es «1 kHz» lo trata como 1 MHz.

Resultado con el INF (la frecuencia de inicialización cae en la banda Sdr25):

| Banda | 0x7b | 0x7c | 0x7d |
|---|---|---|---|
| ≤ 50 MHz (incluye la identificación) | **0x01** | **0x00** | 0x00 |
| 50–100 MHz | 0x22 | 0x02 | 0x00 |
| > 100 MHz | 0x43 | 0x04 | 0x00 |

**Linux**: escribe 0x44/0x44/0x00 una sola vez en `alcor_hw_init` y no vuelve a tocarlos.
En la identificación Windows usa **0x01/0x00/0x00**, una diferencia grande.
**[NO CLARO]** No sé qué significa cada nibble. El patrón (0x44, 0x22, 0x43, 0x11, 0x01)
sugiere dos campos de 4 bits, quizá CMD y DAT, o subida y bajada.

### 2.3 PLL (solo si `CHIP` = 0x25)

- **0x1a5** = 0x03 si SSC está activado, 0x06 si no. Lo comprobé en el ensamblador
  (`neg`/`sbb`/`and 0xfd`/`add 6`). Con el INF el valor es **0x03**.
- **0x1a8** (16 bits) = `paso del contador del PLL` → **0x2de4**.
- Al programar cada frecuencia:
  - < 208 MHz → 0x1a6 = 0x5e35 y 0x1aa = 0x40 (perfil del PLL «400»).
  - ≥ 208 MHz → 0x1a6 = **0x6e98** y 0x1aa = **0x40** (perfil «416»).
  - Recuerda el último perfil, pero **lo reescribe en cada cambio de reloj**.
- Orden: 0x1a5 y 0x1a8 se escriben una vez en START (y en RESUME), antes que las demás inicializaciones. 0x1a6 y 0x1aa se escriben inmediatamente **antes** de escribir CLK_SELECT.
- **Linux no escribe ninguno de estos registros (0x1a5–0x1aa).**

### 2.4 Codificación del reloj (MMIO 0x72, 16 bits = `AU6601_CLK_SELECT` + `AU6601_CLK_DIVIDER`)

Windows **no calcula** el divisor: usa una tabla por rangos de MHz.
- Byte bajo = fuente | (opcional) 0x02 | 0x01 (enable).
- Byte alto = divisor − 1.
- También escribe **MMIO 0x88** (registro sin nombre en Linux).

| MHz pedido | Fuente (byte bajo sin enable) | Divisor | MMIO 0x88 |
|---|---|---|---|
| < 2 (identificación) | 0x00 | **200** | 0 |
| 2–4 | 0x00 | 16 | 0 |
| 5–9 | 0x10 | 10 | 0 |
| 10–19 | 0x10 | 5 | 0 |
| 20–24 | 0x20 | 7 | 0 |
| 25–39 | 0x10 | 2 | 0 |
| 40–49 | 0x30 | 10 | 0 |
| 50–59 | 0x10 | 1 | 0 |
| 60–79 | 0x30 | 7 | 0 |
| 80–99 | 0x30 | 5 | 0 |
| 100–129 | 0x30 | 4 | 0 |
| 130–193 | 0x30 | 3 | 0 |
| 194–207 | 0x30 | 2 | **1** |
| ≥ 208 | **0xB0** (0x80 OVER_CLK + 0x30) | 2 | **1** |

- Con MHz ≥ 60, chip de tipo 6621/6625 y `modo x2 del reloj`=1 (por defecto) añade **0x02** (`AU6601_CLK_X2_MODE`).
- Con frecuencia 0 escribe solo **MMIO 0x83** = 0 (no toca 0x72).
- Valor de identificación en Windows: **0x72 = 0xC701** (fuente 0x00, divisor 200).
- **[HIPÓTESIS]** En la familia 6625, la fuente 0x30 es el PLL externo a 400 MHz (o 416 con el perfil 416), no 384 MHz como dice Linux: 400/10 = 40, /4 = 100, /2 = 200 y 416/2 = 208 coinciden con los límites de la tabla. La fuente 0x10 parece de 48–50 MHz.
- **[NO CLARO]** La frecuencia de la fuente 0x00 (Linux supone 31,25 MHz, que con divisor 200 da 156 kHz).
- Linux pide 400 kHz y su tabla elige 48 MHz / 120 (0x72 = 0x7711): **otra codificación distinta**.

### 2.5 Retardo de reloj (MMIO 0x86, `AU6601_CLK_DELAY`) según la frecuencia final

Después de negociar el modo (HS/UHS) y antes de poner el reloj definitivo:
- f > 130 MHz: bits 7:6 = 11 si `modo de temporización de 200 MHz`≠0 (INF = 1); si no, bits 7:6 = 00.
- f ≤ 25 MHz: bits 7:6 = 00.
- 25 MHz < f ≤ 130 MHz: bits 7:6 = 11.
- Al pasar a High Speed (CMD6) también activa 0xC0 si el modo lo pide (`ajustes de alta velocidad a 50/100/200 MHz`, por defecto 1).
- Para MMC de más de 26 MHz también activa 0xC0.

Linux: LEGACY → bits a 0; cualquier otro modo → bits a 1. Funcionalmente parecido, salvo SDR104, que Linux también pone en 0xC0.

### 2.6 Secuencia de inicialización de la tarjeta SD (inserción o arranque con tarjeta)

1. **Apagado previo**: MMIO 0x7a (OUTPUT_ENABLE) &= ~0x01 → MMIO 0x70 (POWER_CONTROL) &= ~0x01 → MMIO 0x85 (OPT) = 0 → espera `retardo de apagado de SD` = **10 ms**.
2. MMIO 0x75 (ACTIVE_CTRL) = 0x01.
3. MMIO 0x85 (OPT) = 0x00 (3,3 V).
4. MMIO 0x86 = `retardo de reloj inicial` (0x10). A continuación:
   - Variante A: MMIO 0x86 = `retardo de reloj inicial (SD, 6625, variante A)` (**0x10**).
   - Variante B: MMIO 0x86 = `retardo de reloj inicial (SD, 6625, variante B)` (**0x00**).
5. MMIO 0x82 (BUS_CTRL) = 0x00 (1 bit).
6. MMIO 0x86 &= 0x3F (quita los bits de flanco positivo).
7. Pone el reloj de identificación (§2.2–2.4): pads Sdr25, PLL «400», 0x72 = 0xC701, 0x88 = 0.
8. **Encendido**: 0x70 |= 0x01 → **20 ms** → 0x7a |= 0x01 → MMIO 0x83 (DATA_XFER_CTRL) = 0x80 → espera `retardo de encendido de SD` = **20 ms**.
9. MMIO 0x69 (TIME_OUT_CTRL) = `contador de timeout de hardware` = 0x7d.
10. Lee la protección contra escritura (MMIO 0x74 bit 0). La polaridad depende de la variante (tabla del §1).
11. CMD0, CMD8, ACMD41 (con S18R si se permite UHS), …
    - Si la tarjeta acepta 1,8 V: pads Sdr100 y luego la secuencia CMD11 del §2.7.
12. Si falla la rama SD y `desactivar MMC` = 0, intenta MMC con MMIO 0x86 = `retardo de reloj inicial (MMC, 6625)` (0x30). **Con el INF (=1) no intenta MMC.**
    - Además, si `respetar la desactivación de MMC del BIOS` = 1 (por defecto) y MMIO 0xf3 bit 7 = 1, fuerza DisableMmc = 1.
13. Después de cada comando, si el reloj es de identificación, espera `retardo entre comandos de inicialización (µs)` = **20 µs**. Con CMD11 no espera, salvo que `retardo en el cambio de tensión` lo pida (por defecto 1, así que también espera).

Diferencias con Linux (`alcor_set_power_mode`, MMC_POWER_ON):
- Linux escribe **0x86 = 0x20**. Windows nunca usa 0x20 en la familia 6625: usa 0x10 (A) o 0x00 (B).
- Linux no hace el apagado previo con la espera de 10 ms.
- Linux programa el reloj dos veces. Windows, una.
- Linux espera 100 ms al final. Windows, 20 ms.
- Linux no escribe pads, PLL ni 0x88.

### 2.7 Cambio de tensión (CMD11)

Windows, después de la respuesta de CMD11:
1. Comprueba que MMIO 0x84 (DATA_PIN_STATE) & 0x800F ≠ 0; si no, error.
2. **MMIO 0x83 = 0** (para SDCLK) → 1 ms → **MMIO 0x85 = 0x01** (1,8 V) → 1 ms → MMIO 0x83 = 0x80 (reanuda) → reloj de identificación → 10 ms.
3. Exige **(MMIO 0x84 & 0x800F) == 0x800F**, es decir, CMD y DAT0–3 en alto.

Linux: `alcor_signal_voltage_switch` solo cambia el bit 0 de 0x85. El núcleo para el reloj
con set_ios(clock=0), que escribe 0x72 = 0. `alcor_card_busy` da «ocupado» solo si
**DAT0–3 están todos a 0**. Windows comprueba que estén todos en alto (y también CMD).

### 2.8 AER (ajustes de la máscara AER del host)

- Recorre la lista de capacidades extendidas del **root port** desde cfg 0x100 hasta encontrar la ID 0x0001 (AER). Accede a la configuración mediante el IRP de lectura/escritura de config del root port.
- Escribe **16 bits** en **AER + 0x14** = *Correctable Error Mask*. Con el INF: **0x1101** = bit 0 *Receiver Error*, bit 8 *REPLAY_NUM Rollover*, bit 12 *Replay Timer Timeout*. **Tu interpretación es correcta.** Al ser una escritura (no un OR), los demás bits de los 16 bajos (Bad TLP, Bad DLLP, Advisory Non-Fatal, …) quedan a 0.
- Lógica de selección:
  - Si Force = 1 → escribe el valor Force.
  - Si no, solo con RTD3 activo: escribe `valor de la máscara AER con sondeo` (por defecto **0x1000**, solo Replay Timer Timeout), salvo en la variante B2 con «new polling».
- Cuándo: START_DEVICE (tras la detección inicial y la programación del PLL, antes de configurar ASPM y L1SS) y **en cada RESUME**.
- Solo enmascara el aviso. No corrige la causa.
- Observación: en `lspci_rootport.txt` el root port ya muestra **CEMsk: RxErr+ Rollover+ Timeout+**, exactamente 0x1101. **[NO CLARO]** No sé si esa captura se hizo después de un reinicio en caliente desde Windows (los registros de AER suelen ser *sticky*) o si lo puso el firmware. Conviene comprobarlo tras un arranque en frío.

### 2.9 RTD3 (RTD3 habilitado / comprobar el ajuste RTD3 externo)

- En la familia 6625 (variantes A o B):
  - Si `comprobar el ajuste RTD3 externo` = 0: RTD3 se activa solo si **MMIO 0xeb bit 7** = 1 (bit de configuración del chip), y si no se desactiva.
  - Con el INF (=1): se respeta `RTD3 habilitado` = 1.
- En otros chips, RTD3 se desactiva siempre.
- Qué es RTD3 aquí: un hilo que, tras `RTD3: tiempo de inactividad` = **30 s** de reposo, pide a Windows pasar el dispositivo a **D3** (D3hot; `RTD3: soporte de D3cold` = 0 y el INF declara D3ColdSupported = 0) y lo despierta al haber E/S.
- Al entrar en D3:
  - MMIO 0x76 = 0, interrupciones a 0 (0x94 y 0xb4), apagado de la tarjeta.
  - MMIO 0x53 = 0x10 (A) o 0x01 (B).
  - En B2: MMIO 0x52 bits 1:0 o MMIO 0xf8 (16 bits) = 0xec.
- **No influye en el arranque inicial**. En Linux equivaldría a *runtime PM*. No hace falta para que el lector funcione.

### 2.10 Otros registros que escribe el arranque de la familia 6625 (no están en la lista, pero importan)

| Registro | Valor | Condición / momento |
|---|---|---|
| MMIO 0x74 (`INTERFACE_MODE_CTRL`) | **0x30** = `control de señales` & 0x30 (\| 0x40 si `retardo de interrupción habilitado`) | START y RESUME. Linux escribe **0x00** |
| MMIO 0x0c (`AU6621_DMA_CTRL`) | **0x10** | START y tras cada reset (0x79), si ADMA está activo |
| MMIO 0x76 (`DETECT_STATUS`) | 0x00 y luego **0x80** | START y RESUME; después lee el bit 0 (SD) y el bit 3 (MS) para saber si hay tarjeta |
| MMIO 0xf1 | bit 0 PmeCapEn(1), bit 2 RetrainEn(1), bit 3 LedPolarity(0), bits 4–7 copiados de MMIO 0xeb (bit 3→4, bit 6→5, bit 5→7, bit 4→6); el registro puede sustituirlos | Solo variante B |
| MMIO 0x54 / 0x56 (16 bits) | LTR snoop / no-snoop = (req<<15)\|(escala<<10)\|valor → 0x9008 / 0x9005 | Solo si `DevCtl2.LTR_EN` del dispositivo está activado; también escribe cfg 0x104 del dispositivo (32 bits = no-snoop<<16 \| snoop) |
| MMIO 0x79 (`REG_SW_RESET`) | bits \| 0x80; espera hasta 200 ms | En cada reset de CMD o DAT |
| MMIO 0x94 (`REG_INT_ENABLE`) | 0x007F01FB | Igual que Linux |

---

## 3. ASPM, L1SS e interrupciones (MSI) en el driver de Windows

### 3.1 ASPM: lo controla el driver directamente, sin pasar por el sistema operativo

- En START lee la capacidad PCIe del dispositivo **y del root port** con **acceso directo por puertos 0xCF8/0xCFC** (mecanismo de configuración #1, sin pasar por el SO) y guarda:
  - LnkCap bits 11:10 (ASPM soportado) de los dos extremos.
  - Sus DevCtl2/LnkCtl.
- Soportado efectivo = AND de los dos extremos. Habilitado efectivo = soportado AND `configurar ASPM del dispositivo`, que **por defecto es 2 (solo L1)** y el INF no lo cambia. **Windows nunca habilita L0s.**
- Escribe LnkCtl bits 1:0 de los dos extremos, de nuevo por 0xCF8/0xCFC directo:
  - Al **deshabilitar**: primero el dispositivo y después el root port.
  - Al **habilitar**: primero el root port y después el dispositivo.
  - Tras deshabilitar espera `retardo de apagado de ASPM` = 1 µs.
- **Por eso el BIOS («ASPM no soportado» en el FADT) no le afecta**: no pide permiso al SO.
- Momentos:
  - START: deshabilita ASPM **antes** de LTR/L1SS y de inicializar la tarjeta, y lo habilita (solo L1) **al terminar**.
  - Con `ASPM dinámico` = 1: **lo deshabilita antes de cualquier acceso a la tarjeta** (gestión de inserción o extracción, E/S) y lo vuelve a habilitar tras `tiempo de inactividad hasta activar ASPM` = **20 ms** sin actividad.
  - En suspensión (`apagar ASPM al suspender` = 1) lo deshabilita.
- **Condición**: si **MMIO 0x77 = 0**, el driver anula toda la gestión de ASPM (y también MSI, ver §3.3).

### 3.2 L1 PM Substates

- Lee la capacidad L1SS (ext cap 0x001E) **del root port** y guarda los bits de soporte 3:0 (el registro puede filtrarlos, pero no lo hace por defecto).
- Escribe ese nibble en **L1SS Control 1 del dispositivo**: cfg **0x110** (variante A) o **0x118** (variante B).
- En la variante B también escribe el L1SS Control 1 del root port. Si `REV` = 0xA8, lo hace con 32 bits enmascarados por `valor de L1.2 PM substates` = 0x40A0FF0F.
- Se hace en START, con ASPM deshabilitado.

### 3.3 Interrupciones: MSI

- El INF declara `MSISupported` = 1 para **todos** los chips (también el 6601).
- El driver usa interrupciones por mensaje (IoConnectInterruptEx, modo mensaje) si el recurso que asigna Windows es de tipo mensaje.
- Si **MMIO 0x77 = 0**, fuerza INTx.
- **No programa nada en el chip para MSI**: la habilitación de MSI en la configuración la hace el SO.
- La ISR comparte rutina entre SD (MMIO 0x90) y MS (MMIO 0xb0). Prioriza según el tipo de tarjeta activo y gestiona inserción/extracción (bits 7 y 6 de 0x90) igual que Linux.

**Linux**: `alcor_pci` usa `pdev->irq` (INTx; en tu lspci, *pin B* → IRQ 19) y no llama a
`pci_alloc_irq_vectors`.

---

## 4. DMA

| | Windows, familia 6625 | Linux, au6625_cfg |
|---|---|---|
| Motor | Como el **6621**: ADMA con tabla de descriptores; o, sin lista, «contador de páginas» | Como el **6601**: SDMA, una página de 4 KiB por interrupción |
| Registros | MMIO 0x0c = 0x10. ADMA: **MMIO 0x10** = dirección física de la tabla; cada entrada = {u32 nº de páginas de 4 KiB que abarca el fragmento (16 bits bajos), u32 dirección}. Contador de páginas: **MMIO 0x05 (16 bits)** = nº de páginas y luego MMIO 0x00 = dirección | MMIO 0x05 = 0 (`cfg->dma`), MMIO 0x00 = dirección de cada página |
| Bloque PIO | MMIO 0x6c = tamaño, como mucho 0x200 por bloque; 0x83 = 0x01 (lectura) / 0x81 (escritura); DMA → 0x41 / 0xC1 | Igual en PIO |
| Orden | **Arma 0x6c/0x83 antes** de escribir el opcode (0x23), el argumento (0x24) y CMD_XFER_CTRL (0x81). En comandos sin datos escribe 0x83 = 0x80 | Arma los datos después del comando |
| CMD_XFER_CTRL | 0x20 \| tipo de respuesta; 0x10 (esperar a que deje de estar ocupada) **solo en CMD12** | Usa 0x10 para cualquier R1b |

**[NO CLARO]** No sé si el SDMA de estilo 6601 funciona en el 6625. Linux lee el sector 0 (512 B) por **PIO**, así que el fallo del sector 0 no lo explica el DMA. Pero puede afectar cuando ese error desaparezca.

---

## 5. Relación de offsets con los nombres de Linux (alcor_pci.h v7.3.9)

| Offset | Nombre Linux | Uso en Windows |
|---|---|---|
| 0x00 | AU6601_REG_SDMA_ADDR | Dirección DMA en modo contador de páginas |
| 0x05 | AU6601_DMA_BOUNDARY / AU6621_DMA_PAGE_CNT | Nº de páginas (16 bits). En el 6621 sin contador de páginas, 1 |
| 0x08 | AU6601_REG_BUFFER | PIO |
| 0x0c | AU6621_DMA_CTRL | 0x10 si ADMA está activo |
| 0x10 | (comentario «ADMA phy address») | Dirección de la tabla ADMA |
| 0x23 / 0x24 / 0x30–0x3c | CMD_OPCODE / CMD_ARG / RSP | Igual |
| 0x51 | («LED ctrl?») | LED |
| 0x52 | («unknown») | Variante A: \|= 0x04 tras poner los pulls. Variante B: 0x04/0x14 y bits de RTD3. 6621: 0x00/0x10 (`control de apagado`) |
| 0x53 | — | LTR o reposo: 0x10 (A) / 0x01 (B) |
| 0x54 / 0x56 | — | Valores de LTR (16 bits) |
| 0x5a | — | **bit 7 = pull-down de CD, bit 6 = pull-up de WP** (solo variante A) |
| 0x61 | («LED related?») | LED |
| 0x69 | AU6601_TIME_OUT_CTRL | 0x7d normal; 0x0c durante el tuning |
| 0x6c | AU6601_REG_BLOCK_SIZE | Igual |
| 0x70 | AU6601_POWER_CONTROL | bit 0 = VDD de SD |
| 0x72 / 0x73 | CLK_SELECT / CLK_DIVIDER | Escritura de 16 bits, tabla del §2.4 |
| 0x74 | AU6601_INTERFACE_MODE_CTRL | **0x30** (SIGNAL_REQ_CTRL); bit 0 = WP (polaridad según variante) |
| 0x75 | AU6601_ACTIVE_CTRL | 0x01 = SD |
| 0x76 | AU6601_DETECT_STATUS | 0 → 0x80; 0xFF = dispositivo desaparecido |
| 0x77 | («unknown») | **≠0 = admite MSI/ASPM** (si 0, el driver desactiva ambos) |
| 0x79 | AU6601_REG_SW_RESET | Igual |
| 0x7a | AU6601_OUTPUT_ENABLE | bit 0 |
| 0x7b–0x7d | PAD_DRIVE0..2 | Según la banda de reloj (§2.2) |
| 0x7f | AU6601_FUNCTION | **Identificación**: 0 → REV, 1 → CHIP (0x25) |
| 0x81 / 0x82 / 0x83 | CMD_XFER_CTRL / BUS_CTRL / DATA_XFER_CTRL | 0x83 = 0 también **para SDCLK** (CMD11) |
| 0x84 | AU6601_DATA_PIN_STATE | Comprobación & 0x800F (CMD + DAT0–3) |
| 0x85 | AU6601_OPT | bit 0 = 1,8 V |
| 0x86 | AU6601_CLK_DELAY | 0x10 / 0x00 al inicio; bits 7:6 según la frecuencia |
| 0x88 | — | 1 si f ≥ 194 MHz, si no 0 |
| 0x90 / 0x94 | INT_STATUS / INT_ENABLE | 0x7F01FB |
| 0xa0–0xb4 | Registros de MS | — |
| 0xeb | — | Bits de configuración del chip (variante B): bit 7 = RTD3; bits 3–6 → 0xf1 |
| 0xf1 | — | Opciones del chip (variante B) |
| 0xf3 | — | bit 7 = el BIOS desactiva MMC |
| 0xf8 | — | 0x00ec (16 bits) en D3, variante B2 |
| 0x1a5 | — | SSC del PLL (0x03/0x06) |
| 0x1a6 | — | UpdnCntInitCtrl del PLL (16 bits) |
| 0x1a8 | — | UpdnCntStepCtrl del PLL (16 bits) |
| 0x1aa | — | SdmSel del PLL (8 bits) |

---

## 6. Diferencias con el driver de Linux (resumen)

1. **ASPM**:
   - Linux (`alcor_pci_probe` y `alcor_resume`) llama a `pci_disable_link_state(L0S|L1)`. Sin control de ASPM por parte del SO (FADT), la llamada falla («can't disable ASPM») y **el enlace se queda como lo dejó el BIOS**. Tu lspci muestra el root port con **«ASPM L0s L1 Enabled»**.
   - Windows nunca usa L0s y apaga L1 durante cualquier acceso a la tarjeta, escribiendo LnkCtl directamente.
   - Con `pcie_aspm=force` Linux sí controla ASPM, la llamada funciona y por eso la detección empieza a funcionar.
2. **Sin identificación de chip**: Linux no lee MMIO 0x7f; trata el 6625 como un 6601.
3. **Sin PLL**: Linux no escribe 0x1a5, 0x1a6, 0x1a8 ni 0x1aa, y su tabla de fuentes de reloj (0x30 = 384 MHz) es la del 6601.
4. **Sin pulls de CD/WP** (0x5a) **ni MMIO 0x52 \|= 4** (variante A); **sin 0xf1** (variante B).
5. **INTERFACE_MODE_CTRL (0x74)**: Linux escribe 0, Windows 0x30.
6. **CLK_DELAY (0x86)**: Linux 0x20, Windows 0x10 (A) o 0x00 (B).
7. **Pad drive**: Linux 0x44/0x44/0x00 fijo. Windows, a baja velocidad, 0x01/0x00/0x00, y cambia según la banda de reloj.
8. **Codificación del reloj de identificación**: Linux 0x7711, Windows 0xC701 (+ 0x88 = 0 + PLL 400).
9. **CMD11**: Linux no detiene SDCLK con 0x83 = 0 ni espera 1 ms + 10 ms como Windows. La lógica de `card_busy` también es distinta.
10. **MMC**: Linux intenta MMC (CMD1) cuando falla SD. Windows no (`desactivar MMC` = 1).
    El mensaje **«Card stuck being busy! __mmc_poll_for_busy» puede venir de ACMD41 o de CMD1**: en el núcleo 7.3.9, tanto `mmc_send_app_op_cond` (SD) como `mmc_send_op_cond` (MMC) usan `__mmc_poll_for_busy`. Hace falta el dmesg completo con `dyndbg` para saber cuál de los dos es.
11. **DMA**: Linux usa SDMA de estilo 6601. Windows usa ADMA o el contador de páginas de estilo 6621, con 0x0c = 0x10.
12. **MSI**: Linux usa INTx (pin B). Windows usa MSI.
13. **AER**: Linux no toca la *CE Mask* del root port. Windows escribe 0x1101.
14. **L1SS y LTR**: Linux no los gestiona en el driver (depende de que el SO controle ASPM).

### Observación sobre lspci_alcor.txt [NO CLARO, comprobar]

La captura del lector muestra **`Control: Mem-`** y **`Region 0 ... [disabled]`** con el driver
cargado, y `BusMaster+`. Si el decodificado de memoria estuviera realmente desactivado:
- Todas las lecturas MMIO devolverían 0xFF…: no habría detección y `DETECT_STATUS` = 0xFF, que es justo lo que Windows trata como «dispositivo desaparecido».
- Esa captura parece del arranque **sin** `pcie_aspm=force`, porque el root port tiene L0s/L1 activos.

Podría ser consecuencia de una recuperación de enlace (los RxErr y Replay Timeout) o de
otra cosa. Merece la pena repetir `lspci -vvv` (como root, para ver también LnkCtl, DevSta y AER
del **dispositivo**, que ahora salen como «access denied») en los dos arranques.

---

## 7. Lista priorizada de cambios para la fase 2

Ordenada por probabilidad de arreglar cada síntoma. En cada uno, el criterio de validación.

### A. Detección (sin `pcie_aspm=force`)

1. **Control de ASPM propio, como Windows** (máxima prioridad).
   - Si `pci_disable_link_state` falla, borrar directamente los bits ASPM de LnkCtl (bits 1:0): primero en el dispositivo y después en el root port.
   - Como mínimo, **no dejar nunca L0s activo**.
   - Opcional más adelante: L1 solo en reposo (activar el root port primero y luego el dispositivo; desactivar antes de cualquier acceso a la tarjeta y 20 ms de reposo para volver a activar).
   - Validar: desaparecen RxErr y Replay Timer Timeout al insertar, y se detecta la inserción sin parámetros del kernel.
   - Prueba previa sin tocar código: desactivar ASPM con `setpci` en los dos extremos (requiere root, en la fase 2).
2. **Comprobar el bit Memory Space** (observación del §6) y, si hace falta, reactivarlo o investigar por qué se pierde.
3. **Identificación del chip**: leer `REV` (0x7f = 0) y `CHIP` (0x7f = 1, que se queda así como en Windows) en el probe, y registrarlos en el log.
   - Usar `CHIP` = 0x25 y `REV` para elegir la ruta de la variante A o B. Es necesario para los puntos 4 y 7.
4. **Pulls de CD/WP** (variante A): MMIO 0x5a bit 7 = 0 (sin pull-down en CD), bit 6 = 1 (pull-up en WP), y luego MMIO 0x52 |= 0x04.
   - Variante B: MMIO 0xf1 a partir de MMIO 0xeb (§2.10) y MMIO 0x52 = 0x04.
   - En probe y en resume, **antes** de activar `DETECT_EN`.
5. **DETECT_STATUS**: escribir 0x00 y luego 0x80 (Linux solo escribe 0x80), y leer la presencia al arrancar.
6. **MSI**: `pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_MSI | PCI_IRQ_INTX)`, solo si MMIO 0x77 ≠ 0. Si no, INTx.
   - Así no depende del enrutado de INTx en el pin B.
7. **Máscara AER del root port** = 0x1101 (16 bits en AER + 0x14), en probe y resume.
   - Solo reduce ruido y tormentas de interrupciones AER. **No lo hagas como sustituto del punto 1.**

### B. Inicialización (CMD0, CMD8, ACMD41; «Card stuck being busy», -110)

8. **Desactivar el intento de MMC**: `MMC_CAP2_NO_MMC`, el equivalente a `desactivar MMC` = 1. No arregla el problema de fondo, pero elimina la rama de CMD1 y aclara qué falla.
9. **Secuencia de encendido de la familia 6625** (§2.6):
   - Apagado previo de 10 ms.
   - 0x86 = 0x10 (A) / 0x00 (B) en lugar de 0x20.
   - 0x86 &= 0x3F.
   - Reloj con la codificación de Windows (0x72 = 0xC701, 0x88 = 0, PLL 400 previo).
   - POWER, 20 ms, OUTPUT, 0x83 = 0x80, 20 ms, 0x69 = 0x7d.
   - 20 µs después de cada comando a frecuencia de identificación.
10. **Pad drive por banda de reloj** (§2.2): 0x01/0x00/0x00 en ≤ 50 MHz, 0x22/0x02/0x00 en 50–100 MHz, 0x43/0x04/0x00 en > 100 MHz y antes de CMD11.
11. **PLL en el probe y el resume** (familia 6625): 0x1a5 = 0x03, 0x1a8 = 0x2de4. Y en cada cambio de reloj: 0x1a6/0x1aa = 0x5e35/0x40 (< 208 MHz) o 0x6e98/0x40 (≥ 208 MHz).
12. **MMIO 0x74 = 0x30** en el probe y el resume (en vez de 0).
13. **Probar primero sin UHS**: quitar SDR50, SDR104 y DDR50 de `mmc->caps` hasta que funcione la identificación a 3,3 V. Después, implementar CMD11 como Windows (§2.7): 0x83 = 0, 1 ms, 0x85 = 1, 1 ms, 0x83 = 0x80, reloj, 10 ms, comprobar 0x84 & 0x800F == 0x800F. Y ajustar `card_busy` para que «ocupado» sea DAT0 a 0.

### C. Transferencia de datos (error de E/S en el sector 0 a 400 kHz y 1 bit)

14. Los puntos 9–11 (CLK_DELAY, pads y reloj) son los candidatos más probables también aquí: el PIO a 400 kHz y 1 bit depende sobre todo del muestreo de DAT (0x86) y de los pads.
15. **Orden de armado de los datos**: escribir 0x6c y 0x83 (0x01 lectura / 0x81 escritura, PIO) **antes** de CMD_OPCODE, CMD_ARG y CMD_XFER_CTRL, como Windows. PIO con bloques de 512 B como máximo.
16. **CMD_XFER_CTRL**: usar 0x10 solo para CMD12; en las demás R1b, esperar con `card_busy` o el estado (revisar).
17. **Polaridad de WP en la variante A** (MMIO 0x74 bit 0 invertido): corregir `alcor_get_ro`. Si no, las escrituras pueden rechazarse o permitirse al revés.
18. **DMA**: forzar PIO hasta que la lectura funcione. Después, implementar el modo de estilo 6621 (0x0c = 0x10 + contador de páginas en 0x05 + dirección en 0x00, o ADMA con tabla en 0x10) y comparar con el SDMA actual.
19. **Retardo de reloj por frecuencia** (§2.5) y bits 7:6 = 11 en SDR104 (`modo de temporización de 200 MHz` = 1).

### D. Baja prioridad o no necesario para que funcione

20. L1SS (§3.2) y LTR (MMIO 0x54/0x56, cfg 0x104, MMIO 0x53).
21. RTD3, equivalente a *runtime PM* (D3hot tras 30 s; nunca D3cold: equivalente a `pci_d3cold_disable`).
22. Pads, reloj y tiempos de Memory Stick (pad drive 0 de Memory Stick/1 = 0x11/0x01 en cada cambio de reloj de MS).

---

## 8. Dudas abiertas

- [NO CLARO] Qué valor de `REV` (MMIO 0x7f con función 0) da tu chip, y por tanto si es la variante A o la B. Todo el §1 depende de ello.
- [NO CLARO] La frecuencia real de las fuentes de reloj 0x00, 0x10, 0x20 y 0x30 en el 6625.
- [NO CLARO] El significado de los nibbles de PAD_DRIVE y de los bits bajos de CLK_DELAY (0x10, 0x20, 0x30).
- [NO CLARO] El significado del bit 4 de MMIO 0x0c (Linux solo conoce el bit 0 = DMA_ENABLE).
- [NO CLARO] El significado de MMIO 0x52, 0x53, 0x88, 0xf1 y 0x1a5 más allá de los valores que usa Windows.
- [NO CLARO] Si el 6625 admite el modo SDMA de estilo 6601 que usa Linux.
- [NO CLARO] El origen de `Mem-` en lspci_alcor.txt y de la CEMsk ya aplicada en el root port.
- [NO CLARO] Si «Card stuck being busy» sale de ACMD41 (SD) o de CMD1 (MMC). Hace falta el dmesg con `dyndbg` del núcleo MMC.
