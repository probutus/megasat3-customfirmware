# ARC600 Service Processor Firmware (`tb100_sp_fw`) – Architecture & Register Map

## 1. System Overview & CPU Architecture
* **Processor Core:** Synopsys DesignWare ARC600 (ARCompact V1, 32-bit Little-Endian)
* **Role:** Offload Service Processor (SP) for DVB Transport Stream (TS) demultiplexing, PID filtering, DMA ring-buffer management, and Inter-Processor Communication (IPC) with the main Linux host CPU.
* **Interrupt Return Instruction:** `j.f [ilink1]` (Level-1 interrupt return; ARCv2 `rtie` is not supported on ARC600).
* **Hardware Extensions:** No hardware integer multiplier (`__mulsi3` emulated in software) and no atomic instructions (`-mno-atomic`).

---

## 2. Memory Map

| Region | Start Address | End Address | Size | Permissions | Description |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **IVT** | `0x00000000` | `0x000000FF` | 256 B | `R-X` | Interrupt Vector Table (32 vectors × 8 bytes) |
| **ROM (`.text`)** | `0x00000100` | `0x00007AA7` | ~30.6 KB | `R-X` | Startup code (`_start` @ `0x100`), ISRs, and firmware logic (`main` @ `0x34fc`) |
| **ROM (`.rodata`)** | `0x00007AA8` | `0x000089C3` | ~3.8 KB | `R--` | Read-only constants, strings, and LZSS-compressed `.data` init image |
| **Shared DRAM** | `0xC0000000` | `0xC0006FFF` | 28 KB | `RW-` | DMA TS ring buffers (`8 × 0xBC0` B) & channel descriptors shared with Host CPU |
| **MMIO (IPC)** | `0xFE001000` | `0xFE002FFF` | 8 KB | `RW-` | Inter-Processor Mailbox control & interrupt registers |
| **MMIO (Peripherals)**| `0xFF200000` | `0xFF318FFF` | ~1.1 MB | `RW-` | System control, UART (`0xFF201000`), TS Demux (`0xFF317000`), Periph 2 (`0xFF318000`) |
| **SRAM (Mailbox In)** | `0xFFF00000` | `0xFFF000FF` | 256 B | `RW-` | Incoming IPC command buffer written by Host CPU |
| **SRAM (Mailbox Out)**| `0xFFF00100` | `0xFFF001FF` | 256 B | `RW-` | Outgoing IPC response buffer read by Host CPU |
| **SRAM (`.data`)** | `0xFFF00200` | `0xFFF00303` | 260 B | `RW-` | Initialized global variables (Small Data Area) |
| **SRAM (`.bss`)** | `0xFFF00304` | `0xFFF0175F` | ~5.2 KB | `RW-` | Uninitialized globals (`gp` anchored at `0xFFF00304`) & channel tables |
| **SRAM (Stack)** | `0xFFF01760` | `0xFFF04760` | 12 KB | `RW-` | Firmware stack growing downward from `sp = 0xFFF04760` |

---

## 3. Interrupt Vector Table (IVT)

Each entry in the IVT at `0x00000000` consists of an 8-byte unconditional jump (`j <handler>`).

| Vector | Offset | Original Handler | Function / Source |
| :--- | :--- | :--- | :--- |
| **0** | `0x00` | `0x00000100` | **Reset** (`_start` entry point) |
| **1** | `0x08` | `0x000004A0` | **Memory Error / Bus Fault** |
| **2** | `0x10` | `0x000004F4` | **Instruction Error** |
| **3** | `0x18` | `0x00000704` | **Timer 0 Interrupt** (Increments `g_tick_offset`, clears bit 3 in `AUX_CONTROL0`) |
| **4** | `0x20` | `0x000032C0` | **Timer 1 / Watchdog Interrupt** (Clears bit 4 in `0xFE001004`) |
| **5–7** | `0x28`–`0x38` | `0x00000544` | Reserved / Default (`j.f [ilink1]`) |
| **8** | `0x40` | `0x000012B0` | **TS-Demux DMA Interrupt** (Reads/acks `0xFF317234` & `0xFF317238`, sets event bit `0x02`) |
| **9** | `0x48` | `0x00001960` | **Peripheral 2 Interrupt** (Reads/acks `0xFF318234` & `0xFF318238`, sets event bit `0x04`) |
| **10** | `0x50` | `0x0000092C` | **Mailbox IPC Interrupt** (Acks `0xFE001018`, sets event bit `0x01`) |
| **11–31**| `0x58`–`0xF8` | `0x00000544` | Unused / Default (`j.f [ilink1]`) |

---

## 4. Auxiliary Registers (ARC600 Core)

Accessed via `lr` (Load Auxiliary Register) and `sr` (Store Auxiliary Register).

| Aux Address | Register Name | Bit / Description |
| :--- | :--- | :--- |
| **`0x0A`** | `AUX_STATUS32` | CPU Status: Bit `0` = Halt (`flag 1`), Bits `1..2` (`0x06`) = Interrupt Enable (E1/E2) |
| **`0x21`** | `AUX_COUNT0` | Timer 0 current 32-bit counter value |
| **`0x22`** | `AUX_CONTROL0` | Timer 0 control: Bit `0` = IE (Interrupt Enable), Bit `1` = NH (Not Halted), Bit `3` = IP (Interrupt Pending, clear by writing `0`) |
| **`0x23`** | `AUX_LIMIT0` | Timer 0 reload/limit value (initialized to `0x1C71C71C`) |
| **`0x100`** | `AUX_COUNT1` | Timer 1 current 32-bit counter value |
| **`0x101`** | `AUX_CONTROL1` | Timer 1 control (same bit layout as `AUX_CONTROL0`) |
| **`0x102`** | `AUX_LIMIT1` | Timer 1 reload/limit value |
---

## 5. Memory-Mapped I/O (MMIO) Register Reference

### 5.1 System & Error Registers (`0xFF200000`)

| Address | Name | Access | Description |
| :--- | :--- | :--- | :--- |
| `0xFF200000` | `SYS_ERR_STATUS` | `RW` | Written with `0xFFFFFFFF` on fatal startup failure |
| `0xFF200004` | `SYS_ERR_CODE` | `RW` | Stores negative error code (`errno`) on initialization abort |

### 5.2 Debug UART Controller (`0xFF201000`, 16550-compatible)

| Address | Offset | Name | Access | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0xFF201000` | `0x00` | `UART_THR` | `W` | Transmit Holding Register (8-bit character output) |
| `0xFF201004` | `0x04` | `UART_IER` | `RW` | Interrupt Enable Register (set to `0` for polled TX) |
| `0xFF201008` | `0x08` | `UART_FCR` | `W` | FIFO Control Register (set to `0x01` to enable FIFOs) |
| `0xFF20100C` | `0x0C` | `UART_LCR` | `RW` | Line Control Register (set to `0x03` for 8N1 mode) |
| `0xFF201014` | `0x14` | `UART_LSR` | `R` | Line Status Register (`(LSR & 0x60) == 0x20` indicates TX busy) |

### 5.3 Inter-Processor Mailbox (`0xFE001000` & `0xFE002000`)

| Address | Offset | Name | Access | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0xFE001000` | `0x00` | `IPC_RX_CTRL` | `RW` | Host-to-SP Mailbox Control (initialized to `0x710`) |
| `0xFE001004` | `0x04` | `IPC_RX_STAT` | `RW` | Status / Watchdog ACK (Bit `4` / `0x10` cleared in Timer 1 ISR) |
| `0xFE001008` | `0x08` | `IPC_RX_MASK` | `RW` | Interrupt Mask (Bit `4` / `0x10` enables Mailbox IRQ) |
| `0xFE001018` | `0x18` | `IPC_RX_IRQ` | `RW` | Host-to-SP Interrupt Trigger/Clear (read & write back in Vector 10 ISR) |
| `0xFE002018` | `0x18` | `IPC_TX_IRQ` | `W` | SP-to-Host Interrupt Trigger (write `0x00100000` / Bit 20 to notify Linux Host) |

### 5.4 TS Demux Controller (`0xFF317000`) & Peripheral 2 (`0xFF318000`)
Both hardware blocks share the identical 32-bit register layout (`index = offset / 4`):

| Address (Demux) | Word Index | Byte Offset | Name | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0xFF317040` | `16` | `0x040` | `CH_ENABLE` | Bitmask `[7:0]` enabling/disabling hardware channels `0..7` |
| `0xFF317110` | `68` | `0x110` | `DMA_TRIG` | Write `((1 << 16) \| 1) << ch` to arm DMA transfer for channel `ch` |
| `0xFF317120` | `72` | `0x120` | `CH_IRQ_EN` | Bitmask `[7:0]` enabling DMA completion IRQ for channel `ch` |
| `0xFF317200` | `128` | `0x200` | `GLB_CTRL` | Global block configuration (clock, endianness, burst mode) |
| `0xFF317204` | `129` | `0x204` | `GLB_IRQ_MASK` | Global interrupt mask (initialized to `0xFFFF03FF`) |
| `0xFF317234` | `141` | `0x234` | `ERR_STATUS` | Overflow / error status flags (write-1-to-clear in ISR) |
| `0xFF317238` | `142` | `0x238` | `CH_IRQ_STAT` | Channel `[7:0]` data-ready IRQ flags (write-1-to-clear in ISR) |
| `0xFF317240 + ch*0x14`| `144 + ch*5`| `0x240 + ch*20`| `CH_SLOT_CFG` | Per-channel PID filter & hardware descriptor configuration (`ch = 0..7`) |

---

## 6. Shared-DRAM Ring Buffer Layout (`0xC0000000`)

| Address Range | Size | Description |
| :--- | :--- | :--- |
| `0xC0000000` – `0xC0005DFF` | `8 × 0xBC0` B | Circular TS data buffers for Demux channels `0..7` (`3008` bytes = `16 × 188`-byte TS packets per channel) |
| `0xC0005E00` – `0xC0005EBF` | `8 × 0x18` B | Demux channel descriptors (`[0]`: buffer start, `[1]`: current write pointer, `[2]`: buffer size `0xBC0`) |
| `0xC0005EC0` – `0xC00064DF` | `8 × 0xC4` B | Peripheral 2 channel descriptors |
| `0xC00064E0` – `0xC000655F` | `8 × 0x10` B | FTA (`fta.c`) hardware slot descriptors |
| `0xC0006780` – `0xC0006790` | `0x11` B | Shared status flags cleared during startup (`memset(..., 0, 17)`) |

---

## 7. IPC Mailbox Protocol (`0xFFF00000` / `0xFFF00100`)

### 7.1 Message Frame Format
* **Request (`0xFFF00000`, written by Host):**
  * `uint16_t cmd_id` (`+0x00`): Command ID (`0` to `12`)
  * `uint16_t arg_len` (`+0x02`): Expected argument length (`0`, `4`, `8`, or `0xFC` for variable length)
  * `uint8_t payload[]` (`+0x04`): Command-specific input parameters
* **Response (`0xFFF00100`, written by ARC600):**
  * `uint16_t cmd_id` (`+0x00`): Echoed Command ID
  * `uint16_t status_len` (`+0x02`): Expected reply length on success, or `4` on error
  * `int32_t ret_code` (`+0x04`): Return status (`0` = OK, negative `errno` on failure, e.g., `-22` = `-EINVAL`, `-28` = `-ENOSPC`)
  * `uint8_t out_data[]` (`+0x08`): Command-specific output payload

### 7.2 Command Dispatch Table (`g_cmd_table` @ `0xFFF003C4`)

| Cmd ID | Handler | `arg_len` | `reply_len` | Function & Payload Description |
| :--- | :--- | :--- | :--- | :--- |
| **0** | `cmd_ping` | `0` | `0` | **Ping / Alive Check:** Returns `0` immediately |
| **1** | `cmd_get_version` | `4` | `4` | **Get FW Version:** Returns `[major, minor, 0, 0]` (`1.0`) |
| **2** | `cmd_set_tick` | `8` | `4` | **Set System Tick:** Sets `g_tick_offset` from `uint32_t in[0]` |
| **3** | `cmd_get_tick` | `8` | `8` | **Get System Tick:** Writes `g_tick_offset` to `uint32_t out[0]` |
| **4** | `cmd_demux_open` | `8` | `4` | **Allocate Demux Channel:** Finds free slot (`0..7`), returns channel ID in `out[0]` (or `-28`) |
| **5** | `cmd_demux_start` | `8` | `4` | **Start Demux Channel:** Arms DMA (`DEMUX_REG(68)`) & enables IRQ for channel `in[0]` |
| **6** | `cmd_demux_stop` | `8` | `4` | **Stop Demux Channel:** Clears channel enable bit in `DEMUX_REG(16)` for `in[0]` |
| **7** | `cmd_demux_set_pid`| `8` | `4` | **Set PID / Filter:** Writes `uint32_t in[1]` to `CH_SLOT_CFG` of channel `in[0]` |
| **8** | `cmd_periph2_open` | `8` | `4` | **Open Peripheral 2 Channel:** Allocates channel (`0..7`), returns ID in `out[0]` |
| **9** | `cmd_periph2_close`| `8` | `4` | **Close Peripheral 2 Channel:** Disables and frees channel `in[0]` |
| **10** | `cmd_pkt_pack` | `0xFC` | `4` | **Pack Packet:** Converts 12-byte Big-Endian input into 32-bit words |
| **11** | `cmd_pkt_unpack` | `0xFC` | `12` | **Unpack Packet:** Formats 12-byte Big-Endian response with sequence number & tick |
| **12** | `cmd_pkt_reset` | `4` | `4` | **Reset Sequence Counter:** Resets `g_pkt_seq_num` to `0` |


