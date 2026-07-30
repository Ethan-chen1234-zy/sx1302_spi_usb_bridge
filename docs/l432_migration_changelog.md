# L432 迁移与 DFU 修复：修改记录

记录 **本次从 STM32L412 → STM32L432 + DFU 修复** 的流程，以及每个文件改动的内容与原因。  
方案原理见 `docs/dfu_bootloader.md`（只含原始方案 / 修复方案）。

---

## 1. 为什么改动看起来很多？

一次完整迁移包含三类工作，所以 `git status` 会显得“很多”：

| 类别 | 说明 | 典型文件 |
|------|------|----------|
| A. MCU 换型 | CubeIDE/CubeMX 换芯片后，startup、CMSIS 头、ld、ioc、工程宏必须换 | `startup_*.s`、`stm32l4xx.h` 系列、`.ld`、`.ioc`、`.cproject` |
| B. DFU 修复 | 原方案在 L432 上失败，修标志区与 jump | `device.c`、`.ld`、`.cproject` |
| C. 工程整理 | 删 CubeMX 误生成/临时文件，补测试与文档 | 根目录 `Src/`/`Inc/`、`_tmp_*`、`tools/`、`docs/` |

其中 **A 类删旧加新**（如删 `stm32l412xx.h` 上万行、加 `stm32l432xx.h`）会让 diff 统计很大，但属于换芯片的正常替换，不是业务逻辑大重构。

---

## 2. 本次工作流程（已完成）

```text
1. 分析 L412 DFU 原理与 L432 差异
2. CubeIDE 1.2.0 + FW_L4 V1.14.0 将工程目标改为 STM32L432KBUx
3. 恢复自定义代码结构（Core/Project/USB_DEVICE），避免 CubeMX 覆盖
4. 适配链接脚本 / END_SRAM_ADDR / startup 补丁
5. Windows 实测：有 ACK 但不进 DFU → 定位栈踩标志 + jump 不完整
6. 实施 BOOTFLAG 分区 + jump 加固 + 版本号 01.00.01
7. 验证：
     - Windows：脚本进 DFU + dfu-util 刷写 + 再进 DFU
     - 树莓派 3：util_boot + dfu-util 刷写成功
8. 收紧为最小 diff（去掉 main 二次 check；`.ioc` 仅改 MCU/封装，保留 MEMS）
9. 清理冗余临时文件，整理文档
```

**未在本次完成**：温度传感器 STTS751 → STTS22H（已另做，见 `docs/stts22h_migration_changelog.md` / `docs/temperature_sensor.md`）。

---

## 3. 文件改动明细

### 3.1 工程与芯片配置

| 文件 | 动作 | 改动要点 | 原因 |
|------|------|----------|------|
| `.cproject` | 修改 | MCU→`STM32L432KBUx`；宏 `STM32L432xx`；`END_SRAM_ADDR=0x2000FFF0`；链接脚本→`STM32L432KBUX_FLASH.ld`；恢复原 source/include 路径 | 编译目标与 DFU 标志地址对齐 L432 |
| `CoreCell_USB.ioc` | 修改 | MCU→`STM32L432KBUx`；工程名仍 `CoreCell_USB`；`MainLocation=Core/Src` | CubeMX 与实物芯片一致，保持原工程目录习惯 |
| `.mxproject` | 新增 | CubeMX 生成元数据（含 `STM32L432xx`） | IDE/CubeMX 打开工程所需 |

### 3.2 启动与链接（换芯片核心）

| 文件 | 动作 | 改动要点 | 原因 |
|------|------|----------|------|
| `Core/Startup/startup_stm32l412k8tx.s` | 删除 | 旧 L412 startup | 不再编译 L412 |
| `Core/Startup/startup_stm32l432kbux.s` | 新增 | L432 vector；`Reset_Handler` 首行 `bl device__check_bootloader` | 芯片匹配 + 保留 Semtech DFU 检查 |
| `STM32L412K8TX_FLASH.ld` | 删除 | 旧 64K Flash / 40K RAM | 规格不符 |
| `STM32L432KBUX_FLASH.ld` | 新增 | Flash 128K；`RAM=64K-16`；独立 `BOOTFLAG@0x2000FFF0`；`.boot_flag (NOLOAD)` | 匹配 L432 容量，并隔离 DFU 魔术字与栈 |
| `Drivers/.../stm32l412xx.h` | 删除 | L412 CMSIS 设备头 | 换芯片 |
| `Drivers/.../stm32l432xx.h` | 新增 | L432 CMSIS 设备头 | 换芯片 |

### 3.3 DFU 逻辑修复

| 文件 | 动作 | 改动要点 | 原因 |
|------|------|----------|------|
| `Project/device.c` | 修改 | 写/清标志后 `__DSB()`；`jump_bootloader`：开 SYSCFG 钟、清 NVIC、跳转前 `__enable_irq()`，失败则 `while(1)` | 防止标志未写完；修复 L432 进 ROM DFU 失败 |
| `Project/device.h` | 修改 | `VERSION` `01.00.00` → `01.00.01` | 主机 PING 可确认已烧新固件 |

### 3.4 测试与文档

| 文件 | 动作 | 改动要点 | 原因 |
|------|------|----------|------|
| `tools/test_dfu_windows.ps1` | 新增 | Windows 上 PING→BOOT→检查 COM 是否消失 | 无树莓派/无 `util_boot` 时也能回归 DFU |
| `docs/dfu_bootloader.md` | 重写 | 只保留原始方案 + 修复方案 | 方案与改动清单分离，便于阅读 |
| `docs/l432_migration_changelog.md` | 新增 | 本文件 | 记录流程与文件级原因 |

---

## 4. 关键参数对照（便于 Code Review）

| 参数 | L412 原工程 | 本提交（L432） |
|------|-------------|----------------|
| MCU | STM32L412K8Tx | STM32L432KBUx |
| Flash / RAM | 64K / 40K | 128K / 64K（可用 64K−16） |
| `END_SRAM_ADDR` | `0x20009FF0` | `0x2000FFF0` |
| `_estack` | `0x2000A000` | `0x2000FFF0` |
| BOOTFLAG | 无独立区 | `0x2000FFF0..0x2000FFFF` |
| 固件版本串 | `01.00.00` | `01.00.01` |
| 协议命令 | `0x02`/`0x42` | 不变 |

---

## 5. 建议提交说明（若需要 commit）

可按一次提交概括：

```text
migrate MCU to STM32L432 and fix software DFU entry

Switch project from L412 to L432 (startup, CMSIS, linker, ioc, macros),
reserve BOOTFLAG RAM so the DFU magic is not clobbered by stack, harden
system-memory jump, and add Windows DFU test script. Verified with
dfu-util on Windows and Raspberry Pi 3 util_boot.
```

温度传感器更换请另开提交，勿与本 DFU/MCU 迁移混在一起。
