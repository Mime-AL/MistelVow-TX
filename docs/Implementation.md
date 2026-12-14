# MistelVow-TX 实现文档

> ESP32-C5 ESP-NOW 广播发射端。本文档描述当前代码的架构、协议、存储和实时触发机制。
> 协议细节见 `BroadcastProtocol.xlsx`，AT 指令见 `ATProtocol.md`。

---

## 1. 模块结构

```
main/
├── espnow_example_main.c   主逻辑：NVS 加载 → WiFi → ESP-NOW 初始化 → ISR 广播任务 + AT 任务
├── espnow_example.h        WiFi mode 宏 + espnow_trigger_broadcast() 对外接口
├── nvs_storage.h/c         NVS 键值对定义 + load_all / save_all
├── broadcast.h/c           广播帧打包（载荷 + HMAC-SHA256 hash）
├── at_cmd.h/c              UART AT 指令解析器（全部指令族）
├── channel_scan.h/c        AT+SCAN 信道扫描（promiscuous 模式收帧统计）
├── Kconfig.projbuild       编译期默认配置（默认 PSK、信道等）
└── CMakeLists.txt          依赖: nvs_flash esp_event esp_netif esp_wifi mbedtls
```

## 2. 运行时架构

```
app_main
  ├─ nvs_flash_init()
  ├─ psa_crypto_init()                     ← HMAC-SHA256 需要（ESP-IDF 6.x PSA API）
  ├─ nvs_storage_init() + load_all()       ← 全部配置从 NVS 载入 RAM（device_cfg_t s_cfg）
  ├─ wifi_init(s_cfg.wifi_ch)
  ├─ espnow_init()                         ← 广播 peer（encrypt=false），建触发队列和最高优先级任务
  ├─ rebuild_frame_cache()                 ← 预计算第一帧（含 HMAC）
  ├─ at_cmd_set_test_sender / set_cfg_changed_cb
  └─ at_cmd_start()                        ← UART AT 任务
```

### 全局配置（RAM，device_cfg_t）

```c
typedef struct {
    uint8_t  psk[20];        // 20 字符 Base62，HMAC-SHA256 的 key
    uint32_t epoch;          // 帧内 12 bit
    uint8_t  counter;        // 帧内 8 bit，每次广播后自增
    uint8_t  devid;          // 4 bit，0-15
    uint8_t  freq;           // 24 或 5（GHz）
    uint8_t  wifi_ch;        // WiFi 信道号
    ch_cfg_t ch[5];          // A-E 通道：{onoff, coarse 0-9, fine 0-2, lamp 0/1}
} device_cfg_t;
```

**gro / flash 不再是配置项**：帧内 bit24（gro）与 bit30（flash）由实际传输决定——
ISR 触发 → gro=0, flash=0（精简引闪包 14B，唯一被预计算缓存的帧）；
`AT+TEST` → gro=1, flash=0（引闪带参数 19B）；
`AT+SENDPWR` / `AT+LAMP=` / `AT+PRELOAD=` / `AT+CHPWR=` / `AT+CHSTAT=` 设置包 → gro=1, flash=1（非引闪带参数 19B，发送时现场构帧）。`AT+GRO` 已弃用（响应 `UNK command`）。`gro` 也已从 NVS 中移除。

**lamp 不持久化**：`ch_cfg_t.lamp` 只在 RAM 中有效，`nvs_storage_load_all()` 每次启动强制清零，`nvs_storage_set_chcfg()` 写 NVS 前将 lamp 清零，重启后所有造型灯默认关闭。

**持久化策略**：AT 指令只修改 RAM 中的 `s_cfg`，不写 NVS。关机时（时序待设计）调用 `nvs_storage_save_all(&s_cfg)` 一次性写入。启动时 `load_all` 读回，首次启动用 Kconfig 默认值写入。

## 3. NVS 键值对（namespace `mistelvow`）

| Key | 类型 | 内容 |
|-----|------|------|
| `psk` | blob 20B | Base62 PSK（HMAC key） |
| `epoch` | u32 | epoch |
| `counter` | u8 | 8bit 广播计数器 |
| `devid` | u8 | 设备 ID 0-15 |
| `freq` | u8 | 24 或 5 |
| `wich` | u8 | WiFi 信道号 |
| `chcfg` | blob 20B | 5 × `{onoff, coarse, fine, lamp}`（写入 NVS 时 lamp 被清零，不持久化） |
| `pre0`–`pre4` | blob 20B ×5 | 5 组预设（slot 1-5），每组 5 × `{onoff, coarse, fine, lamp}`，lamp 写入时清零；与 `chcfg` 独立维护 |

## 4. 广播帧格式（见 BroadcastProtocol.xlsx）

MSB 优先打包（`bcast_put_bits` 按 bit 偏移写入）：

```
完整载荷 9B (72 bit, gro=1):              精简载荷 4B (32 bit, gro=0):
  Byte1  bit  0- 3  Device ID (4)           相同字段
         bit  4- 7  Epoch 高 4 bit
  Byte2  bit  8-15  Epoch 低 8 bit（共 12 bit）
  Byte3  bit 16-23  Counter (8)
  Byte4  bit 24-31  Channel state + flash (8)
              bit24    = gro（是否带功率，由实际传输决定，见下）
              bit25-29 = CH A-E 开关
              bit30    = flash：0=触发闪光（ISR 触发、AT+TEST），1=不闪光（配置传输）
              bit31    = 恒为 0
  Byte5  bit 32-39  CH A output level 1B [fine:2|lamp:1|coarse:5]   ← 仅 gro=1
  Byte6  bit 40-47  CH B output level 1B [fine:2|lamp:1|coarse:5]
  Byte7  bit 48-55  CH C output level 1B [fine:2|lamp:1|coarse:5]
  Byte8  bit 56-63  CH D output level 1B [fine:2|lamp:1|coarse:5]
  Byte9  bit 64-71  CH E output level 1B [fine:2|lamp:1|coarse:5]

hash: HMAC-SHA256(PSK, 实际载荷) 取前 10 字节，追加在载荷之后
传输长度: gro=0 → 14 字节（4+10，HMAC 从 Byte5 开始）；gro=1 → 19 字节（9+10，HMAC 从 Byte10 开始）
```

- gro/flash 由实际传输决定，不存配置：ISR 触发 = gro0/flash0（14B 精简引闪包，**唯一预计算缓存的帧**）；AT+TEST = gro1/flash0（19B 引闪带参数）；AT+SENDPWR 及 AT+LAMP=/PRELOAD=/CHPWR=/CHSTAT= 设置包 = gro1/flash1（19B 非引闪配置传输，任务上下文现场构帧）

- output level 每字节位布局：高 2 bit = fine（精调 0-2），中间 1 bit = lamp（造型灯，1=开 0=关），低 5 bit = coarse（粗调 0-9，原 6 bit 缩减为 5 bit）
- flash 位（bit30）：该设备为闪光灯引闪器，触发闪光（bit=0）是正常广播状态；传输配置而不闪光时置 1（用于开关造型灯、精简包设置功率等场景）

- HMAC 用 PSA Crypto：`psa_mac_compute(PSA_ALG_HMAC(PSA_ALG_SHA_256))`（ESP-IDF 6.1.1 的 mbedTLS 3.6 无公开 `mbedtls/sha256.h`，只能走 PSA）
- PSK 为 CSPRNG 生成的 20 字符 Base62，直接作为 HMAC key，无需 KDF 派生（高熵随机串 + 单一用途）
- ESP-NOW 链路层不加密（广播不支持），`esp_now_set_pmk()` 不调用，鉴权完全靠应用层 HMAC

## 5. ISR 触发的实时广播

**只有 ISR 触发帧**（精简引闪包 gro=0 flash=0，14B）在参数确定期间**预计算并缓存**（`s_frame`），中断路径上零 HMAC 计算；带参数广播（gro=1，AT+TEST / AT+SENDPWR / 配置设置包）在任务上下文现场构帧发送：

```
GPIO ISR ──► espnow_trigger_broadcast()        [IRAM_ATTR, ISR-safe]
              │  xQueueSendFromISR + portYIELD_FROM_ISR
              ▼
最高优先级任务 (configMAX_PRIORITIES-1)
  ├─ send_cached_frame()     热路径：临界区拷贝 14B 缓存 → esp_now_send，无 HMAC
  └─ after_send()            counter++（临界区）→ rebuild_frame_cache()（任务上下文算 HMAC，为下次准备）

AT 任务路径（AT+TEST gro1/flash0；AT+SENDPWR、AT+LAMP=、AT+PRELOAD=、AT+CHPWR=、AT+CHSTAT= 为 gro1/flash1）:
  send_frame(gro, flash)  快照 cfg → bcast_build_frame（现场 HMAC）→ esp_now_send → after_send()
```

- **空口速率**：ESP-NOW 广播 peer 固定为 **HT MCS3 LGI**（`esp_now_set_peer_rate_config`：
  `WIFI_PHY_MODE_HT20` + `WIFI_PHY_RATE_MCS3_LGI`，20MHz 下 26 Mbps，长保护间隔 800ns，
  距离/穿墙更稳；WiFi 协议位显式含 11N（`esp_wifi_set_protocol`，LONG_RANGE 关闭时为 11B/G/N）
- 中断到 `esp_now_send` 的延迟 = 一次上下文切换 + 最长 19B 拷贝，典型几十微秒
- `esp_now_send` 和 HMAC 都不是 ISR-safe，所以 ISR 只投递事件
- counter 在**发完之后**才自增并重建缓存，接收方看到的 counter 严格递增且与 HMAC 一致
- 触发队列满（>6 连发）会丢事件，如需高频连发可加大队列或改为覆盖模式

对外接口（在 GPIO ISR 中调用）：

```c
#include "espnow_example.h"
void my_gpio_isr(void *arg) { espnow_trigger_broadcast(); }
```

### 锁设计（单核 C5，临界区 = 关中断）

- `s_cfg_lock`（portMUX_TYPE）保护 `s_cfg`：临界区内只做字段写 / counter++ / 快照 memcpy
- `s_frame_lock` 保护帧缓存：临界区内只做最长 19B 拷贝
- UART 打印、HMAC、`esp_now_send` 全部在临界区外；两把锁不嵌套持有

## 6. AT 指令（外置 UART1 @ 115200 8N1：IO3 = TX，IO4 = RX）

AT 指令走外置串口 UART1（`main/at_cmd.c` 内 `uart1_init()` 配置：`uart_set_pin(UART_NUM_1, TX=3, RX=4)`，115200 8N1，无流控）。
UART0 console（sdkconfig 默认 `CONFIG_ESP_CONSOLE_UART_NUM=0`）保留为调试终端：UART1 收到的每行指令与发出的每条响应都会以字符串形式 `ESP_LOGI` 镜像到调试终端（`UART1 RX: ...` / `UART1 TX: ...`），方便对照调试。

ESP32 作为从机，不返回 `OK`/`ERROR` 文本，而是直接发 HMI 控件指令，**每条指令以 `0xFF 0xFF 0xFF` 结尾**（见 `docs/ATProtocol.md`）：

| 指令 | 响应（HMI 控件指令） | 说明 |
|------|------|------|
| `AT+PSK=<20 Base62>` / `AT+PSK?` | `Warning.txt=""` / `Warning.txt="Parameter NG"`；查询回 `PSK_1.txt="?????"` … `PSK_4.txt="?????"`（20 字符切成 4×5） | 改 RAM，关机才写 NVS |
| `AT+DEVID=<0-15>` / `AT+DEVID?` | `Warning.txt=""` / NG；查询回 `c3.val,c2.val,c1.val,c0.val`（c0=MSB bit3，c3=LSB bit0，按 c3→c0 顺序发） | |
| `AT+RADIO=<24\|5>,<ch>` / `AT+RADIO?` | `Warning.txt=""` / NG；查询回 `Freq.txt="2.4G"\|"5G"` + `Band.txt="<ch>"` | 频率与信道互锁：24(2.4GHz)→ch 1-13，5(5GHz)→36,40,44,48,149,153,157,161,165，组合非法 NG |
| `AT+EPOCHADD` | 成功：`Epc.val=<新epoch>` + `Warning.txt=""`；epoch 低 12 位全 1 时 `Warning.txt="counter runout"` | epoch++ 并刷新 Epc 控件 |
| `AT+CONT?` | `Epc.val=<epoch>` + `cont.val=<counter>` | |
| `AT+TEST` | `Warning.txt=""`；失败 `Warning.txt="counter runout"` / `"channel off"` | **实际发送一帧引闪带参数广播**（gro=1, flash=0, 19B，现场构帧） |
| `AT+SENDPWR` | 同 `AT+TEST` | **发送一帧非引闪带参数广播**（gro=1, flash=1, 19B，现场构帧） |
| `AT+BATT?` | `BATT.txt="100%"` | 电量百分比，暂未接 ADC，固定 100 |
| `AT+CHSTAT=<A-E>,<p>` / `AT+QCHSTAT=<A-E>` | `Warning.txt=""` / NG；查询回 `?M.val`=channel bit（0=关,1=开） | AT 参数 p 与 channel bit 相反：p=1→bit=0 关闭（控件 ?M.val=0 ⇔ AT=1 ⇔ bit=0） |
| `AT+CHPWR=<A-E>,<0-9>,<0-2>` / `AT+QCHPWR=<A-E>` | `Warning.txt=""` / NG；查询回 `?R.val=<coarse>` + `?F.val=<fine>`（原值） | |
| `AT+GRO` / `AT+GRO?` | `Warning.txt=\"UNK command\"` | **已弃用**：gro bit 由实际传输决定（ISR=0 精简 14B，带参数广播=1 完整 19B），见 §4/§5 |
| `AT+LAMP=<A-E>,<1\|0>` / `AT+QLAMP=<A-E>` | `Warning.txt=\"\"` / NG；查询回 `L?.txt=\"on\"`/`\"off\"` | 1=造型灯开，0=造型灯关；lamp 只在 RAM 中，重启清零不持久化 |
| `AT+PRELOAD=<1-5>` | `Warning.txt=\"\"` / NG（槽位超限）；NVS 读预设到 RAM 的 ch（onoff/coarse/fine），lamp 不受影响，触发重建帧缓存 | 预设与 `chcfg` 是两套独立 NVS key（`pre0`-`pre4`） |
| `AT+PRESAVE=<1-5>` | `Warning.txt=\"\"` / NG（槽位超限）；当前 ch 快照写入对应预设 slot（lamp 清零） | 只写 `preN`，不影响 `chcfg` |
| `AT+SCAN` | 立即回 `Warning.txt=\"Scanning\"`；扫描完成后回 `Warning.txt=\"<ch1>,<ch2>,<ch3>\"`（最空闲三个信道） | 异步扫描，见 §6.1；扫描期间广播暂停 |

- 不支持的指令（`=?` 格式查询、未知指令、裸 `AT`、已弃用的 `AT+GRO`）：`Warning.txt="UNK command"`
- HMI 发来的指令以 `\r\n` 结尾，ESP32 **不回显**；回给 HMI 的每条控件指令单独以 `0xFF 0xFF 0xFF` 结尾
- `AT+TEST` / `AT+SENDPWR` 判定顺序：`epoch(12bit)==0xFFF && counter==0xFF` → `counter runout`；A-E 全关 → `channel off`；否则发一帧（TEST: gro=1/flash=0；SENDPWR: gro=1/flash=1）→ 清空 Warning
- 每条 set 指令修改配置后：`AT+LAMP=`/`AT+PRELOAD=`/`AT+CHPWR=`/`AT+CHSTAT=` 会额外发一帧非引闪带参数广播（gro=1/flash=1，成功时广播回调内已 counter++ 并重建缓存）；其余 set 指令只触发 `rebuild_frame_cache()`（锁外、AT 任务上下文重算 HMAC，缓存只含 ISR 精简帧 gro=0/flash=0）

### 6.1 AT+SCAN 信道扫描（`channel_scan.c`，三阶段 + RSSI 加权）

```
AT+SCAN ──► 立即 Warning.txt="Scanning" ──► 后台扫描任务（优先级 2，栈 8KB）
   阶段A 802.11: promiscuous 扫描全部 22 个协议信道（2.4G ch1-13 + 5G 36/40/44/48/149/153/157/161/165）
              每信道 set_channel → 稳定 10ms → 清零 → 驻留 500ms，按帧 RSSI 加权累计 busy
   阶段B BLE:    初始化 BT controller(BLE-only)+Bluedroid → 全频段广播扫描 500ms（duplicate 过滤）
              → 停扫描并 deinit；广播包总权重均匀摊到 2.4G ch1-13
   阶段C 15.4:   esp_ieee802154 enable + promiscuous，ch11-26 各驻留 30ms
              → 每帧按中心频率 2350+5k MHz 映射回最近的 WiFi 信道累计
   合并排序: busy(ch) = busy_80211(ch) + ble(ch) + dot15(ch)；2.4G 按 |Δch|≤4 重叠窗口求和，
              5G 不受 BLE/15.4 影响；按 busy 升序（并列按信道号升序）取前 3
              → 恢复原信道 → 回调先发 Warning.txt="ch1,ch2,ch3"，最后发 tsw 255,1 解锁 HMI
```

- **RSSI 权重**（256 级查表 `rssi+128` → 权重，回调内一次查表一次加法）：≥-50dBm→8，
  -65~-50→4，-75~-65→2，-85~-75→1，<-85→0（贴近底噪忽略）；BLE adv 权重系数 α=2，
  802.15.4 帧系数 β=1。rssi≥0（含 HCI 127 无效值）按 0 处理
- 802.11 promiscuous 回调按帧实际接收信道 `rx_ctrl.channel` 归属计数，切信道残留帧不串信道；
  802.15.4 的 rx_done_cb 在 ISR 上下文（IRAM_ATTR），只做查表+累加
- C5 的 2.4GHz radio 被 WiFi/BLE/802.15.4 时分共用，三阶段串行、每阶段只切换一次协议模式；
  阶段 B/C 期间 WiFi 保持 started 走软件共存仲裁（需 `CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y`）
- 扫描期间暂停广播：`g_channel_scan_active` 置 1，GPIO ISR 触发在 `espnow_trigger_broadcast()`
  入口直接丢弃（单字节 volatile 读，ISR 安全）；`AT+TEST` 与 `AT+RADIO=` 写操作返回
  `Warning.txt="Scanning"`（RADIO 拒写防止扫描期间被改信道打断扫描）
- 全程约 22×510ms + 500ms + 16×35ms ≈ 12.3s；重复发 `AT+SCAN`（扫描中）直接回 `Warning.txt="Scanning"`
- HMI 交互：HMI 发 `AT+SCAN` 时自行 `tsw 255,0` 锁定触摸；扫描完成后 ESP32 按
  `Warning.txt="ch1,ch2,ch3"` → `tsw 255,1` 的顺序回发（先结果后解锁，见 ATProtocol.md §14）
- 依赖：`main/CMakeLists.txt` 增加 `bt ieee802154`；`sdkconfig.defaults` 开启
  `CONFIG_BT_ENABLED=y` + `CONFIG_BTDM_CTRL_MODE_BLE_ONLY=y`（Bluedroid host，BLE-only controller），
  首次编译前需 `idf.py reconfigure` 让蓝牙配置生效

## 7. 编译注意事项

- `idf.py reconfigure` 或 menuconfig 确认 `ESPNOW_DEFAULT_PSK` 为 20 字符 Base62（默认 `aB3xY9kL2mN8pQ5rT7wZ`）；sdkconfig 残留旧 32 字符值会被代码安全截断，但应更新
- ESP-IDF 6.1.1 + mbedTLS 3.6：HMAC 只能用 PSA（`psa/crypto.h`），`app_main` 已调 `psa_crypto_init()`
- ESP32-C5 单核 RISC-V，`portENTER_CRITICAL` 即关中断
- **AT+SCAN 的蓝牙/分区依赖**（见 `sdkconfig.defaults`）：`CONFIG_BT_ENABLED=y` + `CONFIG_BTDM_CTRL_MODE_BLE_ONLY=y`（Bluedroid host）+ `CONFIG_BT_BLE_42_FEATURES_SUPPORTED=y`（`esp_ble_gap_start/stop_scanning` 属于 4.2 API，C5 默认关闭；与 BLE 5.0 互斥，已关）+ `CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y`。开启蓝牙后固件约 1.6MB，超过内置 single-app 分区表的 1MB factory 分区，因此改用自定义 `partitions.csv`。硬件为 **ESP32-C5-HF4（内置 4MB flash，无外挂）**：`CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y`，factory 分区 0x3F0000。**分区表/flash 容量变化后首次烧录需 `idf.py erase_flash` 再 `idf.py flash`，否则旧分区表残留会导致启动异常**
- 后续若 flash 吃紧，可把 Bluedroid 换成 NimBLE（`CONFIG_BT_NIMBLE_ENABLED=y`），能省数百 KB，但阶段 B 的代码要改用 NimBLE 的 `ble_gap` 接口

## 8. 待办（未实现）

- **关机时序**：按键触发 → 关外设 → `nvs_storage_save_all(&s_cfg)` → 深休眠。目前 `save_all` 已就绪，未接入关机流程
- 接收端（RX）HMAC 验签逻辑在 MistelVow-RX 项目
- 触发队列满时的连发策略（丢弃 vs 覆盖）待定
