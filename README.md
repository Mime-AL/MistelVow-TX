# MistelVow-TX

ESP32-C5 ESP-NOW 广播发射端 —— 无线引闪器发射机固件。

基于 ESP-IDF 的 ESP-NOW 广播发射工程：GPIO 中断触发实时引闪广播，AT 指令经 UART 配置设备参数，全部配置存于 NVS。接收端见 [MistelVow-RX](https://github.com/Mime-AL/MistelVow-RX)。

| 支持芯片 | ESP32-C5 |
| -------- | -------- |

## 功能特性

- **ISR 触发实时广播**：GPIO 中断调用 `espnow_trigger_broadcast()`，精简引闪包（14B）已预计算缓存，中断路径零 HMAC 计算，延迟仅几十微秒
- **应用层 HMAC-SHA256 鉴权**：20 字符 Base62 PSK 作为 HMAC key（PSA Crypto），链路层不加密（广播不支持），10 字节 hash 附在载荷之后
- **双格式广播帧**：精简引闪包 14B（gro=0，ISR 触发）/ 完整带参包 19B（gro=1，AT+TEST、AT+SENDPWR 及配置设置包现场构帧）
- **AT 指令集**：UART1（IO3=TX, IO4=RX, 115200 8N1），覆盖 PSK / DEVID / RADIO / EPOCH / 通道开关功率 / 造型灯 / 预设 / 电量 / 信道扫描
- **AT+SCAN 三阶段信道扫描**：802.11 promiscuous + BLE + 802.15.4，RSSI 加权，返回最空闲三个信道
- **NVS 持久化**：5 组预设（pre0–pre4）+ 当前配置（chcfg），造型灯（lamp）不持久化，重启清零
- **空口速率**：HT20 MCS3 LGI（26 Mbps），穿墙更稳

## 硬件

- **ESP32-C5-HF4**（内置 4MB flash，无外挂）
- 自定义分区表 `partitions.csv`（factory 0x3F0000），首次烧录需 `idf.py erase_flash`
- UART1 外置串口屏（HMI）：IO3=TX, IO4=RX；UART0 保留为调试终端

## 目录结构

```
├── main/
│   ├── espnow_example_main.c   主逻辑：NVS → WiFi → ESP-NOW → ISR 广播任务 + AT 任务
│   ├── espnow_example.h        WiFi mode 宏 + espnow_trigger_broadcast() 对外接口
│   ├── broadcast.h/c           广播帧打包（载荷 + HMAC-SHA256）
│   ├── at_cmd.h/c              UART AT 指令解析器
│   ├── channel_scan.h/c        AT+SCAN 三阶段信道扫描
│   ├── nvs_storage.h/c         NVS 键值对 load/save
│   ├── Kconfig.projbuild       编译期默认配置（默认 PSK、信道等）
│   └── CMakeLists.txt
├── docs/
│   ├── Implementation.md       实现文档（架构 / 协议 / 存储 / 触发机制）
│   ├── ATProtocol.md           AT 指令协议完整说明
│   └── BroadcastProtocol.xlsx  广播帧格式
├── partitions.csv              自定义分区表
└── sdkconfig.defaults          默认配置（BT BLE-only、SW coexist、4MB flash）
```

## 编译烧录

```bash
idf.py set-target esp32c5
idf.py menuconfig        # 确认 ESPNOW_DEFAULT_PSK 为 20 字符 Base62
idf.py erase_flash       # 分区表变化后首次烧录必须擦除
idf.py flash monitor
```

ESP-IDF 6.1.1+，HMAC 走 PSA Crypto（`psa/crypto.h`）。

## 广播帧格式（简要）

```
完整载荷 9B (gro=1, 19B 传输):              精简载荷 4B (gro=0, 14B 传输):
  bit  0- 3  Device ID (4)                   相同字段
  bit  4-15  Epoch (12)
  bit 16-23  Counter (8)
  bit 24-31  Channel state + flash
             bit24 = gro, bit25-29 = CH A-E 开关,
             bit30 = flash(0=引闪 1=不引闪), bit31 = 0
  bit 32-71  CH A-E output level 各 1B        ← 仅 gro=1
             [fine:2 | lamp:1 | coarse:5]

hash: HMAC-SHA256(PSK, 载荷) 前 10 字节附在载荷之后
```

详见 `docs/BroadcastProtocol.xlsx` 与 `docs/Implementation.md`。

## AT 指令速览

| 指令 | 说明 |
| ---- | ---- |
| `AT+PSK=` / `AT+PSK?` | 设置/查询 20 字符 Base62 PSK |
| `AT+DEVID=` / `AT+DEVID?` | 设置/查询设备 ID（0-15） |
| `AT+RADIO=` / `AT+RADIO?` | 设置/查询频率（24/5 GHz）与 WiFi 信道（互锁） |
| `AT+EPOCHADD` | epoch 自加 |
| `AT+CONT?` | 查询 epoch + counter |
| `AT+TEST` | 发一帧引闪带参广播（gro=1, flash=0） |
| `AT+SENDPWR` | 发一帧非引闪带参广播（gro=1, flash=1） |
| `AT+BATT?` | 查询电量（暂固定 100%） |
| `AT+CHSTAT=` / `AT+QCHSTAT=` | 通道 A-E 开关 |
| `AT+CHPWR=` / `AT+QCHPWR=` | 通道功率（粗调 0-9 / 细调 0-2） |
| `AT+LAMP=` / `AT+QLAMP=` | 造型灯开关（RAM only，不持久化） |
| `AT+PRELOAD=` / `AT+PRESAVE=` | 预设读取 / 保存（槽位 1-5） |
| `AT+SCAN` | 三阶段信道扫描，返回最空闲三个信道 |

ESP32 不返回 `OK`/`ERROR`，直接发 HMI 控件指令，每条以 `0xFF 0xFF 0xFF` 结尾。完整协议见 `docs/ATProtocol.md`。

## 对外触发接口

```c
#include "espnow_example.h"

void my_gpio_isr(void *arg) {
    espnow_trigger_broadcast();   // ISR-safe，每次调用发一帧
}
```
