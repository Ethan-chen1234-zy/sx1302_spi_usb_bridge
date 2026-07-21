# 温度传感器工作原理与 STTS22H 迁移说明

本文说明本工程当前（STTS751）温度采集如何工作，以及硬件更换为 STTS22H 后软件需要做的变更。

相关代码与配置：

- `Project/RTOS/Task/temperature_task.c` / `.h` — 采集任务与对外接口
- `Project/COM/com_usb.c` — `REQ_GET_STATUS` 上报温度
- `MEMS/Target/custom_mems_conf.h` — I2C 总线绑定
- `Core/Src/custom_bus.c` — `BSP_I2C1_*`
- `Drivers/BSP/Components/stts751/` — STTS751 驱动

硬件参考（RAK5146 等）：

- 原：STTS751-0，I2C 写地址 `0x72`
- 新：STTS22H，Addr 接地 → `0x7E` write / `0x7F` read

---

## 1. 在系统中的角色

MCU 作为 SPI–USB 桥，温度仅作板级状态上报，**不参与射频协议**。

| 项目 | 说明 |
|------|------|
| 总线 | I2C1（典型引脚 PB6 SCL / PB7 SDA） |
| 任务 | FreeRTOS 任务 `TEMPERATURE`（`temperature_task__start`） |
| 周期 | 初始化成功后约每 **30 s** 读一次 |
| 主机获取 | `REQ_GET_STATUS`（`0x01`）→ ACK 中温度字段为 **℃ × 100** 的 int16 |
| 无效值 | 读失败时 ACK 温度为 `0xFFFF` |

对外唯一业务接口（主机侧无需感知芯片型号）：

```c
bool temperature_task__get_temperature_celsius(float *value);
```

返回 `true` 表示 `*value` 为有效摄氏度。

---

## 2. 当前 STTS751 工作原理

### 2.1 地址

工程内：

```c
#define ST_TS751_ADDR1 ( 0x72 )
#define ST_TS751_ADDR2 ( 0x76 )
```

与数据手册一致：STTS751-0 / STTS751-1 在 Addr 特定接法下的 **8 位写地址**。  
HAL `HAL_I2C_Mem_Read/Write` 使用同一套 8 位写地址格式（与 `0x72` 一致）。

任务启动后会在 `0x72` 与 `0x76` 之间轮询尝试，直到某一地址初始化并读温成功。

### 2.2 初始化与周期读

`temperature_task__start` 逻辑概要：

1. 配置 `STTS751_IO_t`：Init/DeInit/ReadReg/WriteReg 绑定到 `CUSTOM_STTS751_0_I2C_*`（即 `BSP_I2C1_*`）
2. `STTS751_RegisterBusIO` → `STTS751_Init` → `STTS751_ReadID` → `STTS751_TEMP_Enable`
3. `STTS751_TEMP_GetTemperature` 得到 float ℃，置 `temperature_status = true`
4. 失败则短延时重试；连续失败超过约 10 次则 `vTaskDelay(portMAX_DELAY)` 挂起任务
5. 成功后每 `TEMPERATURE_GET_PERIOD_MS`（30000）周期读一次；读失败则清 `temperature_status` 回到重初始化

### 2.3 上报路径

`REQ_GET_STATUS` 处理中：

```c
float temperature;
int16_t tmp_int16 = 0xFFFF;  // 默认无有效温度
if (temperature_task__get_temperature_celsius(&temperature)) {
    tmp_int16 = (int16_t)(temperature * 100.0);
}
// 填入 ACK 温度字段
```

协议见 `PROTOCOL.md` §4：温度单位为 **℃×100**。

### 2.4 驱动与寄存器（摘要）

STTS751 使用自有寄存器映射（如温度高低字节、Configuration、Product ID `0xFD` 等），由 `stts751.c` / `stts751_reg.c` 封装。  
**不能**在只改 I2C 地址的情况下直接驱动 STTS22H。

---

## 3. 变更为 STTS22H：差异对照

### 3.1 I2C 地址（与规格书 / 原理图一致）

| 器件 | Addr 条件 | 7-bit | 8-bit write | 8-bit read |
|------|-----------|-------|-------------|------------|
| STTS751-0 | 工程常用接法 | — | **0x72** | — |
| STTS22H | Addr → **GND** | `0x3F` (`0111111`) | **0x7E** | **0x7F** |

STTS22H 另可通过 Addr 接 VDD / 不同上拉电阻选择 `0x70/71`、`0x78/79`、`0x7C/7D`（见 `stts22h.pdf` Table 2）。  
本产品变更目标为 **0x7E / 0x7F**。

软件上传给 HAL 的设备地址应使用 **写地址 `0x7E`**（与现网对 STTS751 传 `0x72` 的方式一致），不要把 0x7E、0x7F 当成两个从设备分别配置。

### 3.2 寄存器与识别（不能复用 STTS751 驱动）

| 项 | STTS751 | STTS22H |
|----|---------|---------|
| WHO / ID | Product ID 等（如 `0xFD`） | **WHOAMI `0x01` = `0xA0`** |
| 温度数据 | 驱动内部换算 | **TEMP_L_OUT `0x06` + TEMP_H_OUT `0x07`**（16-bit 补码） |
| 控制 | Configuration / conversion rate | **CTRL**（one-shot、BDU、IF_ADD_INC、timeout 等） |
| 驱动目录 | `Drivers/BSP/Components/stts751` | 需新驱动或任务内直接读写寄存器 |

温度换算须按 STTS22H 数据手册 **Section 8 How to read temperature data output**（16-bit two’s complement → ℃）。

### 3.3 其它注意点

- STTS22H 默认使能 **SMBus timeout（约 30 ms）**；I2C 事务过慢可能异常，移植时可考虑 CTRL 中 `TIME_OUT_DIS`，或保证访问及时完成。
- 连续读温时注意 BDU（block data update）与先读 LOW 再读 HIGH 的顺序（手册要求）。
- 主机协议 **不必改**：仍通过 `GET_STATUS` 取 ℃×100。

---

## 4. 软件需要做的变更清单

> 以下为迁移任务清单；具体补丁可另开提交。对外保持 `temperature_task__get_temperature_celsius()` 语义不变。

### 4.1 必做

1. **重写 / 替换** `temperature_task.c`  
   - 去掉 `stts751.h` 与 STTS751 对象、双地址轮询  
   - 使用地址 **`0x7E`**  
   - 初始化：读 WHOAMI 确认 `0xA0`，配置 CTRL，使能转换  
   - 周期读 `0x06`/`0x07`，换算为 float ℃，维护 `temperature_status`

2. **驱动**  
   - 增加 STTS22H 驱动（例如 X-CUBE-MEMS1 组件，或精简自写读写）  
   - 工程中加入新源文件；移除或停用不再使用的 `stts751` 编译

3. **总线绑定**  
   - 更新 `MEMS/Target/custom_mems_conf.h`（宏名/Init 绑定），或任务直接调用 `BSP_I2C1_*`  
   - I2C1 引脚与时序若硬件未改，一般可沿用

4. **验证**  
   - PING / 枚举正常  
   - `GET_STATUS` 温度接近环境温度，且随时间变化合理  
   - 故意断线或错误地址时，ACK 温度为 `0xFFFF`，任务按设计重试或挂起

### 4.2 建议同步

| 项 | 说明 |
|----|------|
| 版本号 | `Project/device.h` 中 `VERSION` 体现硬件/固件代际 |
| 文档 / 原理图 | 与 RAK 板卡丝印、Addr 接地一致 |
| L432 移植 | 若同版固件一并换 MCU，与 `docs/dfu_bootloader.md` 中工程迁移一起做 |

### 4.3 不必改

- `PROTOCOL.md` 中 `GET_STATUS` 帧格式  
- `temperature_task__get_temperature_celsius` 的函数签名与“℃、bool 有效”语义  
- SPI / GPIO / 其它 USB 命令（与温感无关）

---

## 5. 变更后目标架构（示意）

```text
USB Host
  GET_STATUS
      ↓
com_usb.c  ← temperature_task__get_temperature_celsius()
      ↓
temperature_task (FreeRTOS)
      ↓
STTS22H 驱动（WHOAMI / CTRL / TEMP_L+H）
      ↓
BSP_I2C1_*  →  I2C1  →  STTS22H @ 0x7E
```

---

## 6. 参考

- 本仓库 `PROTOCOL.md` — §4 REQ_GET_STATUS
- ST *STTS751* datasheet — SMBus 地址（含 72h / 76h）
- ST *STTS22H* datasheet — Table 2 地址定义；Register map；Section 8 读温
- 板卡原理图标注：`STTS751-0 : 0x72` → `STTS22H : 0x7E write, 0x7F read`
