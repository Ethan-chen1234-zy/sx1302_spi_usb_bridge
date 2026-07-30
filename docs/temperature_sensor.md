# 温度传感器工作原理与 STTS22H 迁移说明

本文说明温度采集如何工作，以及 STTS751 → STTS22H 的差异与**已落地**实现要点。

**文件级变更台账：** `docs/stts22h_migration_changelog.md`  
**系统架构：** `docs/architecture.md`

**状态（固件）：已完成迁移。**  
`temperature_task.c` 按 STTS22H 直接使用 `BSP_I2C1_*` 读写寄存器；任务状态机与 `GET_STATUS` 协议与原版一致。原厂 `stts751` 组件已从工程删除（含 `.cproject` include）。

相关代码：

- `Project/RTOS/Task/temperature_task.c` / `.h` — 采集任务（STTS22H）
- `Project/COM/com_usb.c` — `REQ_GET_STATUS` 上报温度
- `Core/Src/custom_bus.c` — `BSP_I2C1_*`（迁移前后均为实际 I2C 实现）

硬件：

- 原：STTS751-0，I2C 写地址 `0x72`（或轮询 `0x76`）
- 现：STTS22H，Addr 接地 → 写地址 **`0x7E`** / 读 `0x7F`

---

## 1. 在系统中的角色

MCU 作为 SPI–USB 桥，温度仅作板级状态上报，**不参与射频协议栈**（主机可用该温度做 RSSI 补偿等）。

| 项目 | 说明 |
|------|------|
| 总线 | I2C1（典型 PB6 SCL / PB7 SDA） |
| 任务 | FreeRTOS `TEMPERATURE` |
| 周期 | 成功后约每 **30 s** |
| 主机 | `REQ_GET_STATUS` → 温度字段 **℃×100** 的 int16 |
| 无效 | `0xFFFF`（主机常显示约 `-0.0℃`） |

对外接口不变：

```c
bool temperature_task__get_temperature_celsius(float *value);
```

---

## 2. 原 STTS751 路径（历史）

### 2.1 结构

```text
temperature_task
  → stts751 原厂组件（stts751.h）
  → custom_mems_conf.h 宏把 IO 指到 BSP_I2C1_*
  → custom_bus.c
  → 器件 @ 0x72 / 0x76
```

任务在两地址间轮询；`RegisterBusIO` → `Init` → `ReadID` → `TEMP_Enable` → `GetTemperature`。  
温度由驱动按 STTS751 高/低字节格式换算（约 `/256` 语义）。

### 2.2 控制流（现仍保持）

- 未就绪：探测失败则 100ms 重试；连续失败 >10 → `portMAX_DELAY` 挂起  
- 就绪：每 30s 读一次；读失败则回到未就绪  
- `GET_STATUS` 只读缓存，不直接访问 I2C  

---

## 3. STTS22H 差异（手册要点）

| 项 | STTS751 | STTS22H |
|----|---------|---------|
| 接口 | SMBus 2.0（工程用 HAL I2C） | I²C / SMBus 3.0（工程仍用 HAL I2C） |
| 写地址（本产品） | `0x72` / `0x76` | **`0x7E`**（Addr→GND） |
| 识别 | Product ID `0xFD` 等 | **WHOAMI `0x01` = `0xA0`** |
| 温度寄存器 | `0x00` / `0x02` | **`0x06` / `0x07`** |
| 换算 | 整数+小数位格式 | **16-bit 补码 / 100** → ℃ |
| 控制 | Configuration / rate | **CTRL**：one-shot、IF_ADD_INC、TIME_OUT_DIS 等 |

**不能**只改地址复用 `stts751` 驱动。

---

## 4. 已实现方案（当前固件）

### 4.1 访问路径

```text
USB Host  GET_STATUS
    ↓
com_usb.c  ← temperature_task__get_temperature_celsius()
    ↓
temperature_task（状态机同原版）
    ↓
BSP_I2C1_* → I2C1 → STTS22H @ 0x7E
  WHOAMI → CTRL one-shot → STATUS.BUSY → TEMP_L/H → /100.0f
```

未引入独立 `Drivers/BSP/Components/stts22h`；寄存器访问写在 `temperature_task.c` 内，以减小变更面。

### 4.2 相对原任务的代码差异

| 保留 | 变更 |
|------|------|
| 30s / 失败重试 / >10 挂起 | 地址固定 `0x7E` |
| `get_temperature_celsius` 语义 | WHOAMI + one-shot + 16-bit/100 |
| `com_usb` / PROTOCOL | `#include custom_bus.h`，不再 include `stts751.h` |

### 4.3 未改文件（有意）

- `custom_mems_conf.h` — 宏已无调用方  
- `com_usb.c`、`PROTOCOL.md`、Host `sx1302_hal`  
- I2C1 引脚与 `custom_bus.c` 实现  

---

## 5. 验证方法

```bash
./chip_id -u -d /dev/ttyACM0
```

期望：新板温度接近环境且会变化；旧 STTS751 固件在新板上应为 `-0.0`。

---

## 6. 参考

- `docs/stts22h_migration_changelog.md` — 文件级变更与验证台账  
- `PROTOCOL.md` §4  
- ST *STTS22H* / *STTS751* datasheet  
- 原理图：`STTS751-0 : 0x72` → `STTS22H : 0x7E / 0x7F`  
