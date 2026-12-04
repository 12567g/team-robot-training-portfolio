/*
 * BEETLE W2 —— 低压台架最小程序（赛道A 第2组）
 * ------------------------------------------------------------
 * 手册 W2 要求（原文）：
 *   "只在低压保护台架验证两轮驱动、ESP32编译与网页命令；
 *     模拟断联并测试停车；不得启动高速风机。"
 *
 * 本程序只做四件事：
 *   1) 起一个 WiFi 热点 + 网页，手机点按钮控制两个 N20
 *   2) 串口也能控制（f/b/l/r/s），WiFi 挂了照样能演示
 *   3) 断联保护：400 ms 没收到新命令 → 自动停车，串口打印 FAILSAFE
 *   4) 上电自检：前进 1 s → 后退 1 s → 停（拍视频用）
 *
 * 明确不做的：ESC / 风机完全没有初始化，ENABLE_FAN=0。
 *             W2 阶段不允许启动高速风机。
 *
 * 供电（今晚的台架，零电池风险）：
 *   USB 线 → ESP32（供电 + 串口）
 *   5V/2A 电源 → MX1508 的 VM，并且 GND 与 ESP32 的 GND 接在一起（必须共地）
 *   MX1508 OUT1/OUT2 → 左 N20；OUT3/OUT4 → 右 N20
 *   3S 电池、ESC、涵道：今晚全部不接。
 *
 * 板子：ESP32-S3（44pin）。S3 的 GPIO19/20 是 USB D-/D+，所以右电机
 *       从原版的 19 改到 15。如果你用的是经典 ESP32 DevKit，把 R_IN2 改回 19。
 */

#include <WiFi.h>
#include <WebServer.h>

// ======================= 用户配置 =======================
#define AP_SSID      "BEETLE-W2"
#define AP_PASS      "beetle123"     // 至少 8 位
#define FAILSAFE_MS  400             // 断联多久自动停车
#define PWM_FREQ     20000
#define PWM_RES      8
#define SELFTEST     1               // 上电自检，1=开 0=关
#define ENABLE_FAN   0               // W2 必须为 0

// 台架限速：占空比上限（%）
// 如果电机"要手推才转"，先把这里改成 100 再试——启动扭矩不够的典型原因
#define DUTY_LIMIT   100

// 正常命令的占空比（%）
#define DUTY_RUN     100
#define DUTY_TURN    85

// ======================= 引脚 =======================
const int PIN_ESC = 4;               // 只占位，不初始化
const int L_IN1 = 16, L_IN2 = 17;    // 左电机
const int R_IN1 = 18, R_IN2 = 15;    // 右电机（S3：19 被 USB 占用）

// ======================= 兼容老版 core =======================
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  #define LEDC_V3 1
#else
  #define LEDC_V3 0
#endif

WebServer server(80);

uint32_t lastCmdMs = 0;
uint32_t cmdCount = 0;
uint32_t failsafeCount = 0;
bool     moving = false;
char     lastCmd = 's';

// ======================= 转速计时器 =======================
// 没有编码器时的测法：人工数圈 + 程序计时
//   t 键：第一次按下开始计时，数到 REV_COUNT 圈后再按一次，打印 RPM
#define REV_COUNT   10       // 数多少圈（建议 20~30 圈，误差更小）
#define WHEEL_D_MM  43.0     // 轮子直径，用来换算轮速；没装轮子可忽略

bool     timing = false;
uint32_t timerStartMs = 0;

// ======================= 编码器测速 =======================
// N20 编码器电机通常是 6 根线：M+ M- vcc gnd C1(A) C2(B)
//   vcc 接 3.3V（S3 的 GPIO 不耐 5V，编码器一定要用 3.3V 供电）
//   gnd 接 GND
//   C1(A) 接 ENC_A_PIN，C2(B) 接 ENC_B_PIN（只测转速可以只接 A）
#define ENC_A_PIN   5
#define ENC_B_PIN   6

volatile uint32_t encCount = 0;
void IRAM_ATTR encISR() { encCount++; }

uint32_t encCPR = 0;          // 输出轴转一圈的脉冲数（= 减速比 × 电机每转脉冲）
bool     encMeasuring = false;
bool     encCalibrating = false;
uint32_t encLastCount = 0;
uint32_t encLastMs = 0;

// ======================= PWM 与电机 =======================
void pwmSetup() {
#if LEDC_V3
  ledcAttach(L_IN1, PWM_FREQ, PWM_RES);
  ledcAttach(L_IN2, PWM_FREQ, PWM_RES);
  ledcAttach(R_IN1, PWM_FREQ, PWM_RES);
  ledcAttach(R_IN2, PWM_FREQ, PWM_RES);
#else
  ledcSetup(0, PWM_FREQ, PWM_RES); ledcAttachPin(L_IN1, 0);
  ledcSetup(1, PWM_FREQ, PWM_RES); ledcAttachPin(L_IN2, 1);
  ledcSetup(2, PWM_FREQ, PWM_RES); ledcAttachPin(R_IN1, 2);
  ledcSetup(3, PWM_FREQ, PWM_RES); ledcAttachPin(R_IN2, 3);
#endif
}

void pwmWritePin(int pin, int value) {
#if LEDC_V3
  ledcWrite(pin, value);
#else
  int ch = (pin == L_IN1) ? 0 : (pin == L_IN2) ? 1 : (pin == R_IN1) ? 2 : 3;
  ledcWrite(ch, value);
#endif
}

// 单个 H 桥通道：v 取 -255..255
void motorRaw(int p1, int p2, int v) {
  if (v > 0)       { pwmWritePin(p1, v);  pwmWritePin(p2, 0); }
  else if (v < 0)  { pwmWritePin(p1, 0);  pwmWritePin(p2, -v); }
  else             { pwmWritePin(p1, 0);  pwmWritePin(p2, 0); }
}

// 左右电机：各取 -100..100
void drive(int l, int r) {
  if (l >  DUTY_LIMIT) l =  DUTY_LIMIT;
  if (l < -DUTY_LIMIT) l = -DUTY_LIMIT;
  if (r >  DUTY_LIMIT) r =  DUTY_LIMIT;
  if (r < -DUTY_LIMIT) r = -DUTY_LIMIT;
  motorRaw(L_IN1, L_IN2, l * 255 / 100);
  motorRaw(R_IN1, R_IN2, r * 255 / 100);
}

void stopAll() {
  drive(0, 0);
  moving = false;
}

// ======================= 命令 =======================
bool holdMode = false;   // 串口大写命令：持续输出，直到发 s

void applyCmd(char c) {
  lastCmdMs = millis();
  lastCmd = c;
  cmdCount++;
  switch (c) {
    case 'f': holdMode = false; drive( DUTY_RUN,  DUTY_RUN); moving = true; break;
    case 'b': holdMode = false; drive(-DUTY_RUN, -DUTY_RUN); moving = true; break;
    case 'l': holdMode = false; drive(-DUTY_TURN,  DUTY_TURN); moving = true; break;
    case 'r': holdMode = false; drive( DUTY_TURN, -DUTY_TURN); moving = true; break;
    // 大写 = 台架模式：一直转，直到发 s（不受 400ms 看门狗影响）
    case 'F': holdMode = true;  drive( DUTY_RUN,  DUTY_RUN); moving = true; break;
    case 'B': holdMode = true;  drive(-DUTY_RUN, -DUTY_RUN); moving = true; break;
    case 'L': holdMode = true;  drive(-DUTY_TURN,  DUTY_TURN); moving = true; break;
    case 'R': holdMode = true;  drive( DUTY_TURN, -DUTY_TURN); moving = true; break;
    default:  holdMode = false; stopAll(); break;          // 's' 及其它：停
  }
  Serial.printf("[CMD] %c  count=%lu  hold=%d\n", c, (unsigned long)cmdCount, (int)holdMode);
}

void handleCmd() {
  String d = server.arg("d");
  applyCmd(d.length() ? d[0] : 's');
  server.send(200, "text/plain", "ok");
}

void handleStatus() {
  String j = "{\"uptime_ms\":" + String(millis()) +
             ",\"cmds\":" + String(cmdCount) +
             ",\"failsafe\":" + String(failsafeCount) +
             ",\"last\":\"" + String(lastCmd) + "\"" +
             ",\"moving\":" + String(moving ? "true" : "false") + "}";
  server.send(200, "application/json", j);
}

// ======================= 网页 =======================
const char PAGE[] PROGMEM = R"HTML(
<!doctype html><html lang="zh"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>BEETLE W2</title>
<style>
 body{font-family:system-ui,-apple-system,"Microsoft YaHei";margin:0;background:#0f1720;color:#e8eef5}
 .wrap{max-width:520px;margin:0 auto;padding:18px}
 h1{font-size:19px;margin:6px 0 2px}
 .sub{color:#8fa3b8;font-size:12px;margin-bottom:16px}
 .pad{display:grid;grid-template-columns:repeat(3,1fr);gap:10px}
 button{aspect-ratio:1/1;border:0;border-radius:14px;font-size:22px;color:#fff;
        background:#22303f;touch-action:manipulation;user-select:none}
 button:active{background:#e07a2f}
 .stop{grid-column:2}
 .row{display:flex;gap:10px;margin-top:14px}
 .row button{aspect-ratio:auto;padding:14px;font-size:14px;background:#2b3a4b;width:100%}
 .lk{background:#2f6f4f}
 .drop{background:#8a3a2f}
 .note{margin-top:14px;font-size:12px;color:#8fa3b8;line-height:1.6}
 .ok{color:#54c08a}
</style></head><body><div class="wrap">
<h1>BEETLE · W2 低压台架</h1>
<div class="sub">按住方向键才走；松手 / 断联 400 ms 自动停</div>
<div class="pad">
  <div></div><button onpointerdown="hd('f')" onpointerup="up()" onpointerleave="up()">▲</button><div></div>
  <button onpointerdown="hd('l')" onpointerup="up()" onpointerleave="up()">◀</button>
  <button class="stop" onpointerdown="hd('s')">停</button>
  <button onpointerdown="hd('r')" onpointerup="up()" onpointerleave="up()">▶</button>
  <div></div><button onpointerdown="hd('b')" onpointerup="up()" onpointerleave="up()">▼</button><div></div>
</div>
<div class="row">
  <button class="lk" onclick="lockOn()">保持前进</button>
  <button onclick="lockOff()">解除</button>
</div>
<div class="row">
  <button class="drop" onclick="dropBeat()">模拟断联（停发心跳）</button>
</div>
<div class="row"><button onclick="ping()">查状态</button></div>
<div class="note" id="n">演示顺序：点「保持前进」→ 车一直走 → 点「模拟断联」→ 应在 0.4 s 内自动停（这才是看门狗，不是松手停）。</div>
<script>
let dir='s', timer=null, locked=false;
function send(d){fetch('/c?d='+d,{cache:'no-store'}).catch(()=>{});}
function loopStart(){ if(!timer) timer=setInterval(()=>send(dir),150); }
function loopStop(){ if(timer){clearInterval(timer); timer=null;} }
function hd(d){ dir=d; send(d); if(!locked) loopStart(); }
function up(){ if(locked) return; loopStop(); send('s'); }
function lockOn(){ dir='f'; locked=true; send('f'); loopStart();
  document.getElementById('n').textContent='🔒 保持前进中，车会一直走。现在点下面「模拟断联」。'; }
function lockOff(){ locked=false; loopStop(); send('s');
  document.getElementById('n').textContent='已解除，已停车。'; }
function dropBeat(){ loopStop(); locked=false;
  document.getElementById('n').innerHTML='💥 心跳已停发，且<b>没有发送停止命令</b>。若固件正常，0.4 秒后电机自己停，串口出现 [FAILSAFE]。'; }
function ping(){fetch('/status').then(r=>r.json()).then(j=>{
  document.getElementById('n').textContent='uptime '+Math.round(j.uptime_ms/1000)+'s · 命令 '+j.cmds+' · 断联停车 '+j.failsafe+' 次';});}
</script></div></body></html>
)HTML";

// ======================= 串口命令 =======================
bool     calRunning = false;
uint32_t calStartMs = 0;
uint32_t calStartPulses = 0;

// k 键自动校准：电机自己转，你只数圈
void toggleAutoCal() {
  if (!calRunning) {
    calRunning = true;
    holdMode = true;
    drive(DUTY_RUN, DUTY_RUN);
    moving = true;
    lastCmdMs = millis();
    Serial.println("[CAL] 电机启动，1 秒后开始计数……");
    delay(1000);                                   // 等转速稳定
    noInterrupts(); calStartPulses = encCount; interrupts();
    calStartMs = millis();
    Serial.printf("[CAL] 开始！看着轴上的标记，数满 %d 圈后按 k\n", REV_COUNT);
  } else {
    calRunning = false;
    uint32_t dt = millis() - calStartMs;
    uint32_t pulses; noInterrupts(); pulses = encCount - calStartPulses; interrupts();
    holdMode = false;
    stopAll();
    if (dt == 0) dt = 1;
    if (pulses < 2) {
      Serial.println("[CAL] 失败：没读到脉冲 → 查编码器 VCC 是否 3.3V、A 相是否接 GPIO5");
      return;
    }
    float rpm = (float)REV_COUNT * 60000.0f / (float)dt;
    uint32_t cpr = (uint32_t)((float)pulses / (float)REV_COUNT + 0.5f);
    encCPR = cpr;
    Serial.printf("[CAL] 用时 %lu ms，数了 %d 圈，脉冲 %lu → 每圈 %lu 脉冲，转速 %.1f RPM\n",
                  (unsigned long)dt, REV_COUNT, (unsigned long)pulses,
                  (unsigned long)cpr, rpm);
  }
}

void toggleEncoderCal() {
  if (!encCalibrating) {
    encCalibrating = true;
    noInterrupts(); encCount = 0; interrupts();
    Serial.println("[ENC] 校准开始：用手把输出轴【慢慢转一整圈】，然后按 c 结束");
  } else {
    encCalibrating = false;
    encCPR = encCount;
    Serial.printf("[ENC] 校准完成：输出轴一圈 = %lu 个脉冲\n", (unsigned long)encCPR);
    if (encCPR < 2) Serial.println("[ENC] 数值太小 → 检查编码器 A 相是否接到 GPIO5、VCC 是否 3.3V");
  }
}

void toggleEncoderMeasure() {
  encMeasuring = !encMeasuring;
  if (encMeasuring) {
    noInterrupts(); encLastCount = encCount; interrupts();
    encLastMs = millis();
    Serial.printf("[ENC] 开始测速（CPR=%lu）\n", (unsigned long)encCPR);
  } else {
    Serial.println("[ENC] 停止测速");
  }
}

void toggleTimer() {
  if (!timing) {
    timing = true;
    timerStartMs = millis();
    Serial.printf("[TIMER] 开始计时 —— 数满 %d 圈后按 t 结束\n", REV_COUNT);
  } else {
    timing = false;
    uint32_t dt = millis() - timerStartMs;
    if (dt == 0) dt = 1;
    float rpm = (float)REV_COUNT * 60000.0f / (float)dt;
    float v_min = 3.14159265f * (WHEEL_D_MM / 1000.0f) * rpm;   // m/min
    Serial.printf("[TIMER] 用时 %lu ms，%d 圈 → 转速 %.1f RPM，轮速 %.1f m/min\n",
                  (unsigned long)dt, REV_COUNT, rpm, v_min);
  }
}

void serialCmd() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == 't' || c == 'T') { toggleTimer(); continue; }
    if (c == 'k' || c == 'K') { toggleAutoCal(); continue; }
    if (c == 'c' || c == 'C') { toggleEncoderCal(); continue; }
    if (c == 'e' || c == 'E') { toggleEncoderMeasure(); continue; }
    if (c == '0') { encCount = 0; Serial.println("[ENC] 计数清零"); continue; }
    if (c == 'f' || c == 'b' || c == 'l' || c == 'r' || c == 's' ||
        c == 'F' || c == 'B' || c == 'L' || c == 'R') applyCmd(c);
    if (c == '?') {
      uint32_t ec; noInterrupts(); ec = encCount; interrupts();
      Serial.printf("[STATUS] uptime=%lus cmds=%lu failsafe=%lu moving=%d hold=%d enc=%lu cpr=%lu\n",
                    (unsigned long)(millis() / 1000), (unsigned long)cmdCount,
                    (unsigned long)failsafeCount, moving, (int)holdMode,
                    (unsigned long)ec, (unsigned long)encCPR);
    }
  }
}

// ======================= setup / loop =======================
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n=== BEETLE W2 bench firmware ===");
  Serial.println("[CMD] F/B/L/R = 一直转(100%)   f/b/l/r = 只转0.4s");
  Serial.println("[CMD] s = 停   t = 手数圈计时   ? = 状态");
  Serial.println("[CMD] c = 手转校准   k = 自动校准(电机转你数圈)   e = 编码器测速   0 = 清零");

  pwmSetup();
  drive(0, 0);

  pinMode(ENC_A_PIN, INPUT_PULLUP);
  pinMode(ENC_B_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(ENC_A_PIN), encISR, RISING);
  Serial.printf("[ENC] A 相 = GPIO%d（VCC 必须接 3.3V）\n", ENC_A_PIN);

  if (ENABLE_FAN) {
    // W2 不允许走到这里。W3 之后再打开，并且必须经授权。
    Serial.println("[FAN] ENABLED - 这不该在 W2 出现！");
  } else {
    Serial.println("[FAN] disabled (W2 规定：不启动高速风机)");
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  Serial.print("[WiFi] AP: "); Serial.println(AP_SSID);
  Serial.print("[WiFi] 打开 http://"); Serial.println(WiFi.softAPIP());

  server.on("/", []() { server.send_P(200, "text/html", PAGE); });
  server.on("/c", handleCmd);
  server.on("/status", handleStatus);
  server.begin();
  Serial.println("[HTTP] server started");

#if SELFTEST
  Serial.println("[SELFTEST] forward 1s");
  applyCmd('f'); delay(1000);
  Serial.println("[SELFTEST] backward 1s");
  applyCmd('b'); delay(1000);
  stopAll();
  Serial.println("[SELFTEST] done");
#endif

  lastCmdMs = millis();
}

void loop() {
  server.handleClient();
  serialCmd();

  // 台架模式：自己给自己续命，不走看门狗
  if (holdMode && moving) lastCmdMs = millis();

  // 计时中每 5 秒报一次，方便你边数边确认
  static uint32_t lastTick = 0;
  if (timing && millis() - lastTick > 5000) {
    lastTick = millis();
    Serial.printf("[TIMER] 已 %.1f s\n", (millis() - timerStartMs) / 1000.0);
  }

  // 编码器测速：每秒打印一次
  if (encMeasuring && millis() - encLastMs >= 1000) {
    uint32_t now = millis();
    uint32_t c; noInterrupts(); c = encCount; interrupts();
    uint32_t dc = c - encLastCount;
    uint32_t dt = now - encLastMs;
    encLastCount = c; encLastMs = now;
    float pps = dc * 1000.0f / (float)dt;
    if (encCPR > 0) {
      Serial.printf("[ENC] %lu 脉冲/s → 转速 %.1f RPM\n",
                    (unsigned long)dc, pps * 60.0f / (float)encCPR);
    } else {
      Serial.printf("[ENC] %lu 脉冲/s（未校准，先按 c）\n", (unsigned long)dc);
    }
  }

  // 断联 / 松手保护
  if (moving && (millis() - lastCmdMs > FAILSAFE_MS)) {
    stopAll();
    failsafeCount++;
    Serial.printf("[FAILSAFE] 超过 %d ms 无命令，已停车（累计 %lu 次）\n",
                  FAILSAFE_MS, (unsigned long)failsafeCount);
  }
}
