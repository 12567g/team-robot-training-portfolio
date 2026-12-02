# firmware / W2 低压台架固件

## 这是什么

`beetle_w2/beetle_w2.ino`：手册 W2 要求的最小程序。

- WiFi 热点 `BEETLE-W2`（密码 `beetle123`）+ 网页控制
- 串口命令 `f/b/l/r/s`（WiFi 挂了也能演示）
- **400 ms 断联看门狗**：没有新命令就自动停车（原版没有这个）
- 上电自检：前进 1 s → 后退 1 s → 停
- **不初始化 ESC / 风机**（W2 硬性规定）

## 烧录步骤

1. Arduino IDE → 文件 → 首选项 → 附加开发板管理器网址填入
   `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
2. 开发板管理器搜 `esp32`，安装 **esp32 by Espressif**（3.x 或 2.x 都行，代码已兼容）
3. 开发板选 `ESP32S3 Dev Module`（用经典板就选 `ESP32 Dev Module`）
4. 关键选项：
   - USB CDC On Boot：**Enabled**（S3 板子不开发这个串口不打印）
   - Flash Size：16MB（N16R8）
   - PSRAM：OPI PSRAM
5. 打开 `beetle_w2.ino` → 选 COM 口 → 上传 → 串口监视器 115200

## 正常启动应该看到

```
=== BEETLE W2 bench firmware ===
[FAN] disabled (W2 规定：不启动高速风机)
[WiFi] AP: BEETLE-W2
[WiFi] 打开 http://192.168.4.1
[HTTP] server started
[SELFTEST] forward 1s
[SELFTEST] backward 1s
[SELFTEST] done
```

看到 `[FAN] ENABLED` 立刻断电——说明 `ENABLE_FAN` 被改成了 1。

## 常见问题

| 现象 | 原因 | 处理 |
|---|---|---|
| 上传失败 `Failed to connect` | 没进下载模式 / 线是充电线 | 按住 BOOT 再点上传；换数据线 |
| 串口无输出 | S3 的 USB CDC 没开 | USB CDC On Boot → Enabled |
| 网页能开但轮子不转 | 未共地 / VM 没上电 | 量 VM 与 GND |
| 轮子一直转不停 | 命令间隔 < 400 ms 被当成长按（网页正常行为） | 松手会自动停；串口发 `s` |
| 板子反复重启 | 5V 电源带不动电机启动电流 | 换 2A 以上电源，VM 并 100–470 µF |

## 与 W1 固件规划的关系

W1 的 `firmware/README.md` 里列了 5 个待补缺口，W2 解决了第 1 个（无超时保护）：

| # | 缺口 | 状态 |
|---|---|---|
| 1 | 无超时/断联保护 | ✅ W2 已解决（400 ms 看门狗） |
| 2 | 无遥测 | 🟡 部分（`/status` JSON） |
| 3 | 无软启动/限幅 | 🟡 部分（`DUTY_LIMIT=70`） |
| 4 | 复位即 arm ESC、WiFi 阻塞 | ⬜ W3–W4 |
| 5 | 网页无鉴权 | ⬜ W4 |

## 安全

- 本固件在 W2 阶段**不驱动风机**，不接 ESC。
- 台架测试时两轮离地或垫起，避免小车冲下桌子。
- 任何异常第一动作：**拔 5V**。
