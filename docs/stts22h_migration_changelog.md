# STTS751 → STTS22H 迁移：修改记录

记录 **温度传感器从 STTS751 迁到 STTS22H** 的原因、实现方式、文件改动与验证结果。  
原理与差异对照见 `docs/temperature_sensor.md`；系统架构见 `docs/architecture.md`。

---

## 1. 变更背景

| 项 | 说明 |
|----|------|
| 硬件 | 板卡温感由 STTS751 更换为 STTS22H（Addr 接地 → I2C 写地址 `0x7E`） |
| 现象 | 旧固件在新板上 `GET_STATUS` 温度为 `-0.0℃`（ACK `0xFFFF`）；旧板 STTS751 正常约 28℃ |
| 原因 | 寄存器映射、识别方式、温度换算均不同，不能只改 I2C 地址复用 `stts751` 驱动 |
| 目标 | 最小变更恢复有效读温；**任务状态机 / USB 协议 / Host 工具不变** |

版本语境：固件 `VERSION` 已为 `01.00.01`（与 L432 迁移同代）；Host 期望 `01.00.00` 时会出现 WARNING，不阻断。

---

## 2. 设计原则

1. **对外不变**：`temperature_task__get_temperature_celsius()`、`REQ_GET_STATUS`（℃×100 / `0xFFFF`）不变。  
2. **控制流不变**：30s 周期、失败 100ms 重试、连续失败 >10 次 `portMAX_DELAY` 挂起（与原 STTS751 任务一致）。  
3. **仅换芯片访问**：地址 / WHOAMI / CTRL one-shot / TEMP 16-bit÷100。  
4. **总线层复用**：仍用 `Core/Src/custom_bus.c` 的 `BSP_I2C1_*`（与原先经宏间接调用的是同一实现）。  
5. **不强制引入** X-CUBE STTS22H 全套组件（减少依赖与 diff）；未改 `custom_mems_conf.h`（任务不再走该宏层）。

---

## 3. 原架构 vs 现架构

### 3.1 原（STTS751）

```text
temperature_task.c
  #include "stts751.h"
  #include "custom_mems_conf.h"   // CUSTOM_STTS751_0_I2C_* → BSP_I2C1_*
  STTS751_IO_t 函数指针表
    → STTS751_RegisterBusIO / Init / ReadID / TEMP_Enable / GetTemperature
        → BSP_I2C1_*（custom_bus.c）
            → 器件 @ 0x72 或 0x76
```

### 3.2 现（STTS22H）

```text
temperature_task.c
  #include "custom_bus.h"
  stts22h_bus_init / check_id / read_temperature_celsius
    → 直接 BSP_I2C1_Init / ReadReg / WriteReg
        → 器件 @ 0x7E
```

说明：`custom_bus.c` **前后都在用**；现只是去掉 STTS751 组件与 `custom_mems_conf` 间接层。

---

## 4. 芯片侧访问细节（实现记录）

| 步骤 | 寄存器 / 操作 | 说明 |
|------|----------------|------|
| 总线初始化 | `BSP_I2C1_Init()` | 仅首次成功后置 `i2c_ready` |
| 识别 | 读 `WHOAMI(0x01)`，期望 `0xA0` | 失败则视为未就绪 |
| 停机 | 写 `CTRL(0x04)=0` | 手册要求切换模式前先 power-down |
| 触发 | 写 CTRL：`IF_ADD_INC \| TIME_OUT_DIS \| ONE_SHOT` | 关 SMBus timeout；地址自增；单次转换 |
| 等待 | 延时 2ms 后轮询 `STATUS(0x05).BUSY`，最长约 100ms | 避免 one-shot 后立刻读到触发前空闲态 |
| 读数 | 从 `TEMP_L_OUT(0x06)` 连读 2 字节 | L 在前、H 在后 |
| 换算 | `int16_t raw / 100.0f` → ℃ | 手册 Section 8，100 LSB/℃ |

与 STTS751 换算差异：旧为高/低字节分数格式（驱动内约 `/256` 语义）；新为 **16-bit 补码 /100**。

---

## 5. 任务状态机（与原逻辑对齐）

```text
temperature_status = false
循环:
  未就绪:
    bus_init → WHOAMI → one-shot 读温
    成功 → status=true，count_fail=0，延时 30s
    失败 → count_fail++；>10 → portMAX_DELAY；否则 100ms
  已就绪:
    周期读温；失败则 status=false
    延时 30s
```

相对原任务的唯一结构性差异：不再在 `0x72/0x76` 间切换地址（STTS22H Addr=GND 固定 `0x7E`）。

---

## 6. 文件改动明细

| 文件 | 动作 | 改动要点 | 原因 |
|------|------|----------|------|
| `Project/RTOS/Task/temperature_task.c` | **修改** | 去掉 `stts751`；直接 `BSP_I2C1_*` 访问 STTS22H；保留原状态机 | 芯片迁移本体 |
| `Project/RTOS/Task/temperature_task.h` | 未改 | 仍导出 `start` / `get_temperature_celsius` | 上层无感 |
| `Project/COM/com_usb.c` | 未改 | 仍读任务缓存填 ACK | 协议不变 |
| `MEMS/Target/custom_mems_conf.h` | 清理 | 去掉 STTS751 宏别名；仅保留 bus 头 | 任务不再使用该绑定 |
| `Core/Src/custom_bus.c` | 未改 | I2C1 BSP | 继续复用 |
| `Drivers/BSP/Components/stts751/*` | **删除** | 源文件与头文件移除；`.cproject` Debug/Release 去掉 include | 减小 Flash、避免误用 |
| `docs/temperature_sensor.md` | 更新 | 标明已迁移、实现路径 | 与代码一致 |
| `docs/stts22h_migration_changelog.md` | 新增 | 本文件 | 修改记录 |

**未改（有意）：** `PROTOCOL.md`、Host `sx1302_hal`、`device.h` VERSION（沿用 L432 代 `01.00.01`）、CubeIDE 工具链。

---

## 7. 验证记录

| 场景 | 结果 |
|------|------|
| 旧板 STTS751 + 旧/匹配固件 | `temperature` ≈ 28℃，正常 |
| 新板 STTS22H + 旧 STTS751 固件 | `temperature: -0.0oC`（无效） |
| 新板 STTS22H + 本迁移固件 | `D/V01.00.01`，温度约 29–31℃，连续读取有变化 |
| Host | `./chip_id -u -d /dev/ttyACM0` 即可；可能 WARNING 版本不匹配 |

建议回归：PING、GET_STATUS、SPI/`chip_id` EUI、DFU（与温感无关但同固件包）。

---

## 8. 已知后续（非本次必做）

| 项 | 说明 |
|----|------|
| 从工程移除 `stts751` 源文件/include | **已完成**：目录已删，`.cproject` include 已去 |
| 引入官方 `stts22h` 组件 + 恢复 `custom_mems_conf` 宏层 | 仅当规范要求与原 MEMS 架构完全一致时 |
| 同步 Host `mcu_version_string` → `01.00.01` | 消除 WARNING（可选） |
| Release 构建交付 | 显示 `V01.00.01`，避免长期跑 Debug 的 `D` 前缀 |
| CubeMX 再生成 | `.ioc` 仍可能带 X-CUBE-MEMS1/STTS751 元数据；再生成后勿自动加回 `stts751` 源码 |

---

## 9. 参考

- `docs/temperature_sensor.md` — 原理与手册对照  
- `docs/l432_migration_changelog.md` — MCU/DFU 迁移台账  
- `PROTOCOL.md` §4 — `REQ_GET_STATUS`  
- ST *STTS22H* datasheet — Table 2 地址；Register map；Section 8 读温  
- ST *STTS751* datasheet — 原地址 `72h`/`76h` 与寄存器  
