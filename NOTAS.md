# AU6625 (1aea:6625): análisis del driver de Windows AmPeStorU.sys 1.17.2.2300

Fase 1: solo análisis. Este documento describe **comportamiento y registros**. No incluye
código descompilado. Lo que no quedó claro está marcado como **[NO CLARO]** y las
hipótesis como **[HIPÓTESIS]**.

## 0. Material y método

| Qué | Dónde |
|---|---|
| Análisis estático del binario (Ghidra 12.2, `objdump`) | análisis local, no incluido en este repositorio |
| Código descompilado (338 funciones), cadenas y referencias | análisis local, no incluido (y no se reproduce) |
| Fuentes Linux v7.3.9 (kernel.org stable) | `drivers/mmc/host/alcor.c`, `drivers/misc/cardreader/alcor_pci.c`, `include/linux/alcor_pci.h` y `drivers/mmc/core/` (no incluidos; descargables de kernel.org) |

Las cadenas de depuración del binario (rutas internas de sus módulos de código fuente, no reproducidas)
sirven para saber de qué módulo es cada rutina. Las rutinas se describen por lo que hacen, no por su dirección. Comprobé con `objdump` el cálculo de 0x1a5 (§2.3).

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
se leen en **AddDevice** (lectura de la configuración del dispositivo). Las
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
1. Comprueba que MMIO 0x84 (DATA_PIN_STATE) & 0x800F **== 0** (CMD y DAT0–3 en bajo tras la R1 de CMD11); si no, error. **(Corregido: este punto decía «≠ 0»; ver el ensamblador en §8.1.)**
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

## 8. UHS-I (SDR50, SDR104, DDR50): análisis de AmPeStorU.sys

Alcance: solo lectura del binario (descompilación de Ghidra (análisis local, no incluido) y, donde se indica,
desensamblado con `objdump`). Todo está descrito con mis palabras; no se copia código. Nivel de confianza en cada punto: **[SEGURO]** (leído directamente, y comprobado en el
ensamblador cuando se dice), **[PROBABLE]** (la lectura es clara pero el significado de algún campo es
deducido), **[HIPÓTESIS]** (inferencia sin comprobar), **[NO DETERMINADO]**.

### 8.0 Mapa de rutinas (módulo de SD salvo indicación; la programación del reloj, la selección del perfil de PLL y el ajuste inicial de 0xF1 no tienen cadenas que revelen su módulo)

| Rutina | Qué hace | Conf. |
|---|---|---|
| la rutina de enumeración completa de la tarjeta SD | Enumeración/reinicio completo de la tarjeta SD: apagado, encendido, CMD8, ACMD41, CMD11, CMD2/3/9/7, SCR, ancho de bus, modo de velocidad, tuning y reintentos con reloj reducido | seguro |
| la rutina de CMD8 | CMD8 (arg 0x1AA; espera eco 0xAA) | seguro |
| el bucle de ACMD41 / el bucle de CMD55/ACMD con RCA | Bucle de ACMD41 / CMD55 con RCA | seguro |
| la rutina de CMD11 y cambio a 1,8 V | **CMD11 y conmutación a 1,8 V** | seguro |
| la rutina «poner reloj de SD» | «Poner reloj de SD» (kHz): elige pads por banda y llama a la rutina de programación del reloj de SD | seguro |
| la rutina de programación del reloj de SD | Codifica 0x72 / 0x88 y el bit X2 a partir de los MHz | seguro |
| la rutina de selección del perfil de PLL 400/416 | Elige el perfil de PLL 400/416: escribe 0x1a6 y 0x1aa | seguro |
| la rutina de CMD6 genérico | CMD6 genérico (consulta o conmutación de un grupo de funciones) | seguro |
| la rutina de selección del modo de velocidad | Selección del modo de velocidad (CMD6 grupo 1), reloj elegido y 0x86 \|= 0xC0 | seguro |
| la rutina de CMD6 del grupo 3 / la rutina de CMD6 del grupo 4 | CMD6 grupo 3 (intensidad de excitación, opcional) / grupo 4 (límite de corriente) | probable |
| la rutina de tuning | **Tuning**: barrido de 16 fases en MMIO 0x86 | seguro |
| la prueba de tuning por CMD19 | Una prueba de tuning por CMD19 (bloque de 64 B, comparado con el patrón) | seguro |
| la prueba alternativa de tuning (ACMD13) | Prueba alternativa de tuning: CMD55 + comando 13 (ACMD13, estado SD de 64 B) | probable |
| la rutina de reducción de reloj tras error | Reduce el reloj según tabla y vuelve a llamar a la rutina de enumeración completa de la tarjeta SD tras un error de E/S | seguro |
| la rutina de apagado de la tarjeta / la rutina de encendido de la tarjeta | Apagado (0x7a, 0x70, 0x85=0 + espera) / encendido (0x70, 20 ms, 0x7a, 0x83=0x80, espera) | seguro |
| la rutina de envío de comando con espera / la rutina de elección del temporizador de comando | Envío de un comando con su espera / elección del temporizador de comando | seguro |
| la rutina de lectura de la configuración | Lee de la clave de registro los parámetros `claves de configuración de SD` y fija sus valores por defecto | seguro |

### 8.1 Cambio de tensión (CMD11): secuencia exacta

Precondiciones, en orden (la rutina de enumeración completa de la tarjeta SD):
1. **CMD8** con argumento 0x1AA. Si la tarjeta contesta con el eco correcto, ACMD41 se manda con el argumento
   **0x51FC0000** = HCS (bit 30) + XPC (bit 28) + **S18R (bit 24)** + ventana de tensión 0xFC0000. Si CMD8 falla (tarjeta
   v1 o no SD), el argumento es 0x00FC0000: **sin S18R, no hay UHS**. [SEGURO] (no hay ninguna otra condición
   para pedir S18R: ni el registro `sin modo UHS` ni los bits del chip lo impiden en este punto).
2. Con la respuesta de ACMD41, Windows intenta 1,8 V solo si **CCS (bit 30) = 1 y S18A (bit 24) = 1**, y además
   `sin modo UHS` = 0 y el indicador interno de reintento está a 0 (ver «Qué hace si falla»). [SEGURO]
3. **Pads** de la banda Sdr100 en MMIO 0x7b/0x7c/0x7d (con el INF **0x43 / 0x04 / 0x00**) *antes* de CMD11, con el reloj
   todavía de identificación. Marca internamente «UHS activo». [SEGURO]

Secuencia de la rutina de CMD11 y cambio a 1,8 V:
1. Envía **CMD11** (índice 0x0B, argumento 0, respuesta R1) con el reloj de identificación. Si la orden falla → error. [SEGURO]
2. Tras la respuesta espera 20 µs (`retardo entre comandos de inicialización (µs)`) porque el reloj es de identificación; el resto de
   comandos siempre esperan, y solo CMD11 depende de `retardo en el cambio de tensión` (= 1 por defecto, así que espera). [SEGURO]
3. Lee **MMIO 0x84 (16 bits)** y exige **(0x84 & 0x800F) == 0**: CMD (bit 15) y DAT0–3 (bits 3:0) **en bajo**, que es lo que
   hace la tarjeta tras la R1 de CMD11. Si no, error. **[SEGURO, comprobado en ensamblador, la comprobación de la R1 de CMD11: `test` + `je`]**.
   **Corrección:** el §2.7 original decía «≠ 0»; es al revés.
4. **MMIO 0x83 = 0** (parar SDCLK) → espera **1 ms** → **MMIO 0x85 = 0x01** (escritura del byte completo, sin
   lectura-modificación; 1,8 V) → espera **1 ms** → **MMIO 0x83 = 0x80** (reanuda SDCLK). [SEGURO]
5. Vuelve a poner el **reloj de identificación** (la rutina «poner reloj de SD» con 1 kHz): pads de la banda ≤ 50 MHz (0x01/0x00/0x00; es decir,
   los pads Sdr100 del paso 3 solo duran durante el CMD11), PLL perfil 400, 0x72 = 0xC701, 0x88 = 0. Espera **10 ms**. [SEGURO]
6. Lee 0x84 y exige **(0x84 & 0x800F) == 0x800F** (CMD y DAT0–3 en alto). Si no, error. [SEGURO]
7. Sigue la enumeración a 1,8 V y reloj de identificación: CMD2, CMD3, CMD9, CMD7, SCR, ACMD6 (4 bits; 0x82 = 0x20), etc.

Cómo se para y reanuda el reloj: **solo con MMIO 0x83** (0 = parado, 0x80 = en marcha); en la rampa de tensión no se toca
0x72 hasta el paso 5. [SEGURO] Windows no mide la rampa: confía en los 1 ms + 1 ms + 10 ms.

Qué hace si falla (cualquier error de CMD11 o de las dos comprobaciones de 0x84) [SEGURO en la lógica, PROBABLE en los
límites exactos]:
- Anota el error y pone el indicador de reintento a 2.
- **Ciclo de alimentación completo:** 0x7a &= ~1, 0x70 &= ~1, **0x85 = 0** (vuelta a 3,3 V) y espera `retardo de apagado de SD`
  (10 ms por defecto) (la rutina de apagado de la tarjeta).
- Si `reducir el reloj tras un error de inicialización` = 1 (por defecto) y la tarjeta sigue presente, pone el indicador a 1 («sin UHS») y repite
  toda la inicialización desde el encendido (§2.6): ACMD41 sigue pidiendo S18R, pero ya **no se envía CMD11**, así que la
  tarjeta queda a 3,3 V y acaba en High Speed (50 MHz). Hasta 3 a 10 reintentos según la banda de la tabla de reducción
  (8.3).

### 8.2 ¿Quién genera el 1,8 V? ¿Cuándo desactiva Windows UHS?

- **No hay en el driver ninguna interfaz de placa:** el binario no importa nada de ACPI, no llama a `_DSM`/`_PS0`, no usa
  GPIO ni reguladores; las únicas llamadas al sistema son IRP de configuración PCI, de energía (`PoCallDriver`,
  `PoRequestPowerIrp`) y el registro. El único mando de tensión es **MMIO 0x85 bit 0** (todo el byte: solo se escribe 0 o 1;
  nunca los bits 1, 2, 3, 4 ni 7). [SEGURO]
- **[PROBABLE]** El nivel de señal de 1,8 V lo genera el propio chip (regulador interno) y el driver no tiene forma de saber
  si la placa lo soporta; **no existe una consulta previa**. La forma de «descubrirlo» es probar CMD11 y, si las líneas no
  responden como se espera, volver a 3,3 V con ciclo de alimentación (8.1). No he encontrado ningún registro, fusible,
  campo ACPI ni `_DSM` que lo indique.
- **Opción de chip `opción de chip: 1,8 V auxiliar`** (clave de registro; no está en el INF): en la rutina la rutina de ajuste inicial de 0xF1 (escribe 0xf1 y 0x52) los bits de configuración **MMIO 0xeb** se copian a **MMIO 0xf1** (variante B): 0xeb bit 3 →
  0xf1 bit 4; la clave puede forzar ese bit si su bit 7 está puesto. El nombre sugiere «1,8 V auxiliar habilitado»
  [HIPÓTESIS sobre el significado]. **No se usa para decidir UHS.** En este equipo 0xeb = 0x00 (log de arranque), así que
  0xf1 bit 4 = 0 (0xf1 = 0x05) y aun así la lógica de Windows pediría UHS.
- **Cuándo Windows no usa UHS** [SEGURO salvo indicación]:
  1. `sin modo UHS` ≠ 0 (clave; no está en el INF).
  2. CMD8 no válido (tarjeta v1/MMC): no se pide S18R.
  3. La tarjeta no contesta S18A o CCS en ACMD41 (tarjetas no UHS-I).
  4. Un fallo de CMD11/tensión (8.1) deja el modo «sin UHS» durante esa inicialización; se reevalúa en la siguiente.
  5. `desactivar 200 MHz` ≠ 0 (clave; no está en el INF) quita SDR104 pero mantiene SDR50.
  6. `forzar 50 MHz en CPRM` ≠ 0 limita el reloj a ~50–60 MHz en las órdenes CPRM (por defecto 0; irrelevante para datos normales).
  7. `forzar PIO` ≠ 0 apaga el DMA, no UHS.
  Con el INF de este equipo ninguna de esas claves está presente: **Windows usaría SDR104 con una tarjeta que lo soporte**.

### 8.3 Relojes (SDR50, SDR104, DDR50)

Selección del modo (la rutina de selección del modo de velocidad, tras CMD6 de consulta del grupo 1; los bits de soporte son los del estado de CMD6):
- Si hay UHS activo y la tarjeta soporta SDR50 → modo 2 (**100 000 kHz**, `reloj de SDR50`).
- Si además `desactivar 200 MHz` = 0 y soporta SDR104 → modo 3 (**208 000 kHz**, `reloj de SDR100` 0x32C80).
- Si `desactivar 200 MHz` ≠ 0 y `habilitar DDR50` ≠ 0 y soporta DDR50 → modo 4. Por defecto `EnableDdr50` = 0. 
- High Speed (SDR25) → modo 1 (**50 000 kHz**, `reloj de SDR25`).
- Después de CMD6 comprueba en el estado devuelto que el modo conmutado es el pedido (byte 16, nibble bajo).
Preferencia: SDR104 > SDR50 > High Speed. [SEGURO]

Valores de registro resultantes con el INF (recalculados con la tabla de la rutina de programación del reloj de SD y las bandas de la rutina «poner reloj de SD»; supongo la
familia 6625 con X2 activo, §2.4):

| Modo | MHz | MMIO 0x72 | MMIO 0x88 | PLL 0x1a6 / 0x1aa | MMIO 0x86 bits 7:6 | Pads 0x7b / 0x7c / 0x7d | Tuning |
|---|---|---|---|---|---|---|---|
| High Speed (SDR25) | 50 | 0x0011 | 0 | 0x5e35 / 0x40 (perfil 400) | 11 (25 < f ≤ 130 MHz) | 0x01 / 0x00 / 0x00 | no |
| **SDR50** | 100 | **0x0333** (0x0331 sin X2) | 0 | 0x5e35 / 0x40 | 11 | **0x22 / 0x02 / 0x00** (banda 50–100 MHz, 100 000 incluido) | **sí** |
| **SDR104** | 208 | **0x01B3** (0x01B1 sin X2) | **1** | **0x6e98 / 0x40** (perfil 416) | 11 con `modo de temporización de 200 MHz`=1 (INF); si no, 00 | **0x43 / 0x04 / 0x00** | **sí** |
| DDR50 | (ver nota) | — | — | — | — | — | no |

Notas:
- Byte bajo de 0x72 = fuente | 0x01 (enable) | 0x02 (X2 si f ≥ 60 MHz y la familia lo permite); byte alto = divisor − 1. Fuente
  0x30 = PLL (400 MHz): 400/4 = 100 MHz; fuente 0xB0 (OVER_CLK + PLL) con el PLL a 416 MHz: 416/2 = 208 MHz. [SEGURO la
  codificación; PROBABLE la interpretación física]
- Perfil de PLL (la rutina de selección del perfil de PLL 400/416): se elige por frecuencia: **< 208 MHz → 400** (0x1a6 = `contador inicial del PLL (perfil 400)` 0x5e35, 0x1aa =
  `selección SDM del PLL (perfil 400)` 0x40); **≥ 208 MHz → 416** (0x1a6 = `contador inicial del PLL (perfil 416)` = **0x6e98** con el INF, 0x1aa =
  `selección SDM del PLL (perfil 416)` = **0x40**). Se escriben **inmediatamente antes** de 0x72 y en cada cambio de reloj. [SEGURO]
- `SSC del PLL habilitado` (INF = 1) → **0x1a5 = 0x03** (0x06 si está a 0) y `paso del contador del PLL` (INF 0x2de4) → **0x1a8**: se
  escriben **una vez** en START y RESUME, no por frecuencia. No cambian al ir a UHS. [SEGURO]
- Un reloj pedido de 194 a 207 MHz (escalón «194 000» de la tabla de 8.3.1) usa fuente 0x30, divisor 2 y 0x88 = 1 con el PLL
  en perfil 400: 200 MHz reales. [SEGURO]
- **DDR50:** Windows lo trata como modo 4 con el reloj de `reloj de SDR50` (100 MHz, que no es el de DDR50, 50 MHz), nunca
  escribe el bit DDR de MMIO 0x85 (bit 1) ni cambia nada más, y está desactivado por defecto. **[HIPÓTESIS]** que el DDR50
  de este driver está sin terminar o sin validar en este chip; **no hay una receta fiable** para DDR50 en estos datos.
- **8.3.1 Reducción de reloj tras un error** (la rutina de reducción de reloj tras error, tablas en .rdata la primera tabla de reducción de reloj y la segunda tabla de reducción de reloj): se baja al siguiente valor
  menor de la lista **208 000 → 194 000 → 130 000 → 100 000 → 80 000 → 60 000 → 50 000 → 40 000 → 25 000 → 20 000 → 10 000 → 0**,
  se apagan y vuelven a inicializar y se vuelve a hacer tuning si procede. Con `reducir el reloj tras un error de E/S` = 1 (por defecto)
  también en errores de E/S. Los topes por arriba (`modo SDR25/50/100Clock`) pasan al límite impuesto. [SEGURO]

### 8.4 Pads

- Valores: `pad drive 0/1/2 de SD por banda` por banda (Sdr25, Sdr50, Sdr100) → **0x7b, 0x7c, 0x7d** (byte completo). Con el INF: Sdr50 =
  0x22/0x02/0x00; Sdr100 = 0x43/0x04/0x00; Sdr25 = 0x01/0x00/0x00. [SEGURO]
- Cuándo se aplican (la rutina «poner reloj de SD»): **en cada cambio de reloj**, *antes* de escribir PLL, 0x88 y 0x72, según la banda del reloj
  pedido: ≤ 50 000 kHz → Sdr25; 50 001–100 000 → Sdr50; > 100 000 → Sdr100. Además, Sdr100 se escribe **una vez por separado antes de
  CMD11** (8.1 paso 3) y se revierte al poner el reloj de identificación. [SEGURO]
- Significado de los nibbles: [NO DETERMINADO] (§2.2).

### 8.5 Tuning (CMD19)

Solo se hace si el reloj elegido es **> 50 000 kHz** (SDR50 y SDR104; no en High Speed a 50 MHz). Lo hace la rutina de enumeración completa de la tarjeta SD, y
**solo ahí** (ver re-tuning). [SEGURO]

Procedimiento (la rutina de tuning):
1. Marca «tuning en curso» (afecta al temporizador de comandos: **1 s** por comando, `timeout del tuning`, en vez de 5 s / 20 s) y
   escribe **MMIO 0x69 = 0x0C** (contador de timeout hardware reducido; el valor normal es 0x7d). [SEGURO]
2. Para **cada una de las 16 fases (0 a 15)**: escribe **MMIO 0x86** conservando el nibble alto y con el nibble bajo = fase,
   y hace **una** prueba: **CMD19** (bloque de 64 bytes, 1 bloque, ancho 4 bits) y compara los 64 bytes recibidos con el
   patrón de tuning estándar de SD (los dos grupos de 32 bytes `FF0FFF00 FFCCC3CC C33CCCFF FEFFFEEF FFDFFFDD FFFBFFFB BFFF7FFF
   77F7BDEF`, guardado en la constante de tuning). Si hay error de comando, reinicia (CMD12 + 0x83 = 0, la rutina de reinicio de comando) y cuenta la fase como mala;
   si los datos no coinciden, mala. Una sola prueba por fase, sin repeticiones. [SEGURO]
3. Si ninguna de las 16 pasa con CMD19, **repite las 16 fases con un método alternativo**: CMD55 + el comando 13 (ACMD13,
   estado SD de 64 bytes) y vale cualquier respuesta sin error. [PROBABLE: cuál es el comando exacto]
4. Con el mapa de fases buenas/malas elige el **tramo más largo de fases consecutivas buenas** (si hay un tramo abierto
   al llegar a la fase 15 lo cierra en 15; **no considera que el tramo dé la vuelta** de la 15 a la 0) y escribe como nibble
   bajo de 0x86 la **fase central** `(inicio + fin) >> 1`. [SEGURO]
5. Restaura **MMIO 0x69** al valor normal (`contador de timeout de hardware` = 0x7d). Si no hubo ninguna fase buena, error («fallo de tuning»,
   indicador propio) y se aplica la reducción de reloj de 8.3.1. [SEGURO]
- **Registro de fase:** MMIO 0x86 bits 3:0 (`AU6601_CLK_DELAY`). Los bits 7:6 son el modo de flanco (§2.5) y se fijan
  antes: tras CMD6, `|= 0xC0` si `ajustes de alta velocidad a 50/100/200 MHz` (todas 1); y antes de cambiar el reloj final, f > 130 MHz →
  `modo de temporización de 200 MHz`=1 ? `|= 0xC0` : `&= 0x3F`; 25 < f ≤ 130 MHz → `|= 0xC0`; f ≤ 25 MHz → `&= 0x3F`. [SEGURO]
- **Re-tuning periódico: no existe.** El tuning solo se hace dentro de la inicialización completa. Un error de E/S (con
  `reducir el reloj tras un error de E/S`) dispara la rutina de reducción de reloj tras error → reduce el reloj y reinicia la tarjeta, lo que repite el tuning. No hay
  temporizador de re-tuning ni re-tuning por CRC/temperatura. [SEGURO que no hay otro llamador; PROBABLE que no exista otro
  mecanismo en otro módulo]

### 8.6 Otras cosas que cambian con UHS

Orden completo de «subir a UHS» en la rutina de enumeración completa de la tarjeta SD (tras CMD11 y la enumeración) [SEGURO]: ACMD6 (4 bits, 0x82 = 0x20) → CMD6
grupo 3 (intensidad, solo si `intensidad de excitación` ≠ 0, por defecto no se hace) → CMD6 grupo 4 (límite de corriente: elige
la función más alta que la tarjeta declara entre 1 y 3; solo si la tarjeta es SDHC/SDXC) → CMD6 grupo 1 (modo) →
normalizar 0x86 (bits 7:6) → **pads → PLL → 0x88 → 0x72** (la rutina «poner reloj de SD») → si f > 50 MHz: 0x69 = 0x0C, tuning, 0x69 = 0x7D → CMD16
(bloque de 512) solo si no es SDHC/SDXC.
- **Temporizadores de comando** (la rutina de elección del temporizador de comando): 5 s (`timeout de E/S corta`), 20 s para transferencias largas (`timeout de E/S larga`; el umbral es
  `sectores de transferencia larga` = 256 sectores [PROBABLE]), 1 s durante el tuning. Retardo de 20 µs tras comando solo al reloj de identificación. [SEGURO]
- **0x74:** no cambia con UHS (es la lectura de protección contra escritura). **DMA e interrupciones:** no he encontrado
  nada específico de UHS en el camino de datos; el modo de página/ADMA es el mismo. [PROBABLE; no he revisado el ISR a fondo]
- **X2 (bit 0x02 de 0x72, f ≥ 60 MHz):** en una familia de chips distinta (la que no activa 0xeba) Windows lo activa/desactiva por
  petición según la dirección de la transferencia (la rutina de ajuste de la petición según la dirección); en la familia que nos ocupa se fija al programar el reloj.
  [PROBABLE]
- **Tamaño máximo de petición de Windows** (relevante para la fase de peticiones): `longitud máxima de transferencia de disco` por defecto
  **0x80000 (512 KiB)**, recortado a ese máximo y alineado a 512; se entrega como `MaximumTransferLength` del descriptor de adaptador
  de almacenamiento junto con `MaximumPhysicalPages` = (longitud >> 12) + 1 = 129 (la rutina de ioctl de transferencia directa). Es decir, **Windows nunca manda
  más de 512 KiB por petición**; Linux con `max_blk_count` = 2048 (1 MiB) supera lo que Windows demuestra. [SEGURO]

### 8.7 Lista priorizada para Linux y lo que no se pudo determinar

Orden propuesto, SDR50 primero (cada paso se puede probar aislado; el bloque de 8.1 es el de más riesgo):
1. **Señalar el soporte UHS al núcleo solo para SDR12/SDR25/SDR50** (`MMC_CAP_UHS_SDR12|SDR25|SDR50`, y `MMC_CAP2_` que
   proceda) manteniendo SDR104 y DDR50 fuera. Hoy están todos desactivados.
2. **Conmutación de tensión como Windows** (`start_signal_voltage_switch` y `card_busy`): leer **MMIO 0x84 de 16 bits**
   (incluir el bit 15 de CMD), pads Sdr100 antes de CMD11, parar SDCLK con **0x83 = 0**, 1 ms, escribir **0x85 = 0x01**, 1 ms,
   0x83 = 0x80, reloj de identificación con pads Sdr25, 10 ms, y comprobar «todo alto». En Linux el núcleo ya sondea con
   `card_busy` y, si falla, hace el ciclo de alimentación y reinicia sin 1,8 V (equivalente al «sin UHS» de Windows). Hay que
   asegurarse de que `set_ios` en el apagado deja 0x85 = 0 (ya lo hace el encendido de la familia 6625).
3. **Reloj de SDR50** (100 MHz): 0x72 = 0x0333, 0x88 = 0, PLL 400, pads 0x22/0x02/0x00 y 0x86 bits 7:6 = 11. Probable que ya
   salga de las tablas actuales de `alcor_set_clock_6625` (comprobarlo, sin código nuevo).
4. **`execute_tuning`** (CMD19, 16 fases en 0x86[3:0], 0x69 = 0x0C durante el tuning, tramo central más largo, restaurar 0x69).
   Linux no tiene ningún `execute_tuning` en `alcor.c` (7.3.9), y `mmc_execute_tuning()` del núcleo da por bueno el tuning si
   el anfitrión no lo implementa: **sin este paso SDR50/SDR104 funcionarían a ciegas con la fase por defecto**. El núcleo
   ofrece `mmc_send_tuning()` para la parte de CMD19 y decide por sí mismo en qué modos pide tuning.
   Hay que comprobar que la ruta PIO de 64 bytes funciona (bloques < 512 B).
5. **Reintentos**: si el tuning falla o hay errores CRC, bajar a High Speed (equivale a la tabla de reducción de 8.3.1;
   el núcleo de SD no lo hace solo).
6. **SDR104 después**: 208 MHz (0x72 = 0x01B3, 0x88 = 1, PLL 416 con 0x1a6 = 0x6e98 y 0x1aa = 0x40, pads 0x43/0x04/0x00),
   0x86 bits 7:6 = 11 (con `modo de temporización de 200 MHz` = 1), mismo tuning, ya con más margen de error por ser 208 MHz. Probar primero con un `max_blk_count` bajo.
7. **DDR50**: no hay datos suficientes (ver arriba); dejarlo fuera.

**No se pudo determinar:**
- La fuente real del 1,8 V (chip o placa) y el significado exacto de `opción de chip: 1,8 V auxiliar` / MMIO 0xeb bit 3 / 0xf1 bit 4.
- El significado fino de MMIO 0x86 bits 3:0 (se usa como fase de muestreo por el barrido de 16 valores; no está claro si 0 es
  adelanto o retraso, ni la unidad), de 0x86 bits 7:6 por separado, y de los nibbles de los pads.
- El significado de 0x88 y de 0x1a6 / 0x1aa más allá de los valores que usa Windows.
- Cómo se completa DDR50 (si es que funciona en este chip).
- Si algún otro módulo (ISR, gestión de energía, DMA) cambia algo según el modo UHS; no lo he buscado exhaustivamente.
- El efecto de 0x69 = 0x0C en el tiempo de espera de datos (solo se ve que se reduce durante el tuning).
- El límite real del hardware para la longitud de transferencia (nada en este binario lo acota más allá de los 512 KiB de Windows).

---

### 8.9 Secuencia de CMD11: Windows frente a Linux (tras el log 161156)

Resultado en hardware con `uhs=50`: en reposo 0x84 = 0x80FF (CMD y DAT en alto: el mapeo del bit 15 y de los bits 3:0 es correcto); tras CMD11
0x00F0 (bajo, correcto); tras el cambio (+1, +5, +10, +20 ms **y** en la comprobación final) 0x01F0 = CMD y DAT0-3 **siguen bajos**. Hay que tener
en cuenta que las muestras de +N ms se toman con el reloj parado por el núcleo (0x72 = 0), y que 0x85 **es** el byte alto de la lectura de 16 bits
de 0x84 (su bit 0 es el propio bit de 1,8 V, no una línea).

Orden de accesos MMIO, de CMD11 a la comprobación final. Windows: desensamblado de la rutina de CMD11 y cambio a 1,8 V, la rutina de envío de comando (envío de comando), la rutina «poner reloj de SD» y la rutina de programación del reloj de SD
[SEGURO]. Linux: código de `alcor.c` de esta rama.

| # | Windows | Linux (uhs=50, uhs_win=0) | Diferencia |
|---|---|---|---|
| 0 | **Antes** de CMD11 (en la rutina de enumeración completa de la tarjeta SD): pads Sdr100 0x7b/0x7c/0x7d = 0x43/0x04/0x00 (8 bits), reloj de identificación en marcha | Pads Sdr25 (0x01/0x00/0x00) | **Pads distintos durante CMD11** → `uhs_win` bit 1 |
| 1 | Comando sin datos: `0x83 = 0x80` (8), `0x23 = 0x4B` (8), `0x24 = arg` (32, big-endian), `0x81 = 0x60` (8) | `0x23 = 0x4B`, `0x24 = arg` (32 BE), `0x81 = 0x60`; **no** escribe 0x83 | Windows escribe 0x83 = 0x80 antes de cada comando sin datos; Linux lo deja como esté (0 tras una transferencia de datos). Es el mismo valor que el cambio escribe después, así que probablemente irrelevante aquí |
| 2 | Tras la R1: espera 20 µs (`retardo entre comandos de inicialización (µs)`; CMD11 solo si `SwitchVoltageHaveDelay` = 1, por defecto sí) | `cmd_delay_us` = 20 µs **antes** de cada comando a reloj de identificación; nada después | Irrelevante (20 µs) |
| 3 | Lee 0x84 **en 16 bits** y exige `& 0x800F == 0` | `card_busy`: dos lecturas de 8 bits (0x84 y 0x85) y el mismo criterio | Ancho distinto; el resultado es el mismo (comprobado en el log) |
| 4 | `0x83 = 0` (8 bits). **No** toca 0x72: el reloj de identificación sigue programado | El núcleo hace `set_ios(clock=0)` = **`0x72 = 0`** (16 bits) antes de llamar al driver; después `0x83 = 0` | **Linux pone a 0 el registro del reloj, Windows no.** |
| 5 | espera **1 ms** (`KeDelayExecutionThread`) | `msleep(1)` | igual |
| 6 | **`0x85 = 0x01`** (8 bits, byte completo) | igual (8 bits, byte completo) | igual. Ninguno de los dos lee 0x85 después de escribirlo, salvo el diagnóstico de Linux (que lo lee y vale 0x01) |
| 7 | espera **1 ms** | `msleep(1)` | igual |
| 8 | `0x83 = 0x80` (8 bits) | igual | igual |
| 9 | **Inmediatamente** `la rutina «poner reloj de SD»(1)`: pads Sdr25 (0x7b-0x7d, 8 bits), PLL perfil 400 (0x1a6 16 bits = 0x5e35, 0x1aa 8 bits = 0x40), **0x88 = 0** (8 bits) y **0x72 = 0xC701** (16 bits) | No hace nada más dentro de la llamada; el núcleo espera 10 ms con el reloj parado, luego `set_ios(400 kHz)`: pads Sdr25, PLL 0x1a6/0x1aa, **0x72 = 0xC701 y después 0x88 = 0** | **(a)** Linux reanuda el reloj ~10 ms más tarde que Windows (→ `uhs_win` bit 0). **(b)** El orden de 0x72 y 0x88 está invertido en Linux (no afecta a 400 kHz ni a 100 MHz, donde 0x88 vale 0 en ambos) |
| 10 | espera **10 ms** con el reloj ya en marcha | núcleo: 1 ms con el reloj en marcha + `uhs_check_ms` (def. 10) dentro de `card_busy` | Equivalente con `uhs_check_ms` ≥ 10 |
| 11 | Lee 0x84 (16 bits), exige `== 0x800F`. **No lee nada más** (ni 0x85, 0x83, 0x72) | igual, con lecturas de 8 bits | igual |
| — | Interrupciones: el comando se completa por IRQ + DPC | igual (hilo de IRQ) | — |

Preguntas concretas:
- **¿Hay algún registro legible que confirme el 1,8 V del host?** En NOTAS y en el binario **no**: el único registro de tensión es 0x85 bit 0, y
  Windows nunca lo relee. Que Linux lo lea a 1 solo demuestra que el bit se guardó. No hay bit de estado de regulador, de «PG» ni de nivel de
  señal. [SEGURO que Windows no lo lee; NO DETERMINADO si el chip tiene alguno]
- **¿Windows escribe 0x85 con acceso de 8 bits?** Sí: `mov byte [mmio+0x85]` (la escritura de 0x85 de esa rutina). Linux también (`writeb`). No se pisa 0x84 ni 0x86. [SEGURO]
- **Diferencias reales que quedan:** 4/9(a) (0x72 a 0 y reanudación tardía) y 0 (pads durante CMD11) y 9(b) (orden 0x88/0x72). Las dos
  primeras se pueden probar con `uhs_win` (bits 0 y 1); 9(b) no se ha tocado porque no cambia ningún valor en estos modos.
- Diagnóstico para comparar: `uhs_diag=1` vuelca en el log todos los accesos MMIO (con ancho y tiempo) desde CMD11 hasta la comprobación final y el
  estado de 0x83, 0x72, 0x88, 0x86, 0x69, 0x70, 0x7a, 0x82, pads y PLL.

### 8.10 MMIO 0xF0 / 0xF1 / 0xF8 en AmPeStorU.sys y el volcado de Windows en SDR104

Referencia: `docs/windows-mmio-sdr104-20261219.txt` (RW-Everything, solo lectura, tarjeta en SDR104, reposo). Confirma 0x72 = 0x01B3, 0x88 = 0x01, pads
43/04/00, 0x86 = 0xCB (§8.3, **SEGURO** ahora también medido). Además: **0x84/0x85 = FF 81** (líneas en alto a 1,8 V; 0x85 bit 7 = CMD alto, bit 0 = 1,8 V),
0x83 = **0x00** en reposo, 0x82 = 0x20, 0x74 = 0x30, 0x77 = 0x71, 0x52 = 0x10, 0xF0 = 0x01, **0xF1 = 0x07**, 0xF8 = 0xEC, 0xEB = 0x00.

**Todas las escrituras a 0xF0, 0xF1 y 0xF8 del binario** (búsqueda en el descompilado y en el desensamblado completo de `.text`) [SEGURO]:

| Registro | Dónde | Valor / máscara | Cuándo |
|---|---|---|---|
| **0xF1** (8 bits) | **la rutina de ajuste inicial de 0xF1** (`mov [mmio+0xf1], cl` en la escritura de 0xF1 de esa rutina): **la única escritura de 0xF1 de todo el driver** | Se construye de cero (no es OR sobre la lectura; Windows no lee 0xF1): bit 0 ← `PmeCapEn` (def. 1); **bit 1 ← 1 si el chip es de la clase «0xebd y 0xebe» y `RTD3: sondeo nuevo` o `RTD3: sondeo antiguo` ≠ 0** (por defecto OldPolling = 1, NewPolling = 0); bit 2 ← `RetrainEn` (def. 1); bit 3 ← `LedPolarity` (def. 0); bits 4-7 ← copias de MMIO 0xEB (3→4, 6→5, 4→6, 5→7) o forzados por las claves `Aux18vEn`, `WpReverseEn`, `MsCdReverseEn`, `SdCdReverseEn` (bit 7 de la clave = «usar el mío»). Con este equipo (0xEB = 0): **0x02 \| 0x01 \| 0x04 = 0x07**, igual que el volcado | Una vez por **arranque (START: la rutina de arranque, tras la rutina de ajuste inicial del PLL) y reanudación (RESUME: la rutina de reanudación)**, antes de que se toque la tarjeta. **No se reescribe nunca más**: ni antes de ACMD41, ni alrededor de CMD11 ni de 0x85 = 0x01. Orden relativo: 0xF1 → … → (mucho después) CMD0/CMD8/ACMD41 → CMD11 → 0x85 = 0x01 |
| **0xF8** (16 bits) | la rutina de entrada en D3 (la escritura de 0xF8 de esa rutina), entrada en D3 (RTD3) | **0xEC**, solo si `RTD3: política de dispositivo nuevo{New,Old}Polling` ≠ 0 y el chip es de la clase 0xebe; si ambos son 0, escribe en su lugar 0x52 (bits 1:0) | Al pasar a D3 (30 s de reposo). Que el volcado muestre 0xF8 = 0xEC indica que el chip **ya entró en D3 alguna vez** con la política «polling antiguo»; en el arranque nadie lo escribe |
| **0xF0** | **ninguna escritura** (solo hay accesos a campos del contexto con ese desplazamiento, no a MMIO) | — | — |
| 0x52 | la rutina de ajuste inicial de 0xF1 (0x52 = 0x04, o 0x14 si el bit 1 de 0xF1 está puesto), después RTD3 (la rutina de entrada en D3) | el volcado muestra 0x10 | Linux deja 0x52 = 0x04: diferencia que aparecerá en el diff del volcado |

Conclusión sobre 0xF1 bit 1 [PROBABLE]: no es una opción de UHS ni de señalización. Su valor depende del mismo par de claves RTD3 (`NewDevUseNewPolling` /
`OldPolling`) que decide la escritura de 0xF8 = 0xEC al entrar en D3; es la **configuración de «RTD3 con polling antiguo»** del chip. No hay ninguna
relación temporal con ACMD41, CMD11 o 0x85 en el código. Que sea necesario para SDR104/SDR50 es **HIPÓTESIS** (la diferencia 0x07/0x05 es real, pero Windows
la escribe siempre, también con la tarjeta en 3,3 V). Como no hay otro momento en el que Windows escriba 0xF1, la prueba equivalente es poner el bit **en el
arranque (hw_init, antes de la primera inicialización de tarjeta)** y no alrededor de CMD11.

### 8.11 Registros que difieren en el diff Linux/Windows (log 164512): todas las escrituras de Windows

Búsqueda de **escrituras MMIO** a 0x50-0x57, 0x6C, 0x6E, 0x80, 0x82, 0xB4 y 0xB6 en el descompilado de `AmPeStorU.sys` (los accesos a esos desplazamientos
sobre estructuras de contexto, p. ej. en una rutina sobre estructuras de contexto o otra rutina sobre estructuras de contexto, se descartaron a mano). `uhs_win` = parámetro de Linux que lo replica (restaura al
descargar y al agotar `uhs_tries`; se vuelve a aplicar al quitar la tarjeta).

| Reg. | Windows lo escribe en | Valor / condición (claves) | Momento | ¿Qué dice el diff? | Réplica |
|---|---|---|---|---|---|
| **0x50** | nadie | — | — | iguales (0x20) | — |
| **0x51** | la rutina de LED (encendido/apagado) (`3` si el argumento ≠ 0, si no 0) y la rutina de LED (con argumento) (`(arg<<2)\|1`); los llaman el hilo del LED el hilo del LED y el arranque/reanudación la rutina de reanudación, y la rutina de entrada en D3 (a 0 en D3). Solo si `LED desactivado` = 0 y el chip es de la clase 0xee4 | `LED sin tarjeta` / `LED sin E/S` | Continuo (hilo del LED, según actividad), y arranque | Win 0x03, Linux 0x00 | `uhs_win` bit 4 (0x51 = 0x03). **[PROBABLE]** es el LED de actividad (el header de Linux ya lo llama «LED ctrl?»); sin relación eléctrica con UHS |
| **0x52** | **la rutina de ajuste inicial de 0xF1** (arranque y reanudación): `0x52 = 0x04`, o **`0x14`** si chip clase 0xebd+0xebe y `RTD3: política de dispositivo nuevo{New,Old}Polling` ≠ 0 (OldPolling = 1 por defecto: **sí**); si el chip es el 0x21 (0xeb9) lo pisa con 0 ó 0x10 según `control de apagado`. la rutina de ajuste inicial del PLL (`\|= 4`, solo variante A). la rutina de entrada en D3 en D3: bits 1:0 solo si ambos polling = 0 (con el valor por defecto escribe 0xF8 = 0xEC y **no** toca 0x52) | **0x14** en este equipo | Arranque/reanudación | Win 0x10, Linux 0x00 | Ver «Por qué 0x52 se lee 0x00» abajo. `uhs_win` bit 2 |
| **0x53** | **la rutina de latencia LTR** (arranque/reanudación, tras las latencias LTR, solo si `DevCtl2.LTR_EN` del dispositivo y `ajustes LTR...` ≠ por defecto) y la rutina de entrada en D3 (D3): **0x01** en variante B (0x10 en A) | — | Arranque, D3 | Win 0x00, Linux 0x10 (valor de reset del chip) | `uhs_win` bit 3. 0x01 parece un *disparador* que se borra solo (Windows lo lee a 0); Linux nunca lo escribe y deja el 0x10 de fábrica |
| **0x54 / 0x56** (16 bits; 0x55 y 0x57 son sus bytes altos) | la rutina de latencia LTR | **0x9008** (snoop) y **0x9005** (no-snoop) = (req<<15)\|(escala<<10)\|valor, y config PCIe 0x104 = 0x90059008 | Arranque/reanudación, solo si `LTR_EN` | Win 90xx, Linux 10xx (falta el bit «requerido», bit 15) | `uhs_win` bit 3. **[PROBABLE]** gestión de energía (LTR); sin relación con UHS |
| **0x6C / 0x6E** | la rutina de longitud de transferencia (la rutina de longitud de transferencia) y la rutina de longitud de transferencia de Memory Stick | longitud en bytes de la transferencia en curso (32 bits) | Por petición | Win 0x40 (64 B: última transferencia = bloque de 64 B), Linux 0x00020000 (128 KiB) | **Estado**, no configuración. Sin réplica |
| **0x80** | **nadie** (los «0x80» del descompilado son campos del contexto, comprobado en una rutina sobre estructuras de contexto y otra rutina sobre estructuras de contexto) | — | — | Win 0x28, Linux 0x20 | Registro de solo estado, no escribible por Windows; el bit 3 (0x08) solo lo tiene Windows en SDR104. **[HIPÓTESIS]** indicador de modo UHS/reloj de alta velocidad; sin réplica posible |
| **0x82** | la rutina de enumeración completa de la tarjeta SD: **0** al comenzar la inicialización (antes del encendido) y en la ruta de error; **0x20 solo tras ACMD6** (bus de 4 bits, con la tarjeta ya a 1,8 V); la rutina de bus de 8 bits (MMC): 0x10 (bus de 8 bits, solo MMC; no aplica); la rutina de restauración del contexto tras un reinicio: restaura la copia del contexto tras un reinicio | — | **No se escribe en el cambio a 1,8 V** | Win 0x20, Linux 0x00 | **Sin discrepancia**: el volcado de Linux se hizo con el bus aún en 1 bit (antes de ACMD6); Linux también escribe 0 mientras el núcleo no pide 4 bits. `set_ios` durante el cambio escribe 0x82 = 0 igual que el estado previo de Windows. **No hace falta ningún bit** |
| **0xB4 / 0xB6** (0xB4 es de 32 bits) | la rutina de máscara de interrupciones de Memory Stick (0x003D00FA), llamado desde la rutina de arranque de Memory Stick (arranque y camino de Memory Stick) / la rutina de máscara de interrupciones de Memory Stick (a 0) y la rutina de entrada en D3 (a 0) | máscara de interrupciones del lado **Memory Stick** | Arranque | Win 0x003D003A, Linux 0 | **No se replica**: no hay controlador de MS en Linux y habilitar sus interrupciones sin manejador puede dejar una IRQ compartida sin atender. [PROBABLE] sin relación con SD/UHS |

**Por qué 0x52 se lee 0x00 en Linux** (pregunta del usuario) [SEGURO el código, PROBABLE la semántica]: es un registro de **8 bits** (Windows lo escribe con `mov byte`). Windows escribe
**0x14** y lo lee de vuelta como **0x10**: el **bit 2 (0x04) no es de estado**, es un pulso que se borra solo. Linux (`chip_init B`) escribe 0x04 y lo lee como 0x00, el mismo
comportamiento. Lo que Linux no tiene es el **bit 4 (0x10)**: NOTAS 2.10 decía «0x52 = 0x04 (sin RTD3)» pero en la rutina real el 0x10 se suma cuando el chip es de la
clase 0xebd+0xebe y alguna de las claves `RTD3: política de dispositivo nuevo*Polling` es ≠ 0, que es el caso por defecto (OldPolling = 1). **Nada lo pisa después** en este equipo (la ruta de D3 con
el valor por defecto escribe 0xF8, no 0x52). Es el mismo grupo de opciones que el bit 1 de 0xF1 (§8.10): configuración de la política RTD3 «polling antiguo».

**Resumen**: de todas las diferencias, **ninguna es un registro de señalización de UHS**. Las únicas escrituras de Windows que Linux no hace son configuración de
energía/LED/Memory Stick (0x51, 0x52 bit 4, 0x53, 0x54/0x56, 0xB4). Lo que sí falta en el cambio a 1,8 V es el reloj (§8.9: 0x72 a 0 durante unos 40 ms en Linux, con
`uhs_diag` +20 ms; Windows ~2 ms), que se prueba con `uhs_win` bit 0.

### 8.12 Accesos de Windows a MMIO > 0xFF y al espacio de configuración PCI (¿hay un regulador de pads?)

Método: (a) descompilado, (b) **barrido del desensamblado completo de `.text`**: toda instrucción con operando de memoria `[reg+desp]`, 0x100 ≤ desp < 0x1000, donde `reg` se acaba de cargar
de `[contexto+0x28]` o `[contexto+0x8]` (los dos campos que guardan la base MMIO) en las 25 instrucciones anteriores, lecturas y escrituras. El BAR0 es de 4 KiB (`lspci`: size=4K) y la
base MMIO se obtiene con `MmapIoSpace`, así que 0x100-0xFFF es todo lo que Windows podría tocar. Cobertura: **PROBABLE** completa (un acceso con la base guardada en un registro más de 25
instrucciones antes se escaparía; el descompilado no muestra ninguno).

**Resultado [SEGURO para lo que aparece, PROBABLE para que no haya más]: las únicas escrituras de Windows a MMIO > 0xFF son las del PLL, y Windows no LEE nunca nada > 0xFF.**

| Reg. | Función | Valor | Condición | Momento |
|---|---|---|---|---|
| **0x1a5** (8) | la rutina de ajuste inicial del PLL | `0x03` si `SSC del PLL habilitado` ≠ 0 (INF = 1), si no `0x06` | solo si el chip es el 0x25 (flag 0x1008) | arranque y reanudación (antes de tocar la tarjeta) |
| **0x1a8** (16) | la rutina de ajuste inicial del PLL | `paso del contador del PLL` (INF 0x2de4) | ídem | ídem |
| **0x1a6** (16) | la rutina de selección del perfil de PLL 400/416 | perfil 400: 0x5e35 (def. 0x127c); perfil 416: `contador inicial del PLL (perfil 416)` (INF 0x6e98) | flag 0x1008; perfil por MHz (< 208 → 400, ≥ 208 → 416) | **en cada cambio de reloj** (la rutina «poner reloj de SD» → la rutina de programación del reloj de SD → la rutina de selección del perfil de PLL 400/416), justo antes de 0x88 y 0x72 |
| **0x1aa** (8) | la rutina de selección del perfil de PLL 400/416 | perfil 400: 0x40 (def. 0x1280); perfil 416: `selección SDM del PLL (perfil 416)` (INF 0x40) | ídem | ídem |

En el camino del cambio a 1,8 V (alrededor de `0x85 = 0x01`) Windows solo toca 0x1a6/0x1aa **después** de 0x83 = 0x80, dentro de la rutina «poner reloj de SD»(1): perfil 400 (0x5e35, 0x40). Es lo
que Linux hace con `uhs_win` bit 0. Para SDR50 (100 MHz) es el mismo perfil 400; para SDR104 el 416 (0x6e98/0x40). **No hay ningún registro > 0xFF candidato a regulador de pads ni a nada
relacionado con 1,8 V.** Por eso **no se añade ningún `uhs_win` bit 5**: no hay nada que replicar.

**Lectura de 0x100-0x1FF desde Linux:** Windows nunca lee esa zona, así que el análisis **no puede garantizar** que leerla sea inocua (no se conoce ningún FIFO ni registro que se borre al leer allí,
pero tampoco hay evidencia de lo contrario). Decisión: `uhs_diag` lee por defecto solo **0x1A0-0x1AF** (el bloque del PLL, que Windows escribe en cada cambio de reloj) y muestra el resto de 0x100-0x1FF
como `xx`; `uhs_diag=2` lee todo (bajo responsabilidad del que prueba). Valores esperables del bloque PLL tras el arranque de Linux: 0x1a5 = 0x03, 0x1a8/0x1a9 = e4/2d, 0x1a6/0x1a7 y 0x1aa según el
último reloj programado.

**Espacio de configuración PCI (no MMIO)** [SEGURO]: Windows lo escribe mediante IRP `IRP_MJ_PNP` + `IRP_MN_WRITE_CONFIG` (el acceso a la configuración PCI por IRP) o por los puertos 0xCF8/0xCFC (la rutina de latencia LTR, la lectura de configuración PCI por puertos 0xCF8/0xCFC, la escritura de configuración PCI por puertos,
rutas alternativas). **Ninguna escritura está en el camino de CMD11 ni en el de `set_clock` de SDR50/SDR104**; todas ocurren en arranque (la rutina de arranque), reanudación (la rutina de reanudación) o entrada/salida de D3
(la rutina de entrada en D3, la rutina de transición de D3 (salida)):

| Offset | Función | Valor | Para qué (PROBABLE) |
|---|---|---|---|
| 0x104 (32) | la rutina de latencia LTR | latencia LTR no-snoop/snoop = 0x90059008 | LTR (mismo grupo que MMIO 0x54/0x56, §8.11) |
| 0x10c / 0x110 / 0x114 (32) | la escritura de los registros de L1 Substates | `registros 0x0c/0x10/0x14 de L1 PM substates` (solo si ≠ 0xFFFFFFFF) | registros de L1 PM Substates |
| cap. L1SS + 8 (8 o 32) | la rutina de escritura del control de L1 Substates, llamado desde la rutina de ajuste de ASPM/L1 | habilitaciones L1.1/L1.2/ASPM según `PCI PM L1.x habilitado`, `ASPM L1.x habilitado`, `valor de L1.2 PM substates` | L1 Substates |
| byte en 0x110 (A) / 0x118 (B) | la rutina de ajuste de ASPM/L1 | lectura-modificación-lectura del byte de ASPM/L1.x | ASPM/L1 PM |
| capacidad (ctx+0x1100) + 0x14 (16) | la escritura de control en una capacidad PCI | `ctx+0x1106` | control de una capacidad PCI (MSI/PM; **HIPÓTESIS**) |
| 0x100.. (lecturas) | la lectura de capacidades extendidas (bloque de 256 bytes), la rutina de lectura de capacidades PCIe extendidas | recorrido de capacidades extendidas (id 0x1e = L1SS) | — |

Conclusión: **la hipótesis «regulador de pads en otro registro» no tiene respaldo en el driver de Windows**: Windows no escribe nada, antes ni durante el cambio a 1,8 V, que Linux (con `uhs_win` = 23 +
`uhs_f1`) no replique ya. Si el 1,8 V de los pads depende de algo más, no lo controla este driver (otra capa: BIOS/ACPI/firmware, otro estado previo de la tarjeta, o un comportamiento del propio
chip dependiente de un estado que Windows deja de pasada).

### 8.13 Resultado en hardware: SDR50 funciona; 0x84 no refleja las líneas a 1,8 V

**[SEGURO, medido]** Con `uhs=50 uhs_win=55` (la comprobación «líneas en alto» tras el cambio a 1,8 V ignorada) la Samsung EVO Select entra en **SDR50 a 1,8 V y 100 MHz**
(log `logs/20261219-202055.txt`):
- tuning CMD19: fases buenas `0xfff3` (buenas 0-1 y 4-15), tramo más largo 4-15, elegida **9** (`(4+15)>>1`);
- `bench.sh` 100 MB: **lectura 39,08 MB/s, escritura 32,46 MB/s** (High Speed 3,3 V: ~21/~17 MB/s); 3/3 sha256 correctos, 0 errores;
- lectura de 206 MB comparada con la copia con `diff` sin diferencias; `fsck` limpio.

Conclusión: **el cambio de tensión siempre funcionó** (CMD11, `0x83=0`, `0x85=0x01`, `0x83=0x80`, reloj). Lo que fallaba era nuestra comprobación: en este chip **la lectura de
0x84 (16 bits) a 1,8 V no refleja el estado de CMD/DAT0-3** (se queda en `0x01f0` aunque la tarjeta ya opere a 1,8 V y responda a CMD19, CMD18, CMD25). Es independiente del
reloj (bit 0), de la espera (`uhs_check_ms`), de 0xF1, 0x51, 0x52 y LTR (todo descartado en las pruebas previas, §8.9-§8.12).

**Qué comprueba Windows tras el cambio** (una rutina del driver): tras `0x83=0x80` y el reloj, espera 10 ms y exige `(0x84 & 0x800F) == 0x800F` (lectura de 16 bits); si no, devuelve error.
Es decir, Windows sí usa esa lectura, y en Windows (volcado SDR104, §8.10) lee `FF 81`. Por qué en Linux lee distinto **es una pregunta abierta [HIPÓTESIS]**: ¿lectura de 16 bits frente a dos de
8 bits?, ¿algún estado previo que Windows deja? Como no se puede replicar de forma fiable, **Linux ya no decide con 0x84 tras el cambio**: el núcleo valida con el tuning (CMD19, 16 fases)
y, si ninguna fase es buena, el fallback existente quita los caps UHS y la tarjeta vuelve a High Speed a 3,3 V. La comprobación «todo en bajo» tras CMD11 sí se mantiene (funciona).
`uhs_win` bit 6 (64) recupera la comprobación estricta de antes, solo para comparar; el bit 5 queda obsoleto (aceptado, ya es el comportamiento por defecto).

**SDR104** (`uhs=104`, experimental, sin probar en hardware): `MMC_CAP_UHS_SDR104` además de SDR12/25/50. Los valores ya los programa `set_clock` según §8.3: 208 MHz → `0x72=0x01B3`, `0x88=1`,
PLL 416 (`0x1a6=0x6e98`, `0x1aa=0x40`), pads `0x43/0x04/0x00`, `0x86` bits 7:6 = 11 (los pone `set_timing` con reloj > 25 MHz). El tuning es el mismo (16 fases, `0x69=0x0C`). Si el
tuning de SDR104 no halla fase buena se quita solo el cap SDR104 y el núcleo reinicia la tarjeta, que negocia SDR50; si también falla SDR50, el fallback habitual a High Speed.
Se vuelve a permitir SDR104 al quitar la tarjeta. Referencia de Windows con la misma tarjeta: 85 MB/s lectura, 76 MB/s escritura.

### 8.14 SDR104 validado en hardware y tabla de progreso

**[SEGURO, medido]** `uhs=104 use_dma=1 max_blk_count=2048`, **sin** `uhs_f1` ni bits de `uhs_win`, Samsung EVO Select U3, rama `uhs`:
- tuning `0xfe47`, fase elegida **12** (reproducible tras reinsertar la tarjeta; tras suspend/resume `0xfe4f`, también 12);
- `bench.sh` 100 MB × 6: lectura **60,0-61,5 MB/s**, escritura **46,0-46,4 MB/s**; 18/18 sha256 correctos; 0 errores del kernel;
- copia de 206 MB y `diff` idénticos; reinserción correcta; suspend/resume correctos (sigue en SDR104 a 1,8 V, lectura idéntica);
- SDR50 mínimo (solo `uhs=50`): 39 / 32 MB/s, también correcto.

Como `uhs_f1`, `uhs_aux18v` y los bits 2-5 de `uhs_win` no hicieron falta (ni 0 y 1), **se eliminaron** (quedan `uhs_win` bits 0, 1 y 6 como diagnóstico). Todo el análisis de §8.9-8.12 sobre
esos registros (0xF1, 0x51-0x57, LTR) sigue siendo válido como documentación de lo que hace Windows, pero **no es necesario para UHS**.

| Etapa | Modo | Lectura MB/s | Escritura MB/s | Notas |
|---|---|---|---|---|
| Driver original (PIO) | High Speed 50 MHz, 3,3 V | 1,35 | 3,76 | |
| alcor-fix 0.3 (`use_dma=1 max_blk_count=2048`) | High Speed 50 MHz, 3,3 V | 21,2 | 17,0 | DMA en lectura y escritura |
| + `uhs=50` | SDR50 100 MHz, 1,8 V | 39 | 32 | tuning 16 fases; 0x84 no se usa tras el cambio |
| + `uhs=104` | **SDR104 208 MHz, 1,8 V** | **60-61,5** | **46** | tuning `0xfe47`, fase 12 |
| Windows (referencia, misma tarjeta y equipo) | SDR104 | 83 | 74 | 85/76 en otra medición |

La diferencia restante con Windows (~27 % en lectura, ~38 % en escritura) no tiene todavía explicación; candidatos [HIPÓTESIS]: tamaño de petición/DMA (1 MiB frente a lo que usa Windows), tiempos entre
comandos, escritura por páginas con la IRQ de fin, y que Linux no usa la FIFO/doble búfer de la misma forma.

## 9. Dudas abiertas

- [NO CLARO] Qué valor de `REV` (MMIO 0x7f con función 0) da tu chip, y por tanto si es la variante A o la B. Todo el §1 depende de ello.
- [NO CLARO] La frecuencia real de las fuentes de reloj 0x00, 0x10, 0x20 y 0x30 en el 6625.
- [NO CLARO] El significado de los nibbles de PAD_DRIVE y de los bits bajos de CLK_DELAY (0x10, 0x20, 0x30).
- [NO CLARO] El significado del bit 4 de MMIO 0x0c (Linux solo conoce el bit 0 = DMA_ENABLE).
- [NO CLARO] El significado de MMIO 0x52, 0x53, 0x88, 0xf1 y 0x1a5 más allá de los valores que usa Windows.
- [NO CLARO] Si el 6625 admite el modo SDMA de estilo 6601 que usa Linux.
- [NO CLARO] El origen de `Mem-` en lspci_alcor.txt y de la CEMsk ya aplicada en el root port.
- [NO CLARO] Si «Card stuck being busy» sale de ACMD41 (SD) o de CMD1 (MMC). Hace falta el dmesg con `dyndbg` del núcleo MMC.

---

## 10. DMA de Windows: ADMA y contador de páginas con tramos contiguos

Resumen del comportamiento (descrito con mis palabras; los datos brutos del análisis no se publican). Niveles: **[SEGURO]** = visto directamente en el código de Windows; **[DEDUCIDO]** = consecuencia de lo anterior; **[NO CLARO]** / **[HIPÓTESIS]** como en el resto del documento. **Nada de esto está probado en el hardware**: el driver Linux de este repositorio sigue usando solo el modo por páginas (§4).

### 10.1 Tres modos de DMA, y cuál usa Windows en el 6625
El driver de Windows tiene dos banderas internas, «ADMA» y «contador de páginas». Ambas quedan **activas por defecto** cuando `CHIP` es 0x21 o 0x25, y el INF puede desactivarlas por separado. Si ADMA está activa, el contador de páginas se da por activo también.

| Modo | Banderas | Qué programa por petición | Longitud máxima del adaptador DMA | IRQ de DMA |
|---|---|---|---|---|
| **ADMA** (el de por defecto en el 6625) | ADMA + contador | MMIO 0x10 = dirección física de la tabla; **no** escribe MMIO 0x05 ni 0x00 | 16 MiB | solo `DATA_END` al final (más los errores) |
| **Contador de páginas con tramos** | solo contador | por cada tramo físicamente contiguo: MMIO 0x05 (16 bits) = nº de páginas del tramo, luego MMIO 0x00 = dirección del tramo | 16 MiB | `DMA_END` al acabar cada tramo, `DATA_END` al final |
| **Una página por vez** (el que usa Linux) | ninguna | MMIO 0x05 = 1 (al iniciar y tras cada reset), MMIO 0x00 = dirección de la página | 4 KiB | `DMA_END` por página |

[SEGURO] En los tres casos el adaptador DMA se declara como maestro de bus con direcciones de 32 bits. Con ADMA se pide «scatter/gather». [DEDUCIDO] Windows nunca usa el modo de una página en el 6625 salvo que el INF lo fuerce.

### 10.2 Modo ADMA
**Tabla.** Un único buffer de 0x1200 bytes (4608 B = **576 entradas** de 8 B), contiguo en memoria física, reservado una sola vez al cargar el driver y puesto a cero. [SEGURO] **No se limpia entre peticiones**: cada petición escribe solo las entradas que necesita desde el principio.

**Entrada de 8 bytes** (little endian) [SEGURO]:

| Palabra | Contenido |
|---|---|
| 0 | bits 15:0 = nº de páginas de 4 KiB que abarca el fragmento; bits 31:16 = **siempre 0** |
| 1 | dirección física del fragmento (32 bits bajos; el adaptador es de 32 bits) |

El nº de páginas es `ceil((dirección & 0xfff + longitud) / 4096)`: cuenta las páginas que **toca** el fragmento, no sus bytes. La dirección se escribe tal cual, **sin alinear** (el primer fragmento de un buffer puede empezar a mitad de página). Un fragmento es lo que el sistema operativo da como elemento de su lista scatter/gather: una tirada de memoria físicamente contigua. [DEDUCIDO] Los fragmentos intermedios son de páginas enteras (empiezan y acaban en frontera de página) y solo el primero y el último pueden ser parciales; el chip sabe dónde parar por la longitud total (ver «fin de la tabla»).

**No hay bit de «fin de tabla», ni de «válida», ni indicador de interrupción por entrada**: Windows deja los 16 bits altos de la primera palabra a 0 y no escribe nada más. [DEDUCIDO] Como la tabla no se borra entre peticiones y las entradas viejas siguen ahí, el chip **no** puede detenerse en una entrada vacía ni en el nº de entradas (que no se escribe en ningún registro): tiene que detenerse cuando ha movido los bytes de MMIO 0x6c (siguiente punto). [NO CLARO] Si el chip lee la tabla entera por adelantado o entrada a entrada, y qué pasa si 0x6c no coincide con la suma de los fragmentos.

**Registros y orden por petición con datos** [SEGURO salvo indicación]:
1. Antes de enviar el comando: construye la tabla y escribe **MMIO 0x10 = dirección física (32 bits) de la tabla**. Es la única escritura de registro de esta fase.
2. Al enviar el comando con datos: **MMIO 0x6c = bytes totales de la petición** (bloques × tamaño; **toda** la petición, hasta 16 MiB, no un bloque) y **MMIO 0x83 = 0x41** (lectura) o **0xC1** (escritura). En PIO escribe 0x6c como mucho 0x200 y 0x83 = 0x01/0x81; en comandos sin datos, 0x83 = 0x80.
3. Después, MMIO 0x23 (opcode | 0x40), MMIO 0x24 (argumento) y MMIO 0x81 (tipo de respuesta; §4).
4. Al terminar: devuelve la lista al sistema operativo (libera la tabla lógica; el buffer físico sigue reservado).

**Habilitación**: **MMIO 0x0c = 0x10** al iniciar el dispositivo y **otra vez tras cada reset** (MMIO 0x79, el reset de CMD o de DAT; también tras un error de datos). Es lo único que sabemos que activa el modo; nada más escribe 0x0c. [NO CLARO] Qué hace el bit 4 en detalle; la deducción de que es «ADMA activado» sale del orden (se escribe solo si ADMA está activa) y de que el modo de contador funciona sin él.

**Límites** [NO CLARO]: no hay en el driver una comprobación del nº de entradas contra 576; el tope viene de la longitud máxima de 16 MiB del adaptador y del tamaño máximo de petición que acepta la pila de almacenamiento. Una petición de 16 MiB repartida en páginas sueltas (4096 entradas) no cabría: en la práctica la memoria física suele estar muy fragmentada y las peticiones son más pequeñas.

### 10.3 Contador de páginas con tramos contiguos (sin ADMA)
[SEGURO] Cuando ADMA está desactivada pero el contador está activo, Windows pide al sistema operativo un «trozo» de memoria física contigua (hasta 16 MiB) y escribe:
- **MMIO 0x05 (16 bits) = nº de páginas que abarca el tramo** (misma cuenta que en ADMA),
- **MMIO 0x00 = dirección física del comienzo del tramo**,

sin tocar 0x0c. Con un tramo de N páginas hay **una sola IRQ `DMA_END` por tramo**. Si el sistema operativo no puede dar toda la petición contigua, al llegar `DMA_END` y quedar bytes por mover, Windows (fuera de la IRQ, en una rutina diferida) pide el tramo siguiente y vuelve a escribir 0x05 (solo si el nº de páginas cambia) y 0x00. 0x6c y 0x83 son los mismos que en ADMA (longitud **total** de la petición).

[DEDUCIDO] Esto es lo que Linux hace hoy con N = 1: nuestro driver escribe 0x05 = 1 y la dirección de cada página de 4 KiB, y recibe un `DMA_END` por página (≈25 600 por 100 MB). Con `max_blk_count=2048` cada petición son 256 páginas y 256 IRQ. **Nunca hemos probado N > 1**. Si el 6625 acepta N páginas contiguas, el nº de IRQ y de re-armados baja en proporción al tamaño de los tramos, sin escribir 0x0c.

### 10.4 Medir antes de cambiar nada
Con `dma_timing=1` (y `pio_stats=1`) el módulo acumula en `stat_tm_*` los tiempos de cada página, y `bench.sh` los resume por fase. Lo que separa:
- **armada → IRQ** de cada página (2..N): el tiempo que el motor está transfiriendo más la latencia de entrega de la IRQ. Se compara con el ideal a ese reloj: 4096 B / (reloj × 4 líneas / 8) = **39,4 µs por página a 208 MHz**, es decir 104 MB/s.
- **IRQ → página siguiente armada**: el tiempo del software (lectura de `INT_STATUS`, comprobaciones, escrituras de armado). **El chip está parado** durante este intervalo y durante la latencia de la IRQ.
- Primera página de cada petición (incluye la latencia de acceso de la tarjeta), último `DMA_END` → `DATA_END` (en escrituras, espera de la tarjeta), espera de busy de CMD12, CMD13 de consulta de estado y el hueco entre peticiones.

La latencia de entrega de la IRQ y el tiempo real de bus **no se pueden separar solo con software**: lo que se observa es su suma, y solo se puede acotar restando el ideal. Dato que sí se separa: lo que tarda en ir y volver una lectura de MMIO (la de `INT_STATUS`), que es el coste mínimo de cada acceso del re-armado.

### 10.5 Interrupciones y detección de errores en Windows
[SEGURO] Estado en MMIO 0x90, mismos bits que `AU6601_INT_*` de Linux.
- **Comando**: bit 0 (`CMD_END`) y errores 16-19; **datos**: `DATA_END` (bit 1), `DMA_END` (bit 3), buffer listo (bits 4 y 5), y errores de datos 20-22 (timeout, CRC, bit final).
- **Error de datos** (cualquiera de los bits 20-22): se anota el error, se termina la petición y se hace un **reset de DAT** (MMIO 0x79) seguido de la reescritura de 0x0c y, si procede, de 0x05.
- **ADMA**: no se programa ninguna IRQ por fragmento; la petición termina con `DATA_END` (y en lectura o escritura con error, con el bit de error).
- **Contador de páginas**: `DMA_END` con bytes pendientes → siguiente tramo; sin bytes pendientes → espera `DATA_END`.
- No he visto un temporizador propio de «sin progreso» para el DMA en el camino de datos [NO CLARO: puede haber uno general de la petición].

### 10.6 Por qué MMIO 0x0c = 0x10 produjo un TLP mal formado y un DPC
El log `130229` (`use_dma=2`, versión antigua) muestra que el primer CMD18 con DMA generó, con 0x0c = 0x10, una escritura de 128 bytes (32 palabras) hacia la dirección **0x76** (cabecera `0x40000020 0x020001ff 0x00000076`), que el puerto raíz clasificó como `MalfTLP` y disparó DPC.

Lo que hacía el driver entonces: escribía **0x0c = 0x10** (activar ADMA) y **a la vez** programaba el modo de contador (0x05 y 0x00) **sin tabla**: **MMIO 0x10 nunca se escribió**. Según §10.2, con 0x0c = 0x10 el chip deja de mirar 0x05/0x00 y busca el destino en una **tabla en memoria cuya dirección está en MMIO 0x10**. [HIPÓTESIS más probable] Con 0x10 sin programar (o con lo que hubiera de un reinicio), el chip leyó como «descriptor» lo que había en esa dirección y sacó de ahí una **dirección de destino absurda y no alineada a palabra (0x76, con los dos bits bajos distintos de cero)**; la escritura de 128 B hacia esa dirección salió con los bits reservados del campo de dirección a 1, y el puerto raíz la rechazó como mal formada (no era un fallo de la IOMMU: el TLP se descarta antes). Dos cosas no cuadran del todo y siguen abiertas: (a) qué dirección usó el chip para **leer** la tabla (no he revisado si ese log trae un fallo de la IOMMU por una lectura) y (b) si el valor 0x76 sale del contenido de un descriptor o de otro registro. Por eso **la conclusión práctica es la de §10.2: 0x0c = 0x10 solo puede escribirse junto con una tabla válida en MMIO 0x10, y entonces 0x05 y 0x00 no se usan**.

### 10.7 Dudas abiertas de este análisis
- [NO CLARO] Si el 6625 acepta N > 1 en MMIO 0x05 con 0x0c sin escribir (es lo que hace Windows si ADMA está desactivada, pero ese camino se activa con una clave del INF que no sabemos si se ha probado en este chip).
- [NO CLARO] Cómo sabe el chip dónde acaba la tabla ADMA (hipótesis: por la longitud de MMIO 0x6c), y qué hace si no coincide con la suma de las entradas.
- [NO CLARO] Si MMIO 0x6c admite más de 17 bits (en Linux funciona 0x1E000 con 240 bloques; Windows escribe hasta 16 MiB).
- [NO CLARO] Si hay un límite de entradas (576) o de tamaño de fragmento (65 535 páginas = 256 MiB) que el chip imponga.
- [NO CLARO] Cuántos bytes por segundo puede mover el motor con un solo armado largo: el límite de Windows (83/74 MB/s en SDR104) puede no estar en la IRQ sino en la tarjeta o el bus.

### 10.8 dma_mode=2 en el driver Linux (implementado, sin probar en hardware)

Qué se ha medido y qué se ha hecho con ello. Con `dma_timing` (SDR104, 100 MB, 2 pasadas, sha256 correcto), en modo de una página por IRQ:

| | Lectura | Escritura |
|---|---|---|
| Velocidad | 61,6 MB/s | 45 MB/s |
| Ciclo armada → IRQ | 41 µs/página (ideal 39,4) | 60 µs/página |
| Re-armado por software | 16 µs/página = 410 ms (24 % de la pared) | 15,6 µs/página = 400 ms (17 %) |
| Huecos entre peticiones | 3,4 ms por MiB = 346 ms (20 %) | muy variables (24 a 672 ms) |
| Espera de busy de CMD12 | — | 2,5-2,9 ms por petición |
| Con re-armado 0 | 99,8 MB/s en régimen | — |

Conclusión: en lectura el bus ya va casi al ideal y lo que sobra es el re-armado por página; en escritura el ciclo es 20 µs más lento que el ideal (la tarjeta), así que los tramos ayudarán menos.

**Qué hace `dma_mode=2`**: en lugar de armar cada página de 4 KiB, arma de una vez un **tramo** de hasta N páginas contiguas en el espacio de direcciones de DMA: MMIO 0x05 (16 bits) = N y luego MMIO 0x00 = dirección del tramo, como describe §10.3. Hay una IRQ `DMA_END` por tramo. **No se escribe MMIO 0x0c.** Es el comportamiento de Windows cuando ADMA está desactivada; no está comprobado que el 6625 lo acepte con N > 1.

- **Anchura de 0x05 y tope**: 0x05 se escribe y se lee con 16 bits, pero el máximo que usa Windows por tramo es 16 MiB = 4096 páginas; el driver nunca pide más de 4096 páginas (ni más que la petición: con `max_blk_count=2048`, 256 páginas). Si 0x05 fuese de 8 bits, 256 **no** cabría: lo comprueba la lectura de vuelta del contador (siguiente punto).
- **Parámetros** (todos con el comportamiento de siempre por defecto): `dma_mode` (0 = una página por IRQ; 2 = tramos; 1 reservado para ADMA), `dma_seg_max_pages` (tope de páginas por tramo; por defecto 1, es decir, idéntico al modo 0) y `dma_mode2_writes` (por defecto 0: con tramos solo se leen; las escrituras siguen de una página en una).
- **Condiciones**: solo con IOMMU en traducción (dominio DMA o DMA-FQ), familia 6625 y `use_dma != 0`. `dma_sin_iommu=1` **no** habilita el modo 2.
- **Segmentos**: el IOMMU puede fusionar las páginas de una petición (todas con IOVA contigua) en un segmento DMA largo; en modo 2 se permite hasta una petición entera por segmento y el driver lo **parte en tramos** de como mucho `dma_seg_max_pages`. Cada segmento debe tener dirección y longitud múltiplos de 4 KiB y caber por debajo de 4 GiB, y la suma debe ser exactamente la petición; si no, **esa petición va por PIO** (no se puede rehacer el mapeo sin fusión). Con `dma_mode=0` también se aceptan segmentos fusionados, pero siempre en tramos de una página.
- **Comprobaciones en cada tramo**: tras escribir 0x05 se lee de vuelta y debe valer lo escrito; en cada `DMA_END` el puntero vivo (MMIO 0x00) debe ser inicio del tramo + N × 4096 (hipótesis a verificar: con una página ya se cumple, con N > 1 no se sabe). En peticiones con tramos de más de una página **cualquier discrepancia aborta la petición con -EIO** (aunque `dma_ptr_strict` esté a 0), y también un error de la petición de cualquier tipo, o que el chip termine antes de lo armado. Tras la primera anomalía **todo el resto de la sesión (hasta recargar el módulo) va en modo 0**, con un `dev_err` (`alcor-fix: dma_mode=2: anomalia (...)`). Si es el primer tramo de la petición, esa petición se repite por PIO.
- **Estadísticas** (`pio_stats` o `dma_timing`): tramos armados, segmentos DMA mapeados por petición y su longitud (histograma 1, 2-3, 4-15, 16-63, 64-255, ≥256 páginas), IRQ `DMA_END` por petición, y el ciclo armada → IRQ y el re-armado **normalizados por página** (`bench.sh` los muestra).

**Fusión de segmentos en el IOMMU (núcleo 7.3).** El IOMMU reserva una sola zona de IOVA para todas las páginas de la petición y después `__finalise_sg()` decide cuántos segmentos DMA salen: concatena una página con el segmento anterior solo si empieza en frontera de página de IOVA, no cae en una frontera de `dma_get_seg_boundary()` del dispositivo y el segmento resultante no pasa de `dma_get_max_seg_size()`. Ambos límites son del **dispositivo con el que se llama a `dma_map_sg`**: aquí el PCI (que tiene `dma_parms`, 64 KiB por defecto), no el hijo de plataforma. El driver los fija en 4 KiB en modo 0 (por eso no fusiona: es a propósito) y, solo con `dma_mode=2`, en `max_blk_count × 512` (1 MiB con 2048) con frontera de 4 GiB (`0xffffffff`). Del lado del bloque, `mmc->max_seg_size` (que el núcleo copia al mismo límite del PCI) vale 4 KiB en modo 0 y 1 MiB en modo 2. La zona de IOVA se reserva alineada a su tamaño redondeado a potencia de 2 y por debajo de la máscara de 32 bits (`dma_set_mask_and_coherent` con 0xffffffff), así que un segmento nunca cruza 4 GiB. De Windows no hay ningún límite de frontera: el adaptador DMA se declara solo con direcciones de 32 bits y longitud máxima de 16 MiB, y sus tramos contiguos cruzan fronteras de 64 KiB sin restricción visible; el único límite que se aplica es 4 GiB y 4096 páginas por tramo. [NO CLARO] que el chip no tenga una frontera propia mayor de 4 KiB: lo dirá la escalera.

**Corrección tras el escalón 1 (el límite del probe se pisaba).** Con `dma_mode=2` y el límite fijado solo al iniciar, el IOMMU seguía sin fusionar (256 segmentos de una página, aunque el `dmesg` confirmaba 1 MiB). Causa, en el código del núcleo: (1) al crear el dispositivo hijo de plataforma, el núcleo MFD le **comparte el `dma_parms` del PCI** (`pdev->dev.dma_parms = parent->dma_parms`), de modo que fijar el límite en el hijo o en el PCI es lo mismo; (2) al crear la cola de la tarjeta, `mmc_init_queue()` llama a `dma_set_max_seg_size(mmc_dev(host), <máximo de segmento de la cola>)`, que es `mmc->max_seg_size` = 4 KiB, **después** del probe. El valor del probe quedaba sustituido por 4 KiB antes de la primera petición. Arreglo (primera versión): volver a fijar el límite antes de cada `dma_map_sg`. **Versión definitiva:** con `dma_mode=2`, `mmc->max_seg_size = max_blk_count × 512` (1 MiB); es ese mismo valor el que el núcleo MMC copia al límite del PCI al crear la cola, así que ya no se pisa. Con `dma_mode=0` sigue en 4 KiB. Como el bloque puede unir ahora páginas físicamente contiguas, en modo 2 `pre_req` acepta segmentos de entrada de longitud múltiplo de 4 KiB (y desplazamiento 0), no solo de una página; el resto de comprobaciones (alineación de dirección y longitud a 4 KiB, 32 bits, suma exacta) no cambian. `dma_map_dbg=N` imprime, para las N primeras peticiones, los `nents` de entrada, el valor devuelto por `dma_map_sg`, el límite que vio el IOMMU y los 4 primeros pares (dirección, longitud).

### 10.9 Resultado de la escalera de lectura de `dma_mode=2` (SDR104, 100 MB, sha256 correcto en todos los escalones)

Sin errores de E/S, de contador ni de puntero, sin AER/DPC ni fallos del IOMMU y sin reinicios del chip en ningún escalón. `bench` medía la lectura con `dd | sha256sum`.

| `dma_seg_max_pages` | Lectura (con hash) | Chip, por página (armada → IRQ) |
|---|---|---|
| 1 (como el modo 0) | 61,5 MB/s | 41 µs |
| 2 | 65 MB/s | 45 µs |
| 4 | 53 MB/s | 62 µs |
| 16 | 64 MB/s | 53 µs |
| 64 | 70,6 MB/s | 48 µs |
| 256 (1 IRQ por MiB) | 73,5 MB/s | 46 µs |

Con 256: una IRQ `DMA_END` por MiB, re-armado por software ≈ 0 ms en los 100 MB, **1186 ms de chip por 100 MB (≈ 88 MB/s)** y huecos entre peticiones de 220-380 ms.

**Interpretación** (lo medido está en la tabla; lo demás son hipótesis y se marcan):
- **La mejora viene de quitar re-armados**: con una página por armado, el chip está parado 16 µs por página (re-armado + latencia de la IRQ); con tramos largos esa parada casi desaparece. Con 256 páginas por tramo, la lectura del bus ya no está limitada por el software.
- **«Chip por página» no es el mismo concepto en todos los escalones.** Con una página por armado, el tiempo armada → IRQ (41 µs) se mide con parones entre páginas (el re-armado va aparte); con tramos largos (46 µs) es el flujo continuo. [HIPÓTESIS] Con parones, la tarjeta sigue enviando datos a la memoria interna del chip mientras se re-arma, y esa parte ya no cuenta en la siguiente medida; el flujo continuo muestra el coste real: 46 µs = 89 MB/s, un 85 % del ideal de 39,4 µs (104 MB/s), lo que parece el límite de la tarjeta y del protocolo (CRC y pausas entre bloques).
- **La caída en N=4 (53 MB/s, 62 µs por página)** no es monótona y no la explico. Es un solo experimento por escalón. [NO CLARO] Antes de nada, repetirlo varias veces y probar también N=3, 5, 8 y 32 para ver si es ruido, un efecto de la tarjeta con ráfagas de 16 KiB o algo del ritmo de IRQ/IOMMU con tramos pequeños. No hay motivo para elegir N=4 en ningún caso (el valor práctico es 256).
- **Las lecturas MMIO son más lentas con DMA en curso** (se ve en el tiempo de ida y vuelta de la lectura de `INT_STATUS` con `dma_timing`). [HIPÓTESIS] La respuesta a una lectura sale del dispositivo por el mismo camino que sus escrituras de DMA (datos hacia la memoria) y, por las reglas de orden de PCIe, no puede adelantarlas: la lectura espera a que se vacíe lo que el chip tiene en vuelo. Es otro motivo para reducir el nº de re-armados: cada uno hace varias lecturas (estado, contador, puntero).
- **Los huecos de 220-380 ms no son del driver, son del método de medida.** `dd bs=4M | sha256sum` no solapa lectura y hash: `dd` no empieza la lectura siguiente hasta que el hash ha consumido la anterior. En esta CPU (sin extensiones SHA) `sha256sum` de 100 MiB tarda **217 ms**, que es justo el hueco. Descontándolo, la lectura de N=256 sale a ≈ 86-88 MB/s, el mismo orden que lo que hace el chip y que los 83 MB/s de Windows (si esa cifra se midió sin hash). `bench.sh` y `dma2_lectura.sh` imprimen ahora el coste del hash y la lectura sin él.
- **En escrituras** los huecos tienen otra fuente: el núcleo MMC consulta el estado con CMD13 tras cada petición hasta que la tarjeta acaba de programar, y esa espera varía mucho (de decenas de ms a cientos): ver `tm_c13_*` y la espera de busy de CMD12 en `dma_timing`. Los tramos largos no la reducen.

### 10.10 Resultados con el módulo definitivo de `dma_mode=2` (`mmc->max_seg_size`), SDR104, tramos de 256 páginas

Mismas condiciones (Samsung EVO Select U3, 100 MB, sha256 correcto en todo, 0 EIO / contador / puntero, journal y vigilante limpios, 0 reinicios del chip). **Método principal: `fio`** (O_DIRECT, bloque de 1 MiB, sin hash, sobre un fichero propio): mide la tarjeta y el camino de DMA sin que el hash ni `dd` se sumen al tiempo. `dd | sha256sum` (el método de `bench.sh` hasta ahora) serializa lectura y hash: en esta CPU el hash de 100 MiB cuesta ≈ 217 ms, que se suman a la pared (ver §10.9); por eso las cifras de lectura de `bench.sh` (60-61,5 MB/s con `dma_mode=0`) **no son comparables** con las de `fio` y subestiman la lectura real. Con `dma_mode=0` aún no hay una medida con `fio`.

**Lectura** (`dma_mode=2`, `dma_seg_max_pages=256`):

| Método | MB/s |
|---|---|
| `dma2_lectura.sh`, `dd iflag=direct` a `/dev/null` (sin hash) | 87,3 |
| `fio` O_DIRECT, bs = 1 MiB, cola 1 | 86,9 |
| `fio` O_DIRECT, bs = 1 MiB, cola 8 | 88,6 |
| `dd \| sha256sum` (como `bench.sh`; incluye ≈ 217 ms de hash) | 73,5 |
| Windows, CrystalDiskMark (la variante concreta, Q1 o Q8, no se anotó) | 83 |

Cola 1 ≈ cola 8: los huecos entre peticiones del driver y del núcleo ya no limitan la lectura; está en el límite del bus y la tarjeta (≈ 85 % del ideal de 104 MB/s).

**Escritura** (`dma_mode2_writes=1`, `REMOUNT=1`, verificada tras desmontar y volver a montar):

| `dma_seg_max_pages` | `dma2_escritura.sh` (MB/s) |
|---|---|
| modo 0 (referencia anterior, `bench.sh`) | 45-46 |
| 2 | 43,8 |
| 16 | 57,3 |
| 256 | 59,7 |

Con 256: `fio` cola 1 = 61,7 MB/s y cola 8 = 62,3 MB/s. Windows: 74 MB/s. Con 256 el re-armado por software vale 0 y la espera de busy de CMD12 ≈ 2,9 ms por petición (≈ 290 ms por 100 MB de 1756 ms de pared). Con 2 páginas por tramo la escritura va **peor** que el modo 0 (43,8 frente a 45-46): un único experimento, [NO CLARO] si es ruido; no hay motivo para usar valores pequeños.

**Interpretación**
- La **lectura** ya iguala o supera a Windows en esta tarjeta (87-89 frente a 83), con la salvedad de que no sabemos con qué cola ni con qué tamaño de bloque se midió esa cifra.
- La **escritura** está ≈ 17 % por debajo de Windows (60-62 frente a 74) y **ya no depende del driver de DMA**: `fio` con cola 8 da lo mismo que con cola 1, y el re-armado es 0. Lo que queda es de la tarjeta y de la secuencia de comandos. El candidato visible es CMD12: cada petición de 1 MiB termina con un CMD12 cuya espera de busy suma ≈ 290 ms por 100 MB; la diferencia con Windows en esos 100 MB es ≈ 340 ms (1756 ms frente a ≈ 1420 ms). [HIPÓTESIS] Windows evita parte de esa espera (peticiones más largas, CMD23 o ambas): ver `docs/plan-cmd23-peticiones.md`.
- **Error de la cuenta de huecos en escritura (corregido en la medición):** el informe daba huecos de 625 ms con una pared de 1756 ms que no cuadraba. Causa: el «hueco» de la primera petición de una fase se mide desde la última petición de datos **anterior** (si pasó menos de 1 s), y entre la fase anterior y la escritura el script generaba 100 MiB aleatorios y su hash (≈ 0,5 s), tiempo que no pertenece a la fase. Eso explica casi todo el hueco. Ahora se hace una petición de 1 MiB justo antes de la instantánea y el informe imprime «cuenta: peticiones + huecos frente a pared». [HIPÓTESIS] El mismo efecto explica los huecos de escritura de 24 y 672 ms de la primera medida (§10.8) y parte de los huecos de lectura de `bench.sh` (que generaba y hasheaba antes de escribir). Falta repetir una escritura con el script corregido para confirmarlo.

### 10.11 Resultado final con el módulo 0.5 instalado (2026-12-20)

`fio` (O_DIRECT, bloques de 1 MiB, cola 1), SDR104, Samsung EVO Select U3, tras instalar la 0.5 por DKMS y reiniciar (`dma_mode=2`, 256 páginas por tramo, `dma_mode2_writes=1`):

| | Lectura | Escritura |
|---|---|---|
| `dma_mode=0` (una página por interrupción) | 70,5 MB/s | ~45 MB/s |
| `dma_mode=2`, 256 páginas por tramo | 86,8 MB/s | 62,8 MB/s |
| Windows (una sola captura de CrystalDiskMark; perfil y cola no anotados) | 83 MB/s | 74 MB/s |

La comparación de lectura que faltaba en §10.10 (`dma_mode=0` con `fio`) cierra la cuenta: la mejora de `dma_mode=2` en lectura es ≈ 23 % (70,5 → 86,8), no la diferencia entre 60 y 87 que sugerían las cifras de `bench.sh` con hash. La escritura mejora ≈ 40 %. Estabilidad (`dma2_estabilidad.sh`: copia y 1 GiB con remontado, reinserción, suspender/reanudar) correcta, y verificados en hardware los arreglos del falso positivo de anomalía y de `probar.sh`.

### 10.12 Qué limita hoy el tamaño de una petición y qué se cambia en la rama `0.6-exp` (no publicada)

Objetivo: menos peticiones por MB en escritura, porque cada una termina con un CMD12 cuya espera de busy vale ≈ 3,3 ms (102 CMD12 = 339 ms, el 19 % de la pared en 100 MB con peticiones de 1 MiB).

**Cadena de límites, de arriba abajo** (todo medido en el código de 7.3 y en el driver):

| Límite | Valor hoy | Qué lo fija | ¿Hay que cambiarlo? |
|---|---|---|---|
| Bloques por petición (`mmc->max_blk_count`) | 2048 (1 MiB) como máximo; def. 240 | `ALCOR_BLK_COUNT_MAX`: una **decisión del driver**, no un límite medido del chip | Sí, con `dma_mode=2`: hasta 8192 (4 MiB) |
| `mmc->max_req_size` | `max_blk_count` × 512 | derivado | derivado |
| `max_hw_sectors` del bloque | `min(max_blk_count, max_req_size / 512)` | `mmc_init_queue()` | derivado |
| `max_sectors` por defecto del bloque | `min(max_hw_sectors, 4 MiB)` (`BLK_DEF_MAX_SECTORS_CAP`) | bloque | **No hace falta tocarlo**: 4 MiB es justo el nuevo tope. Con más habría que usar `max_sectors_kb` (root) |
| `mmc->max_segs` | `max(64, max_blk_count / 8)` = 1024 con 8192 | driver | derivado (cabe en 16 bits) |
| Segmento máximo (`mmc->max_seg_size` y `dma_parms` del PCI) | `max_blk_count` × 512 con `dma_mode=2` | driver (el núcleo MMC copia el valor al PCI al crear la cola) | derivado: 4 MiB; el IOMMU funde las páginas en un segmento; frontera 4 GiB |
| Páginas por tramo (MMIO 0x05) | `dma_seg_max_pages`, tope duro 4096 (16 MiB) | contador de 16 bits (65535) y lo que usa Windows | no; 1024 páginas = 4 MiB caben |
| Longitud total de la petición (MMIO 0x6c) | probado hasta 1 MiB = 21 bits; Windows escribe hasta 16 MiB (por la longitud máxima del adaptador DMA, no se ha visto un valor real) | chip | **[NO CLARO]** si admite 2 y 4 MiB: lo dirá la escalera |
| Watchdog de DMA | 1 s (lectura) y 3 s (escritura) sin progreso | driver | Sí: con tramos largos se le suma 1 ms (lectura) o 4 ms (escritura) por página del tramo; con una página por IRQ no cambia |

Si 0x6c tuviera solo 21 bits, una petición de 2 MiB programaría 0 bytes: el chip terminaría sin mover datos, el driver vería segmentos sin armar al fin de datos, devolvería `-EIO` y pasaría a modo 0 (la escalera empieza por **lecturas**, que no pueden dañar datos). Una escritura truncada deja datos incompletos en la tarjeta, pero el núcleo reintenta la petición entera.

**Cambios (rama `v0.6-exp`):** con `dma_mode=2`, `max_blk_count` admite hasta 8192 (con `dma_mode=0` sigue el tope de 2048 y se avisa); `mmc->max_seg_size`, `max_segs` y los límites DMA del PCI siguen a `max_blk_count`; si `dma_mode=2` no se puede activar el tope vuelve a 2048; si `dma_seg_max_pages` es menor que las páginas de la petición se arman **varios tramos por petición** (ya era así: p. ej. 4 MiB con 256 páginas por tramo = 4 tramos). Versión `alcor-fix-0.6-exp`. La 0.5 publicada y su paquete DKMS no se tocan.

**Resultados en hardware (2026-12-20, `alcor-fix-0.6`)** — todo con sha256 correcto, 0 EIO / contador / puntero, 0 reinicios del chip y el vigilante en silencio:
- **0x6c admite 4 MiB** (y 0x05 = 1024 páginas): la incógnita de la tabla queda resuelta hasta 4 MiB; más allá sigue sin probarse.
- Lecturas A1-A4 (`max_blk_count`/`dma_seg_max_pages` = 4096/256, 4096/512, 8192/256, 8192/1024): **87,9-89,5 MB/s** (`dma2_lectura.sh`, sin hash). `fio` bs=4M, cola 8: 93,0 MB/s. El tamaño del tramo no importa para la lectura: está en el límite del bus y la tarjeta.
- Escritura 8192/1024 con REMOUNT (`dma2_escritura.sh`): **72,5 MB/s**; `fio` bs=4M: **74,8 MB/s** (cola 1) y **75,5 MB/s** (cola 8).
- **CMD12:** 27 × 3,0 ms = 82 ms por 100 MB, frente a 102 × 3,3 ms = 339 ms con peticiones de 1 MiB: la espera por CMD12 **no crece** con el tamaño de la petición (era la hipótesis a contrastar) y se cumple lo previsto: ≈ 250 ms menos por 100 MB.
- **Comparación con Windows (74 / 83):** CrystalDiskMark usa bloques de 1 MiB; con `fio` bs=1M y O_DIRECT el núcleo manda peticiones de 1 MiB y la escritura será menor que la de bs=4M (≈ las cifras de la 0.5), así que **el 74,8 con bs=4M no es una comparación directa**. Medir con bs=1M es lo justo para comparar con esa cifra de Windows.
- Estabilidad: copia de 57 ficheros + 1 GiB con remontado y `diff` limpio, reinserción de la tarjeta y suspender/reanudar correctos.
- Observación: en el arranque aparecen 9 mensajes `AER: Correctable Error` del puerto raíz 00:1b.0 (el del lector) a los 2,5 s, antes de cargar el módulo y sin relación con las pruebas; `dma2_comun.sh` los cuenta como alertas si caen dentro de la ventana de una prueba.

## 11. DMA sin IOMMU de traducción: bufer intermedio (`dma_bounce`, rama `0.7-exp`, no publicada)

### 11.1 Qué exige hoy el driver (0.6)
Al cargar, con `use_dma != 0` el driver pregunta al dominio IOMMU de `0000:02:00.0`: solo si es de **traducción** (`DMA` o `DMA-FQ`) permite el DMA. Con dominio `identity` (`iommu=pt`), sin IOMMU (`intel_iommu=off`) o sin grupo, fuerza `use_dma=0` (PIO) salvo `dma_sin_iommu=1`, que lo permite «bajo tu responsabilidad». `dma_mode=2` exige además la traducción y **`dma_sin_iommu` no lo habilita**. `probar.sh` aborta si no hay grupo IOMMU o no es de traducción.

### 11.2 Por qué se puso y qué sigue vigente
Los motivos del principio eran de seguridad: el chip es un maestro de bus que escribe donde le diga el registro de dirección (MMIO 0x00). Con la IOMMU, una dirección equivocada se queda en un fallo registrado en vez de escribir en RAM. Estado de cada motivo con lo medido hasta la 0.6:

| Motivo | Estado |
|---|---|
| Se desconocía si el chip movía más datos de los armados o iba a una dirección distinta de la programada | **Ya no vigente en condiciones normales.** En todas las escaleras (lectura y escritura, de 1 a 1024 páginas por tramo, 1 a 4 MiB por petición, estabilidad con copia + 1 GiB, reinserción y suspender) `dma_ptr_mismatch = 0`, `dma_cnt_mismatch = 0`, `dma_eio = 0`, 0 fallbacks, y ningún fallo de DMAR/IOMMU en el journal: las direcciones que el chip tocó estuvieron siempre dentro de lo mapeado. Cada tramo se relee (contador y puntero) y el fin de datos se contrasta con lo armado |
| Programar el contador de páginas sin haber escrito antes la dirección (hipótesis del MalfTLP con MMIO 0x0C = 0x10, NOTAS §10.7) | **Resuelto en el driver**: 0x0C nunca se escribe; la dirección se escribe y se relee antes de arrancar cada tramo |
| Direcciones por encima de 4 GiB (el chip solo direcciona 32 bits) | **Resuelto sin IOMMU** con un bufer reservado con `GFP_DMA32` y comprobado (`dirección + tamaño ≤ 4 GiB`) |
| Páginas dispersas: el chip solo recibe una dirección por tramo, hay que fundir páginas | **Ya no importa** con el bufer: el chip ve un único segmento contiguo |
| **Estado del chip tras un error, un reset, la extracción de la tarjeta o un fallo de suspensión** (un registro de dirección que conserve un valor antiguo y un motor que escriba tarde en una página que ya no es nuestra) | **Vigente sin IOMMU y sin bufer**; **mitigado con el bufer**: todas las direcciones que el driver ha programado están dentro de un único bufer propio y permanente, así que un DMA tardío o duplicado cae, como mucho, dentro de ese bufer (corrompe la petición en curso, que se detecta con el sha256 y se reintenta), no en una página arbitraria del sistema |
| **Una dirección que el chip use SIN que el driver la haya programado** (valor de reset, bug del chip, un registro que el driver no conoce) | **Vigente y NO mitigable sin IOMMU.** El bufer no puede impedir una escritura a una dirección que el driver no le dio al chip; solo la IOMMU lo convierte en un fallo registrado. No se ha visto nunca con la 0.6 (con IOMMU habría salido en el journal), pero **no hay medida sin IOMMU** de que no pase |

Conclusión del análisis: el motivo «no sabemos si el driver programa direcciones correctas» ya no se sostiene; el motivo «un chip que escriba donde no se le ha dicho» sigue sin poder descartarse sin IOMMU. Por eso el bufer **sustituye** al camino «DMA directo a páginas del bloque sin IOMMU» (que sigue prohibido salvo `dma_sin_iommu=1`) pero **no es equivalente** a tener IOMMU: se documenta como un modo con menos protección, se prueba por escalones y empieza por lo ya medido con la red de seguridad de la IOMMU puesta (`dma_bounce=1`).

### 11.3 Diseño (sigue el patrón de `sdhci_allocate_bounce_buffer()` del árbol 7.3)
- **Un bufer contiguo reservado una vez** al cargar el módulo (no por petición): `alloc_pages(GFP_KERNEL | GFP_DMA32 | __GFP_NOWARN | __GFP_NORETRY)` y `dma_map_single(..., DMA_BIDIRECTIONAL)`, como sdhci; se comprueba el error del mapeo, la alineación a 4 KiB y que `dirección + tamaño ≤ 4 GiB`. Tamaño: lo que dé `max_blk_count × 512` (hasta 4 MiB con `dma_mode=2`); si no hay memoria contigua, **1 MiB**; si tampoco, **sin bufer**. Con un bufer menor que la petición pedida, `max_blk_count` baja a lo que cabe. Se libera al descargar (acción `devm`).
- **Escritura**: en `alcor_request()` (contexto de proceso, antes de enviar CMD25): `dma_sync_single_for_cpu` → `sg_copy_to_buffer` → `dma_sync_single_for_device`. **Lectura**: al terminar el DMA sin errores, `alcor_request_complete()` no completa en la IRQ: encola un trabajo que hace `dma_sync_single_for_cpu` → `sg_copy_from_buffer` a las páginas del bloque y solo entonces completa la petición (no se copian megabytes en la IRQ; sdhci hace lo mismo al terminar). Con error no se copia nada.
- `pre_req()` no mapea nada en este modo (el bufer es único: la petición siguiente no puede preparar nada mientras la anterior lo usa; sdhci lo evita igual). El `dma_map_sg` por petición desaparece, y con él la dependencia de que el IOMMU funda páginas.
- El chip recibe **un solo segmento** (`bounce_addr`, longitud de la petición): con `dma_mode=2`, tramos de `dma_seg_max_pages` páginas contiguas; con `dma_mode=0`, una página por IRQ, como siempre. Todas las comprobaciones (puntero, contador, fin anticipado, anomalía → modo 0) siguen igual.
- **Lo que no es elegible va por PIO**, nunca por DMA directo: peticiones que no son CMD18/CMD25, de menos de 4 KiB, no múltiplos de 4 KiB, `blksz` no múltiplo de 4, o mayores que el bufer (contador `stat_bnc_pio`). Si `dma_bounce` está activo pero el bufer no se pudo reservar: **sin IOMMU de traducción → `use_dma=0`** (salvo `dma_sin_iommu=1`, que da el camino directo de siempre); con IOMMU de traducción → el camino de la 0.6.
- El fallback a PIO a mitad de una petición con bufer anula la copia de salida (PIO escribe directamente en las páginas del bloque).

### 11.4 Parámetro `dma_bounce` (0444)
| Valor | Efecto |
|---|---|
| **0** (defecto) | Sin bufer. **Idéntico a la 0.6** (con IOMMU de traducción todo igual; sin ella, `use_dma=0`) |
| 1 | Siempre por el bufer, **también con IOMMU en traducción** (para probar con la red de seguridad de la IOMMU activa) |
| 2 | Automático: por el bufer **solo si no hay IOMMU de traducción**; con IOMMU, como la 0.6 |

Exige `use_dma=1` (con `use_dma=2` se ignora con aviso). Combina con `dma_mode=0` y con `dma_mode=2` (sin IOMMU, `dma_mode=2` pasa a permitirse **solo con bufer**).

### 11.5 Coste y estadísticas
Cada petición añade una copia de memoria: de las páginas del bloque al bufer (escritura) o al revés (lectura), no solapada con el DMA. [HIPÓTESIS] Con ≈ 4 GB/s de copia son ≈ 0,25 ms por MiB, ≈ 2-3 % de lo que tarda la tarjeta a 90 MB/s (≈ 11 ms por MiB), y en lectura la copia de salida bloquea la petición siguiente. Se mide: `stat_bnc_reqs`, `stat_bnc_bytes`, `stat_bnc_ns`, `stat_bnc_pio`; `bench.sh` y `dma2_*.sh` imprimen «bounce: N peticiones, X MiB copiados en Y ms (Z ms por MiB; W % de la pared), K no elegibles → PIO».

### 11.6 Resultado en hardware (2026-12-20)
Verificado con sha256 correcto, 0 `EIO`, 0 `contador!=escrito`, 0 `puntero!=esperado` y 0 alertas del vigilante ni de `dma2_comun.sh`:

| Fase | IOMMU | Lectura | Escritura (REMOUNT) | `fio` bs=4M | Copia |
|---|---|---|---|---|---|
| 0.6 de referencia | traducción (`intel_iommu=on`), sin bufer | 88-93 MB/s | 72,5 | 74,8 (Q1) | — |
| A: `dma_bounce=1` | traducción | 88,5 | 72,9 | 74,2 | 0,14 ms/MiB (1,2 % de la pared) |
| C real: `dma_bounce=2` | **ninguna** (sin grupo IOMMU) | 88,4 | 72,7 | escritura 74,3; lectura Q8 92,0 | bufer de 4 MiB en `0x5f800000` (< 4 GiB) |

Estabilidad sin IOMMU (copia de 57 ficheros + 1 GiB, `diff` limpio, 0 alertas) correcta. El coste de la copia (≈ 0,14 ms/MiB, **mejor** que la hipótesis de 0,25) no se nota en la velocidad con bs=4M.

**`iommu=pt` solo, en Arch, deja el IOMMU apagado del todo.** Sin `intel_iommu=on`, el kernel de Arch no activa el IOMMU de Intel (no hay `DMAR` en traducción ni grupo para `02:00.0`), por mucho que se pase `iommu=pt`. Eso es lo que se probó como «fase C real»; no hace falta `intel_iommu=off`. Quien quite `intel_iommu=on` de la línea de arranque está, por tanto, en el caso «sin IOMMU» de §11.2 y `dma_bounce=2` activa el bufer solo.

### 11.7 Valores por defecto del módulo en la 0.7 (riesgos y parche upstream)
Hasta la 0.6 los valores por defecto eran los seguros (PIO, `dma_mode=0`, sin UHS) y lo rápido se activaba con `/etc/modprobe.d/alcor-fix.conf`. En la 0.7 el módulo **decide solo**: los parámetros `use_dma`, `uhs`, `dma_mode`, `dma_bounce`, `max_blk_count`, `dma_seg_max_pages` y `dma_mode2_writes` tienen un valor «automático» (`-1`, o `0` en los dos numéricos) que se resuelve al cargar, **por familia de chip**:

| Parámetro | Chip de la familia 6625 (CHIP 0x25) | Otro chip (6601/6621) |
|---|---|---|
| `use_dma` | 1 | 0 (PIO, como siempre) |
| `uhs` | 104 | 0 |
| `dma_mode` | 2 (si `use_dma` ≠ 0) | 0 |
| `dma_bounce` | 2 (si `use_dma=1`) | 0 |
| `max_blk_count` | 8192 con `dma_mode=2` efectivo, si no 240 | 240 |
| `dma_seg_max_pages` | 1024 con `dma_mode=2` | 1 |
| `dma_mode2_writes` | 1 con `dma_mode=2` | 0 |

Cualquier valor puesto a mano (`.conf`, línea de comandos del kernel, `modprobe alcor use_dma=0`) manda sobre el automático, y los parámetros de `/sys/module/alcor/parameters/` muestran el valor ya resuelto. **Las salvaguardas no cambian**: sin IOMMU de traducción y sin bufer → PIO; sin bufer pero con IOMMU → camino de la 0.6; anomalía en un tramo → modo 0 el resto de la sesión; fallo de tuning → SDR50; la tarjeta que no soporte 1,8 V o UHS se queda en High Speed.

**Riesgos de cambiar los defaults** (por eso son por familia y están documentados):
- Solo hay hardware verificado en **un** equipo (HP Pavilion Gaming 15-cx0xxx, AU6625, una tarjeta Samsung EVO Select U3). Otras revisiones de la 6625 (variante A frente a B), otros portátiles HP o tarjetas distintas **no están probados**; un fallo se traduciría en lectura/escritura con errores o en que la tarjeta no se detecte, no (hasta donde se ha visto) en corrupción silenciosa, porque cada tramo se contrasta con contador y puntero, pero sin IOMMU eso es una comprobación del driver, no una barrera (§11.2).
- Quien tenía un `.conf` con valores antiguos conserva exactamente esos valores (los explícitos mandan).
- Sin IOMMU, el modo por defecto tiene **menos protección** que con IOMMU (§11.2). Para desactivarlo: `options alcor use_dma=0` (PIO) o `dma_bounce=0`.
- El bufer fija 4 MiB de RAM contigua por debajo de 4 GiB mientras el módulo está cargado; si no se encuentran (memoria fragmentada) se prueba con 1 MiB y, si tampoco, PIO.

**Parche upstream.** Un parche para el kernel **no** debería cambiar estos defaults: el núcleo exige que un cambio de driver sea conservador y esté probado en más equipos. Lo que sí encajaría: (1) los arreglos de la 0.3-0.4 (reloj, detección, UHS) con `uhs` activado por *quirk*/ID de PCI para modelos verificados, no para toda la familia; (2) el bufer intermedio como mecanismo estándar (como `sdhci_allocate_bounce_buffer()`), con el DMA directo solo cuando `dma_get_required_mask`/la IOMMU lo permitan, sin parámetros de módulo (los parámetros `use_dma`, `dma_mode`… son de este árbol de pruebas, no de upstream); (3) `max_blk_count`/tramos derivados de la capacidad medida del chip (4 MiB verificado), no de un parámetro; (4) quitar `dma_sin_iommu` y todo el código de diagnóstico (`pio_stats`, `dma_timing`, `dma_map_dbg`, traza); y (5) repartir el cambio en una serie de parches pequeños, cada uno justificado con medidas. Los defaults por familia de la 0.7 son una **comodidad del paquete DKMS**, no una propuesta upstream.

### 11.8 Paquete DKMS 0.7 instalado, sin IOMMU y sin `/etc/modprobe.d` (2026-12-20)
`intel_iommu=on` quitado de GRUB de forma permanente, sin `/etc/modprobe.d/alcor-fix.conf`, paquete `alcor-au6625` 0.7 por DKMS: `alcor-fix-0.7`, valores automáticos efectivos `use_dma=1 uhs=104 dma_mode=2 dma_bounce=2 max_blk_count=8192 dma_seg_max_pages=1024 dma_mode2_writes=1`, búfer de 4 MiB, SDR104. Con `probar.sh` sin parámetros salen los mismos valores.

| Prueba | Resultado |
|---|---|
| `fio` bs=4M | escritura **72,9 MB/s**, lectura (cola 8) **91,8 MB/s** |
| Integridad | 500 MB aleatorios con `cp`, `umount`/`mount`, sha256 correcto |
| `dma2_lectura.sh` tras suspender/reanudar y tras reinsertar la tarjeta | 88,4 MB/s, sha256 correcto, 0 alertas |
| Copia del búfer | 0,14 ms/MiB |

Fallo de script encontrado y corregido: `dma2_escritura.sh` (y la comprobación de `dma2_estabilidad.sh`) esperaban `dma_mode2_writes` = `Y` y desde la 0.7 el parámetro es entero (`1`); ahora aceptan `Y` o `1`. No era un fallo del driver.

### 11.9 Segunda tarjeta (2026-12-20)
Paquete DKMS 0.7 instalado, sin IOMMU y sin `.conf`, con una **Kingston SDHC 8 GB clase 4** (`manfid 0x02`, `oemid "TM"`, nombre `SA08G`), sin tabla de particiones (exFAT directamente en `/dev/mmcblk0`). La tarjeta no admite UHS, así que se queda en High Speed, 50 MHz, 3,3 V (comportamiento correcto: `uhs=104` es un tope, no una obligación). `fio` bs=4M: lectura (cola 8) **22,3 MB/s** (89 % de los ≈ 25 MB/s teóricos de High Speed), escritura **5,0 MB/s** (límite de la tarjeta). 300 MB aleatorios con `cp`, `umount`/`mount` y sha256 correcto; 0 errores en el journal. Esto cubre una tarjeta de otra marca, otro tamaño (SDHC frente a SDXC), otro sistema de archivos y sin particiones, en el camino sin UHS con el búfer intermedio.

Los scripts `dma2_*.sh` y `bench.sh` ya partían del dispositivo real del punto de montaje (`findmnt`), pero tomaban por defecto el punto `/run/media/$USER/SDCARD`; ahora, sin argumento, usan el único `mmcblk` montado (con o sin particiones, cualquier etiqueta) y piden el punto de montaje si hay varios.

