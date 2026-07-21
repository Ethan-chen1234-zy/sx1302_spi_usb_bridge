# USB DFU 进入原理与 L432 优化思路

本文说明本工程（原 STM32L412）如何通过软件进入片内 USB DFU，以及迁移到 STM32L432 时的修改与优化建议。

相关代码：

- `Project/COM/com_usb.c` — 协议命令 `REQ_BOOTLOADER_MODE`
- `Project/device.c` — `device__set_bootloader` / `device__check_bootloader` / `device__jump_bootloader`
- `Core/Startup/startup_stm32l412k8tx.s` — `Reset_Handler` 中 `@CUSTOM_SEMTECH` 调用
- 工程宏：`END_SRAM_ADDR`（`.cproject`，当前为 `0x20009FF0`）

主机烧录示例：

```bash
sudo dfu-util -a 0 -s 0x08000000:leave -t 0 -D fwm_XXXX.bin
```

---

## 1. 设计目标

不依赖 BOOT0 引脚，由主机经 USB VCP 发命令，让 MCU 进入 ST 出厂 **System Memory USB DFU**，以便远程升级固件。

关键约束：

- FreeRTOS / USB / 中断运行中直接跳转 ROM 不稳定 → 采用 **写标志 + 软复位 + 复位后最早检查再跳转**。
- 软复位后 **SRAM 内容通常保留**，可用魔术字跨复位传递意图。

---

## 2. 当前 L412 DFU 原理

### 2.1 总体流程

```text
Host 发送 REQ_BOOTLOADER_MODE (0x02)
    → 固件回 ACK_BOOTLOADER_MODE (0x42)
    → 延时约 200ms（保证 ACK 经 USB 发出）
    → device__set_bootloader():
          在 END_SRAM_ADDR 写入 0xDEADBEEF
          NVIC_SystemReset()
    → 软复位，应用从 Flash 重新启动，SRAM 标志仍在
    → Reset_Handler 第一件事: device__check_bootloader()
          若标志匹配 → 清标志 → device__jump_bootloader()
          否则 → 正常拷贝 .data / 清 .bss → main
    → jump: 重映射 System Memory，跳到 0x1FFF0000
    → 枚举为 USB DFU（常见 VID:PID = 0483:df11）
    → 主机 dfu-util 烧写用户 Flash @ 0x08000000
```

### 2.2 协议侧

| 方向 | 命令 | 值 |
|------|------|-----|
| 请求 | `ORDER_ID__REQ_BOOTLOADER_MODE` | `0x02` |
| 应答 | `ORDER_ID__ACK_BOOTLOADER_MODE` | `0x42` |

实现要点（`com_usb.c`）：先 `prepare_ack`，再 `vTaskDelay(200)`，最后才 `device__set_bootloader()`，避免主机收不到 ACK。

### 2.3 SRAM 魔术字

| 项 | 当前值（L412） |
|----|----------------|
| 魔术字 `GO_TO_BOOT_VALUE` | `0xDEADBEEF` |
| 存放地址 `END_SRAM_ADDR` | `0x20009FF0` |

L412 连续可见 SRAM：

| 区域 | 映射 | 大小 |
|------|------|------|
| SRAM1 | `0x20000000` 起 | 32 KB |
| SRAM2（别名） | `0x20008000`～`0x20009FFF` | 8 KB |
| 合计 | 至约 `0x2000A000` | 40 KB |

因此 `0x20009FF0` 落在 **SRAM2 别名区末尾**（连续 40KB 映射的最后几个字）。

写标志：

```c
*( ( unsigned long* ) END_SRAM_ADDR ) = GO_TO_BOOT_VALUE;
NVIC_SystemReset();
```

读标志（须在 `Reset_Handler` 最早执行）：

```c
if ( *(END_SRAM_ADDR) == GO_TO_BOOT_VALUE ) {
    *(END_SRAM_ADDR) = 0;   // 防止 DFU 退出后再复位又进 DFU
    device__jump_bootloader();
}
```

### 2.4 为何必须在 Reset_Handler 最先检查

`startup_*.s` 中：

```asm
Reset_Handler:
  bl  device__check_bootloader   @ @CUSTOM_SEMTECH
  ldr sp, =_estack
  ; 然后才 CopyDataInit / FillZerobss / main
```

原因：

1. 若先清 `.bss` 或大量用栈，可能破坏标志。
2. 若先跑 RTOS/USB，再跳 ROM，外设状态不干净。
3. CubeMX 再生成 startup 时容易丢掉该调用，升级通道会失效 —— 改代码后必须回归验证 boot 命令。

### 2.5 跳转到 System Memory DFU

`device__jump_bootloader()`（`STM32L4`）：

1. `HAL_RCC_DeInit()`，关闭 SysTick
2. `__disable_irq()` + `DSB`/`ISB`
3. `__HAL_SYSCFG_REMAPMEMORY_SYSTEMFLASH()`
4. 从 `0x1FFF0000` 取 MSP，从 `0x1FFF0004` 取 Reset 向量并跳转

进入的是芯片出厂 bootloader（见 ST AN2606），不是本工程自写的 IAP。

### 2.6 当前实现的局限

`0x20009FF0` 靠近链接脚本 `_estack`（栈顶），与默认栈保留区重叠。L412 上依赖“复位后立刻读”才能稳定；应用变大或换芯片后风险更高。

---

## 3. L432 迁移与优化思路

原理不变：**魔术字 + 软复位 + 最早检查 + 跳 `0x1FFF0000`**。  
协议命令无需改，便于主机工具兼容。

### 3.1 L432 内存差异（STM32L432KBU6）

| 项 | L412K8 | L432KB |
|----|--------|--------|
| Flash | 64 KB | 128 KB |
| SRAM 合计 | 40 KB | 64 KB |
| SRAM1 | 32 KB @ `0x20000000` | 48 KB @ `0x20000000` |
| SRAM2 别名 | 8 KB @ `0x20008000` | 16 KB @ `0x2000C000` |
| 连续 RAM 末 | ~`0x2000A000` | ~`0x20010000` |

L432 上若仍把标志放在“连续 RAM 末尾”，映射上仍落在 **SRAM2 别名末尾**（例如建议 `0x2000FFF0`）。

> 注意：仅把旧固件（`END_SRAM_ADDR=0x20009FF0`）烧到 L432 时，该地址仍在 SRAM1 合法范围内，写/读同一地址理论上标志机制仍可能工作。同事遇到的升级失败，更应优先怀疑 **未按 L432 完整移植工程**（宏、linker、startup），而不是“L432 不能用 RAM 标志”。

### 3.2 必须修改项

1. 工程目标改为 `STM32L432KBUx`，编译宏 `STM32L432xx`
2. 链接脚本：`FLASH = 128K`，`RAM = 64K`，`_estack` 对齐新 RAM 末
3. 使用 L432 对应 `startup_*.s`，并保留 `@CUSTOM_SEMTECH` 的 `device__check_bootloader` 调用
4. `END_SRAM_ADDR` 改为接近新 RAM 末（建议 `0x2000FFF0`），与 linker 一致
5. 跳转地址：L4 仍可用 `0x1FFF0000`（移植后用 `dfu-util -l` 实测）

### 3.3 推荐优化：末尾保留区专放标志

优化重点不是“必须用 SRAM2 才特殊”，而是：

**在链接脚本中把连续 RAM 末尾划出很小一块专用区（通常 4～16 字节），专门存放 boot 标志，避免与栈 / `.bss` 争用。**

示意：

```text
0x20000000  ----------------  SRAM1 ...
0x2000C000  ----------------  SRAM2 别名开始
                 ...
0x2000FFF0  ----  boot_flag (4 bytes, NOLOAD 保留)
0x20010000  ----  _estack / RAM 结束
```

建议一并做的加固：

| 项 | 说明 |
|----|------|
| 写标志后 `__DSB()` 再复位 | 保证写入完成 |
| 清标志后 `__DSB()` 再跳转 | 避免写缓冲未完成 |
| 保留现有 ACK + 短延时 | 主机侧体验更好 |
| 回归测试 | 每次发版必须测 `REQ_BOOTLOADER_MODE` → DFU → 再烧回应用 |

### 3.4 不建议改动的部分

- 主机协议命令字与帧格式
- 魔术字 `0xDEADBEEF`（无强制理由不必改）
- 依赖 BOOT0 硬件进 DFU 作为唯一升级手段（板级未必引出，无法远程）

---

## 4. 验证清单

- [ ] `REQ_BOOTLOADER_MODE` 能收到 ACK
- [ ] 复位后 USB 从 CDC 变为 DFU 设备（`dfu-util -l`）
- [ ] 能成功下载 bin 到 `0x08000000` 并以 `:leave` 退出
- [ ] 新固件启动后 PING 版本正确
- [ ] 再次发 boot 命令仍能进 DFU（通道未因改代码丢失）
- [ ] Cube 再生成后确认 startup 仍含 `device__check_bootloader`

---

## 5. 参考

- 本仓库 `PROTOCOL.md` — §5 REQ_BOOTLOADER_MODE
- 本仓库 `readme.md` — Boot mode 注意事项
- ST AN2606 — System memory boot mode
- ST AN3156 — USB DFU protocol in bootloader
