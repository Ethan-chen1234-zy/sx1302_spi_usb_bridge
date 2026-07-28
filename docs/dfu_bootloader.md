# USB DFU：原始方案与 L432 修复方案

本文只描述 **DFU 进入机制**：原始怎么做、L432 上出了什么问题、怎么修。  
文件级改动清单见 `docs/l432_migration_changelog.md`。

相关代码：

- `Project/COM/com_usb.c` — `REQ_BOOTLOADER_MODE`
- `Project/device.c` — `set` / `check` / `jump` bootloader
- `Core/Startup/startup_stm32l432kbux.s` — `Reset_Handler` 首行检查
- `STM32L432KBUX_FLASH.ld` — `BOOTFLAG` 保留区
- `.cproject` — `END_SRAM_ADDR`

烧录示例：

```bash
# 先进 DFU，再刷应用
dfu-util -d 0483:df11 -a 0 -s 0x08000000:leave -D CoreCell_USB.bin
```

---

## 1. 原始方案（L412，Semtech 原设计）

### 1.1 目标

不依赖 BOOT0，主机经 USB CDC 发命令，让 MCU 进入片内 **System Memory USB DFU**，实现远程升级。

### 1.2 流程

```text
Host: REQ_BOOTLOADER_MODE (0x02)
  → 固件 ACK (0x42)
  → 延时 ~200ms（确保 ACK 发出）
  → 在 END_SRAM_ADDR 写入 0xDEADBEEF
  → NVIC_SystemReset()
  → Reset_Handler 最先调用 device__check_bootloader()
       匹配 → 清标志 → 跳 System Memory 0x1FFF0000
       否则 → 正常启动应用
  → 主机枚举到 0483:df11，用 dfu-util 写 0x08000000
```

### 1.3 关键参数（L412）

| 项 | 值 |
|----|-----|
| MCU | STM32L412K8Tx |
| RAM | 40 KB，末地址约 `0x2000A000` |
| `END_SRAM_ADDR` | `0x20009FF0` |
| 魔术字 | `0xDEADBEEF` |
| 跳转基址 | `0x1FFF0000` |
| 协议 | 请求 `0x02` / 应答 `0x42`（不变） |

### 1.4 原始跳转要点

1. `HAL_RCC_DeInit()`，关 SysTick  
2. `__disable_irq()`  
3. `__HAL_SYSCFG_REMAPMEMORY_SYSTEMFLASH()`  
4. 取 `0x1FFF0000` 的 MSP 与 Reset 向量并跳转  

### 1.5 原始局限

标志地址紧贴 `_estack`（约 16 字节）。依赖“复位后立刻读”才能勉强可用；换更大 RAM 的芯片后，栈更容易踩坏标志。

---

## 2. L432 上的问题（为何原方案直接搬会失败）

芯片换成 **STM32L432KBUx**（128KB Flash / 64KB RAM）后，若只改芯片宏、把 `END_SRAM_ADDR` 改成 `0x2000FFF0`、仍把整段 64KB 当普通 RAM：

| 现象 | 含义 |
|------|------|
| PING / BOOT 有 ACK | 协议与 `set_bootloader` 正常 |
| COM 口不消失 | 复位后**没有**留在 DFU，又跑回应用 |

根因有两层：

1. **栈覆盖魔术字**  
   `_estack=0x20010000` 与 `END_SRAM_ADDR=0x2000FFF0` 只隔 16 字节。  
   `device__check_bootloader()`（O0）入口压栈即可把 `0xDEADBEEF` 盖掉。

2. **跳转 ROM 不完整**  
   早期访问 SYSCFG 未确保时钟；跳转前一直关中断。  
   ROM DFU 可能起不来或立刻退回 Flash 应用。

同事用未移植的 L412 固件上 L432，也常表现为“RAM 标志升级失效”，本质是工程未按 L432 完整适配，而不是 L432 不能用 RAM 标志。

---

## 3. 修复方案（仍沿用原流程骨架）

**不改协议、不改魔术字、不改跳转基址。**  
只修内存布局与跳转实现。

### 3.1 流程（修复后）

与原始相同，增加加固点：

```text
写标志 → __DSB() → 软复位
  → Reset_Handler: check（标志在 BOOTFLAG，不被栈踩）
  → jump:
       HAL_RCC_DeInit / 关 SysTick
       清 NVIC
       打开 SYSCFG 时钟 → Remap
       __enable_irq() → 跳 0x1FFF0000
```

### 3.2 修复要点

| 项 | 修复做法 |
|----|----------|
| 标志地址 | 仍用 `END_SRAM_ADDR=0x2000FFF0` |
| RAM 布局 | `RAM = 64K-16`，`_estack=0x2000FFF0`；末 16 字节独立 `BOOTFLAG` |
| 写/清标志 | 增加 `__DSB()` |
| 跳转 | 开 SYSCFG 钟、清 NVIC、跳转前 `__enable_irq()` |
| 检查时机 | 仍在 `Reset_Handler` 最先执行（与原始一致） |

### 3.3 内存示意

```text
0x20000000  ---- RAM（应用 .data/.bss/堆栈）
                 ...
0x2000FFF0  ---- _estack（栈顶，向下增长）
0x2000FFF0  ---- BOOTFLAG 起（16 字节，NOLOAD，放 0xDEADBEEF）
0x20010000  ---- 物理 RAM 结束
```

### 3.4 验证结论（已实测）

- Windows：`test_dfu_windows.ps1` → COM 消失 → `dfu-util` 刷写 → leave 回应用 → 可再次进 DFU  
- 树莓派 3：`util_boot` → `dfu-util` 刷写 → `/dev/ttyACM0` 恢复  

固件版本字符串现为 `01.00.01`（便于确认已烧新固件）；`sx1302_hal` 若仍期望 `01.00.00` 仅告警，不影响进 DFU。

---

## 4. 明确不改的部分

- 主机命令 `0x02` / `0x42` 与帧格式  
- 魔术字 `0xDEADBEEF`  
- System Memory 基址 `0x1FFF0000`  
- “写标志 + 软复位 + 最早检查”整体策略  

---

## 5. 参考

- `docs/l432_migration_changelog.md` — 本次文件改动明细  
- `PROTOCOL.md` §5  
- ST AN2606 / AN3156  
