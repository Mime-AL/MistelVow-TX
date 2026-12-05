# AT 协议设计文档

## 一、指令类型约定

| 类型 | 形式 | 用途 |
|---|---|---|
| 设置 | `AT+XXX=<参数>` | 写入配置 |
| 查询值 | `AT+XXX?` | 返回当前参数实际值 |
| 查询格式 | `AT+XXX=?` | 返回该参数支持的数据格式/范围 |
| 专用查询 | `AT+QXXX=<参数>` | 仅用于查询必须带参数的指令（CHSTAT / CHPWR 的频道号） |
| 执行 | `AT+YYY` | 触发动作，无参数 |

统一约定：成功返回 `OK`，失败返回 `ERROR` 或 `+CME ERROR: <错误码>`；查询成功返回 `+XXX: <内容>` 后跟 `OK`。`?` 后不允许再跟参数（`?=<参数>` 非法），带参数的查询一律走专用查询指令。

## 二、指令族设计

### 1. AT+PSK 族（PSK，20 字符 Base62）

- `AT+PSK=<psk>`：设置，必须为 20 个 Base62 字符（`0-9`、`A-Z`、`a-z`）
- `AT+PSK?`：查询当前值 → `+PSK: <20字符Base62>`
- `AT+PSK=?`：查询格式 → `+PSK: FORMAT=Base62, LEN=20, CHARSET=0-9A-Za-z`

### 2. AT+DEVID 族（设备 ID）

- `AT+DEVID=<id>`：设置设备 ID
- `AT+DEVID?`：查询 → `+DEVID: <id>`
- `AT+DEVID=?`：查询格式 → `+DEVID: FORMAT=uint, RANGE=0-15`

### 3. AT+RADIO 族（工作频率 + 信道，互锁）

- `AT+RADIO=<freq>,<ch>`：设置工作频率与 wifi 信道号。二者互锁，必须同时给出且组合合法，否则返回 `+CME ERROR: Parameter NG`
- `AT+RADIO?`：查询当前值 → `+RADIO: <freq>,<ch>`
- `AT+RADIO=?`：查询格式 → `+RADIO: FREQ=24|5, CH=24GHz:1-13, 5GHz:36,40,44,48,149,153,157,161,165`

### 4. AT+EPOCHADD（执行 epoch 自加）

- `AT+EPOCHADD` → `+EPOCH: <新值>`

### 5. AT+CONT (查询计数器状态)

- `AT+CH?`：查询 → `+CONT: <epoch>, <counter>`

### 6. AT+TEST（执行测试）

- `AT+TEST` → `+TEST: PASS` / `+TEST: FAIL, <原因>`
- 失败原因：`counter runout`（计数器耗尽）, `channel off`（所有通道关闭）

### 7. AT+CHSTAT 族（频道工作状态，查询需带频道号）

- `AT+CHSTAT=<ch>,<onoff>`：设置，`<ch>` 频道号，`<onoff>` 0/1
- `AT+CHSTAT=?`：查询格式 → `+CHSTAT: CH=A-E, ON/OFF=0/1`
- `AT+QCHSTAT=<ch>`：专用查询 → `+QCHSTAT: <ch>,<onoff>`

### 8. AT+CHPWR 族（频道功率，查询需带频道号）

- `AT+CHPWR=<ch>,<coarse>,<fine>`：设置，频道号 + 粗功率档 + 细功率档
- `AT+CHPWR=?`：查询格式 → `+CHPWR: CH=A-E, COARSE=0-15, FINE=0-2`
- `AT+QCHPWR=<ch>`：专用查询 → `+QCHPWR: <ch>,<coarse>,<fine>`

### 9. AT+BATT 族（电池电量）

- `AT+BATT?`：查询电池电量百分比 → `+BATT: <1-100>`
- `AT+BATT=?`：查询格式 → `+BATT: FORMAT=uint, RANGE=1-100`
- 暂未接入 ADC，固定返回 `+BATT: 100`

### 10. AT+GRO (设置是否频道传输功率)

- `AT+GRO=<onoff>`：设置，是否频道传输功率`<onoff>` ON/OFF=0/1
- `AT+GRO?`：查询当前值 → `+GRO: ON/OFF=0/1`
- `AT+GRO=?`：查询格式 → `+GRO: bool`


## 三、交互示例

```
AT+PSK=aB3xY9kL2mN8pQ5rT7wZ1cD4eF     → OK
AT+PSK?                                 → +PSK: aB3xY9kL2mN8pQ5rT7wZ1cD4eF
                                           OK
AT+PSK=?                                → +PSK: FORMAT=Base62, LEN=20, CHARSET=0-9A-Za-z
                                           OK
AT+DEVID=1                           → OK
AT+DEVID?                               → +DEVID: 1
                                           OK
AT+RADIO=5,36                   → OK
AT+RADIO?                               → +RADIO: 5,36
                                           OK
AT+EPOCHADD                             → +EPOCH: 128
                                           OK
AT+TEST                                 → +TEST: PASS
                                           OK
AT+BATT?                                → +BATT: 100
                                           OK
AT+CHSTAT=A,1                           → OK
AT+QCHSTAT=A                            → +QCHSTAT: A,1
                                           OK
AT+CHPWR=A,10,2                         → OK
AT+QCHPWR=A                             → +QCHPWR: A,10,2
                                           OK
```

## 四、要点说明

- 三种指令语义固定：`AT+XXX=<值>` 设置，`AT+XXX?` 查询值，`AT+XXX=?` 查询数据格式。
- 仅 CHSTAT、CHPWR 因查询必须带频道号，保留 `AT+QCHSTAT=<ch>` / `AT+QCHPWR=<ch>` 专用查询，`Q` 前缀专用于此类带参查询。
- 频率与信道互锁：`AT+RADIO=<freq>,<ch>` 必须同时设置且组合合法（见下表），单独改一个必定 `Parameter NG`。物理频道 A-E 用于 CHSTAT/CHPWR，与 RADIO 的 wifi 信道是不同概念。
- 参数校验：非法参数返回 `+CME ERROR: Parameter NG`（参数非法）。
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