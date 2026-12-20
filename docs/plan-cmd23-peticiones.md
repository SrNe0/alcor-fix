# Plan: reducir el coste del fin de petición en escritura (CMD23 y peticiones mayores). Solo plan: nada implementado

**Estado:** propuesta. No se ha cambiado código ni se ha tocado hardware. Todo lo nuevo iría detrás de parámetros
**desactivados por defecto**.

## 1. El problema
Con `dma_mode=2` y 256 páginas por tramo la escritura da 60-62 MB/s (Windows 74) y `fio` con cola 1 y con cola 8 dan lo
mismo, con re-armado 0: el DMA ya no es el cuello. Cada petición de 1 MiB termina con un CMD12 (R1b) cuya espera de busy
cuesta ≈ 2,9 ms; en 100 MB son ≈ 290 ms de 1756 ms. A 74 MB/s esos 100 MB tardarían ≈ 1420 ms: la diferencia (≈ 340 ms) es
del mismo orden. [HIPÓTESIS] Windows paga menos por petición (menos CMD12, porque las peticiones son más largas, o porque usa
CMD23 y la tarjeta sabe cuándo acaba la ráfaga). Ver §6 para la forma de comprobarlo antes de programar nada.

## 2. Qué se sabe de Windows (análisis privado en `~/alcor-re`; aquí solo el comportamiento)
- El driver de Windows **no decide** la secuencia de comandos: recibe de la pila SD cada comando como un paquete (opcode, argumento,
  tipo de respuesta, y opcionalmente descriptor de datos) y lo ejecuta tal cual. Un comando con datos se prepara así: longitud total
  en MMIO 0x6c, modo en MMIO 0x83 (0x41 lectura / 0xC1 escritura con DMA), y después opcode (0x23), argumento (0x24) y tipo de
  respuesta (0x81). Un comando sin datos pone 0x83 = 0x80. Solo CMD12 lleva el bit de «esperar a que la tarjeta deje de estar ocupada».
- **No hay ningún registro de «CMD12/CMD23 automático»** en lo que escribe: si Windows usa CMD23, lo manda la pila como un comando
  normal sin datos; si no, termina con CMD12.
- **Por tanto, de este análisis no se puede concluir si Windows usa CMD23 ni qué tamaño máximo de petición usa**; el límite del driver
  es el de DMA (16 MiB por tramo). Habría que ver los comandos que realmente salen (analizador de bus, o un registro de MMIO en Windows).
  [NO CLARO]

## 3. Qué puede declarar este driver
- **CMD23 (`MMC_CAP_CMD23`).** El núcleo MMC solo lo usa si el host lo declara **y** la tarjeta lo soporta (SD: bit CMD23 del SCR,
  tarjeta que no sea de capacidad ultra). Con él, cada lectura/escritura múltiple lleva `mrq->sbc` (CMD23 con el nº de bloques) y
  **no** lleva CMD12 al terminar (el driver ya lo respeta: solo manda `data->stop` si hay error o no hay `sbc`).
  **Lo que el host tiene que hacer:** (1) enviar `mrq->sbc` **antes** del comando de datos: hoy `alcor_request()` solo envía `mrq->cmd`;
  (2) CMD23 es un R1 sin datos: 0x83 = 0x80, 0x23 = 0x57, 0x24 = nº de bloques, 0x81 = tipo de respuesta R1, y los datos de la
  petición (0x6c, 0x83, DMA) se arman **para CMD18/25, no para CMD23** (hoy `alcor_prepare_data()` toma `cmd->data`, que en `sbc` es NULL: bien);
  (3) encadenar: al `CMD_END` de CMD23 enviar CMD18/25 en el mismo `alcor_request`; un error de CMD23 cierra la petición con ese error;
  (4) timeout/watchdog por cada comando (el de petición actual se rearma al enviar el comando de datos);
  (5) lectura: CMD18 con cuenta predefinida termina sola (el chip ya para por la longitud de 0x6c);
  (6) escritura: sin CMD12 la espera de busy tras el último bloque **no** la hace el chip: pasa al sondeo CMD13 del núcleo (`mmc_poll_for_busy`).
  El ahorro real es el R1b de CMD12 y quizá la forma en que la tarjeta programa la ráfaga; el tiempo que la tarjeta necesita para programar
  el último bloque **no desaparece**. [HIPÓTESIS] El beneficio puede ser pequeño o nulo; por eso §6 va antes.
- **Peticiones mayores de 1 MiB.** Cada petición ahorra un CMD12 + una espera de busy + los CMD13. `max_blk_count` está limitado a 2048
  (el DMA ya admite tramos de 4096 páginas y 0x6c es de 32 bits; el límite de 2048 es una decisión de prudencia, no del chip). Subirlo
  a 4096 u 8192 (2 y 4 MiB) obliga a: `max_segs` y `max_req_size` coherentes (ya salen de `max_blk_count`), `dma_seg_max_pages` hasta 1024,
  `mmc->max_seg_size` = 4 MiB, el watchdog de escritura por tramo (3 s) más holgado en tramos largos y revisar la recuperación de errores
  (con una petición de 4 MiB un error reintenta 4 MiB). Es lo más sencillo de probar: **no requiere ningún comando nuevo**.

## 4. Parámetros propuestos (desactivados por defecto)
| Parámetro | Def. | Efecto |
|---|---|---|
| `use_cmd23` (bool, 0444) | 0 | Con 1 y la tarjeta compatible (SCR) se declara `MMC_CAP_CMD23`. Se ignora (con aviso) si `use_dma=0` o si la tarjeta no lo soporta. |
| `max_blk_count` | 240 | El tope de 2048 se sube a 8192 **solo** con `dma_mode=2` (más allá se limita y se avisa). |
| `cmd23_writes` (bool, 0644) | 0 | Con `use_cmd23=1`, CMD23 solo en escrituras (para aislar el efecto); en lecturas el núcleo lo enviaría igualmente, así que haría falta un filtro en el host. |

## 5. Red de seguridad
- Si CMD23 da error (`sbc.error`), no se manda el comando de datos y la petición falla con ese error: el núcleo MMC ya reintenta sin CMD23
  (`mmc_blk_send_stop`, reintento) y marca la tarjeta con `MMC_BLK_NO_CMD23` ante errores repetidos.
- Contador de CMD23 enviados / fallados y del CMD13 de espera tras escritura (estadísticas `stat_*`, solo con `pio_stats`).
- Cualquier anomalía (contador de bytes al terminar distinto del pedido, `DATA_END` sin CMD23 previo, busy que no termina) → `use_cmd23` queda
  efectivo a 0 el resto de la sesión (como `dma_m2_off`).

## 6. Orden de trabajo propuesto (cada paso es un commit y una prueba)
1. **Sin código, con un solo comando por tarjeta:** ¿soporta la tarjeta CMD23? (`scr=$(cat /sys/block/mmcblk0/device/scr); echo $(( 0x${scr:7:1} & 2 ))`;
   1 = sí; el SCR son 16 dígitos hexadecimales y el bit 33 está en el dígito 8º). Si no, el plan de CMD23 se cae.
2. **Sin código nuevo en el módulo:** medir cuánto cuesta realmente el CMD12: `fio` de escritura con bloques de 1 MiB frente a 2, 4 y 8 MiB **con
   `bs` mayor que la petición** no sirve (el núcleo parte); hace falta el cambio de `max_blk_count` (paso 3).
3. `max_blk_count` hasta 8192 con `dma_mode=2` (solo ese cambio). Escalera: 4096 (2 MiB), después 8192 (4 MiB), escritura y lectura, con el mismo
   vigilante. Éxito: los 2,9 ms por petición se reparten entre menos peticiones: ≈ 140-70 ms por 100 MB (frente a ≈ 290) → ≈ 65-70 MB/s. [HIPÓTESIS]
4. Solo si el paso 3 no basta: `use_cmd23` (envío de `sbc` en `alcor_request()`), primero una lectura (el comando extra no cambia datos), luego escritura.
5. Documentar en `NOTAS.md` §10 con las mismas tablas y sin cambiar ningún valor por defecto.
