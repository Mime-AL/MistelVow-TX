# AT 协议设计文档

## 一、指令类型约定

| 类型 | 形式 | 用途 |
|---|---|---|
| 设置 | `AT+XXX=<参数>` | 写入配置 |
| 查询值 | `AT+XXX?` | 返回当前参数实际值 |
| 专用查询 | `AT+QXXX=<参数>` | 仅用于查询必须带参数的指令（CHSTAT / CHPWR 的频道号） |
| 执行 | `AT+YYY` | 触发动作，无参数 |

不返回AT响应，直接操作控件，操作指令以`0xFF 0xFF 0xFF`结尾

不提供共格式查询

## 二、指令族设计

### 1. AT+PSK 族（PSK，20 字符 Base62）

- `AT+PSK=<psk>`：设置，必须为 20 个 Base62 字符（`0-9`、`A-Z`、`a-z`）
- `AT+PSK?`：查询当前值 → 从左到右切为4个5字符的字符串，分别写入PSK_1到PSK_4,指令`PSK_?.txt="?????"`
- 交互样例
```
//写操作
AT+PSK=AAAAABBBBBCCCCCDDDDD
Warning.txt=""
AT+PSK=AAAAABBBBBCCCCCDDDDD11 //PSK超长
Warning.txt="Parameter NG"
//读操作
AT+PSK?
PSK_1.txt="AAAAA"
PSK_2.txt="BBBBB"
PSK_3.txt="CCCCC"
PSK_4.txt="DDDDD"  //PSK=AAAAABBBBBCCCCCDDDDD
```

### 2. AT+DEVID 族（设备 ID）

- `AT+DEVID=<id>`：设置设备 ID
- `AT+DEVID?`：查询 → 按将4位分别写入c0.val,c1.val,c2.val和c3.val，c0为最高位（4），c1为最低为（1）
- 交互样例
```
//写操作
AT+DEVID=5
Warning.txt=""
AT+DEVID=18 //ID超范围
Warning.txt="Parameter NG"
//读操作
AT+DEVID?
c3.val=1
c2.val=0
c1.val=1
c0.val=0  //ID=5
```

### 3. AT+RADIO 族（工作频率 + 信道，互锁）

- `AT+RADIO=<freq>,<ch>`：设置工作频率与 wifi 信道号。二者互锁，必须同时给出且组合合法，频率写为数字 24（2.4GHz）或 5（5GHz）。
- `AT+RADIO?`：查询当前值 → 文本分别写入Freq.txt和Band.txt（Freq.txt 返回 `"2.4G"` 或 `"5G"` 字符串，Band.txt 为信道号）
- 交互样例
```
//写操作
AT+RADIO=24,1
Warning.txt=""
AT+RADIO=24,36  //信道不符
Warning.txt="Parameter NG"
//读操作
AT+RADIO?
Freq.txt="5G"
Band.txt="36"  //5GHz C36
```

### 4. AT+EPOCHADD（执行 epoch 自加）

- `AT+EPOCHADD` → 正常支持清空warning，并把新的 epoch 值写入 `Epc.val`；异常写Warning
- 失败原因：`counter runout`（计数器耗尽）
- 交互样例
```
AT+EPOCHADD
Epc.val=2
Warning.txt=""
AT+EPOCHADD
Warning.txt="counter runout"  //当Epoch计数器全部为1时
```

### 5. AT+CONT (查询计数器状态)

- `AT+CONT?`：查询，Counter和Epoch分别写入Epc.val和cont.val
- 交互样例
```
AT+CONT?
Epc.val=1
cont.val=128  //第1历元的128次广播
```

### 6. AT+TEST（执行测试）

- `AT+TEST` → 正常支持清空warning，异常写Warning
- 执行一个引闪的参数广播
- 失败原因：`counter runout`（计数器耗尽）, `channel off`（所有通道关闭）
- 交互样例
```
AT+TEST
Warning.txt=""
AT+TEST
Warning.txt="channel off"  //所有通道关闭时
```

### 7. AT+CHSTAT 族（频道工作状态，查询需带频道号）

- `AT+CHSTAT=<ch>,<p>`：设置，`<ch>` 频道号（A-E）。参数 `p` 与帧内 channel bit **相反**：`p=1` → channel bit=0（通道关闭）；`p=0` → channel bit=1（通道开启）。即控件 `?M.val=0` 时 HMI 发 `AT+CHSTAT=<ch>,1`，通道关闭
- `AT+QCHSTAT=<ch>`：专用查询，写频道对应 `?M.val` = 帧内 channel bit（`0`=关闭，`1`=开启），与 AT 设置参数相反
- 交互样例
```
//写操作（控件置 0 时 HMI 发 AT+CHSTAT=A,1 → channel bit=0，A 通道关闭）
AT+CHSTAT=A,1
Warning.txt=""
AT+CHSTAT=Z,0
Warning.txt="Parameter NG"  //频道号错误
//读操作
AT+QCHSTAT=A
AM.val=0  //channel bit=0，A频道处于关闭状态
```

### 8. AT+CHPWR 族（频道功率，查询需带频道号）

- `AT+CHPWR=<ch>,<coarse>,<fine>`：设置，频道号 + 粗功率档 + 细功率档
- 频道号（A-E）, 粗挡功率（0-9）, 细档功率（0-2）
- `AT+QCHPWR=<ch>`：专用查询,粗调功率写`?R.val`,精调功率写`?F.val`
- 交互样例
```
//写操作
AT+CHPWR=A,1,1
Warning.txt=""
AT+CHPWR=A,1,5
Warning.txt="Parameter NG"  //数值超限
//读操作
AT+QCHPWR=A
AR.val=1
AF.val=2  //A频道粗档功率为1，细档功率为2
```

### 9. AT+BATT 族（电池电量）

- `AT+BATT?`：查询电池电量百分比，带百分号写入BATT.txt
- 暂未接入 ADC，固定返回100
- 交互样例
```
AT+BATT?
BATT.txt="100%"
```

### 10. AT+GRO ***弃用***（gro bit 由实际传输决定）

- `AT+GRO` / `AT+GRO?` 不再支持，统一响应 `Warning.txt="UNK command"`
- 协议 gro bit（bit24）不再是可配置项，由实际传输决定：
  - ISR 触发 → **无参数引闪广播**：gro=0（精简包 4B+10B=14 字节），flash=0
  - `AT+TEST` → **引闪带参数广播**：gro=1（完整包 9B+10B=19 字节），flash=0
  - 收到 `AT+SENDPWR`、`AT+LAMP=`、`AT+PRELOAD=`、`AT+CHPWR=`、`AT+CHSTAT=` 的设置包 → **非引闪带参数广播**：gro=1（完整包 19 字节），flash=1
- ESP32 侧只缓存 ISR 触发包（gro=0 精简帧）；带参数广播在发送时现场构帧
- 交互样例
```
AT+GRO=0
Warning.txt="UNK command"
AT+GRO?
Warning.txt="UNK command"
```

### 11. AT+PRELOAD (读取预设)

- `AT+PRELOAD=<slot>`：读取预设,范围`1~5`；将NVS中对应Slot（key `pre0`~`pre4`）的预设调到内存，覆盖 A-E 的开关状态与功率（onoff/coarse/fine），不影响造型灯（lamp 为 RAM only）
- 预设与当前配置（`chcfg`）是两套独立的 NVS key，互不影响
```
//写操作
AT+PRELOAD=1
Warning.txt=""
AT+PRELOAD=8
Warning.txt="Parameter NG"  //槽位超限
```

### 12. AT+PRESAVE (保存预设)

- `AT+PRESAVE=<slot>`：保存预设,范围`1~5`；将当前灯组设置（5个开关状态、粗调功率、精调功率）保存到对应的NVS Slot（`pre0`~`pre4`），写入时 lamp 被清零；只写预设 slot，不影响 `chcfg`
```
//写操作
AT+PRESAVE=1
Warning.txt=""
AT+PRESAVE=8
Warning.txt="Parameter NG"  //槽位超限
```

### 13. AT+LAMP族 (操作造型灯)
- `AT+LAMP=<ch>,<on/off>`：设置，频道号（A-E），`<on/off>=<1/0>`,1为开启，0为关闭
- `AT+QLAMP=<ch>`：专用查询,开关写`L?.txt`
- 交互样例
```
//写操作
AT+LAMP=A,1
Warning.txt=""
AT+LAMP=A,0   //造型灯关
Warning.txt=""
AT+LAMP=F,1
Warning.txt="Parameter NG"  //频道号超限
AT+LAMP=A,2
Warning.txt="Parameter NG"  //开关参数只能是 0/1
//读操作
AT+QLAMP=A
LA.txt="on"  //造型灯开
```

### 14. AT+SCAN （扫描模式）
- `AT+SCAN`: 执行802.11信道扫描,返回最空闲的三个信道
- 发送SCAN指令后HMI自锁，停用触摸功能，需要ESP32解锁
- 交互样例
```
AT+SCAN
Warning.txt="Scanning" //扫描中
Warning.txt="10,36,157"  //扫描结果
tsw 255,1
```

### 15. AT+SENDPWR （传输参数）
- `AT+SENDPWR`: 发送一个非引闪的参数广播
- 交互逻辑与`AT+TEST`相同

## 四、要点说明

- 三种指令语义固定：`AT+XXX=<值>` 设置，`AT+XXX?` 查询值。
- 仅 CHSTAT、CHPWR 因查询必须带频道号，保留 `AT+QCHSTAT=<ch>` / `AT+QCHPWR=<ch>` 专用查询，`Q` 前缀专用于此类带参查询。
- 频率与信道互锁：`AT+RADIO=<freq>,<ch>` 必须同时设置且组合合法（见下表），单独改一个必定 `Parameter NG`。物理频道 A-E 用于 CHSTAT/CHPWR，与 RADIO 的 wifi 信道是不同概念。
- 参数校验：非法参数返回 `Warning.txt="Parameter NG"`（参数非法）。参数正确则操作`Warning.txt=""`
- 不支持的指令（`AT+XXX=?` 格式查询、未知指令、裸 `AT`、已弃用的 `AT+GRO`）统一响应 `Warning.txt="UNK command"`
- 广播帧 bit24 为 gro bit：`0`=精简包不传 output level（14 字节），`1`=完整包传 output level（19 字节）；由实际传输决定（见 §10），不作为配置保存
- 广播帧 bit30（从1计第31bit，Channel state 之后）为闪光状态位：`0`=触发闪光（ISR 触发、`AT+TEST`），`1`=不闪光（`AT+SENDPWR` 及各设置包触发的配置传输广播：`AT+LAMP=`、`AT+PRELOAD=`、`AT+CHPWR=`、`AT+CHSTAT=`）
- CH output level 每字节位布局：高 2 bit = 精调功率 fine（0-2），中间 1 bit = 造型灯开关 lamp（1=开，0=关），低 5 bit = 粗调功率 coarse（0-9）
- 造型灯（lamp）不持久化：每次启动所有造型灯默认关闭，仅在内存中保持
- 可用的频率与信道组合

|频率/GHz|信道号|中心频率/MHz|
| ----------- | ----------- | ----------- |
|2.4|1|2412|
|2.4|2|2417|
|2.4|3|2422|
|2.4|4|2427|
|2.4|5|2432|
|2.4|6|2437|
|2.4|7|2442|
|2.4|8|2447|
|2.4|9|2452|
|2.4|10|2457|
|2.4|11|2462|
|2.4|12|2467|
|2.4|13|2472|
|5|36|5180|
|5|40|5200|
|5|44|5220|
|5|48|5240|
|5|149|5745|
|5|153|5765|
|5|157|5785|
|5|161|5850|
|5|165|5825|