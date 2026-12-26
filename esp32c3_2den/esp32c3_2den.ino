/*
  ESP32-C3 dimmer 2 den v3: WiFi + Bluetooth LE (Nordic UART)
  Den 1: GPIO0, Den 2: GPIO2 (moi chan: 220R -> B, B -- 10k -- GND)
  WiFi "ESP32C3-Den" -> http://192.168.4.1
  Lenh (Serial hoac BLE): "1 50" do sang, "1 on", "1 off",
    "1 m3" hieu ung (0..5), "1 p500" chu ky ms, "t 15" hen tat (phut), "?"
  Arduino IDE: Tools > Partition Scheme > Huge APP
  Nut BOOT (GPIO9): nhan = tat -> den 1 -> den 2 -> tat
                    giu  = tang sang, buong roi giu lai = giam sang
*/
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <math.h>

const int      PIN_DEN[2] = {0, 2};
const int      PIN_BTN = 9;          // nut BOOT onboard
const uint32_t PWM_FREQ = 5000;
const uint8_t  PWM_BITS = 10;
const int      PWM_MAX  = (1 << PWM_BITS) - 1;
const char* AP_SSID = "ESP32C3-Den";
const char* AP_PASS = "doimatkhau123";

// 0 sang deu, 1 nhap nhay, 2 nhay so le, 3 tho, 4 SOS, 5 nen
struct Den { int on; int b; int mode; int period; };
Den den[2] = {{1, 30, 0, 1000}, {1, 30, 0, 1000}};

WebServer server(80);
Preferences prefs;
int lastDuty[2] = {-1, -1};
float candle[2] = {1, 1};
uint32_t candleAt = 0;
bool dirty = false;
uint32_t dirtyAt = 0;
uint32_t offStart = 0, offLen = 0;   // hen gio tat (ms), 0 = khong hen

void changed() { dirty = true; dirtyAt = millis(); }

#define UART_SVC "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define UART_RX  "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
#define UART_TX  "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"
BLECharacteristic *txChar;
QueueHandle_t cmdQueue;          // chuyen lenh tu task BLE sang loop()
struct Cmd { char t[32]; };

class RxCB : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) {
    Cmd m = {};
    size_t n = c->getLength();
    if (n > sizeof(m.t) - 1) n = sizeof(m.t) - 1;
    memcpy(m.t, c->getData(), n);
    xQueueSend(cmdQueue, &m, 0);
  }
};
class SrvCB : public BLEServerCallbacks {
  void onDisconnect(BLEServer *) { BLEDevice::startAdvertising(); }
};

void sendStatus() {      // moi den 1 dong: so,on,do sang,hieu ung,chu ky
  for (int i = 0; i < 2; i++) {
    char b[24];
    snprintf(b, sizeof(b), "%d,%d,%d,%d,%d\n", i + 1, den[i].on, den[i].b,
             den[i].mode, den[i].period);
    txChar->setValue((uint8_t *)b, strlen(b));
    txChar->notify();
    delay(10);
  }
}

void runCmd(String s) {
  s.trim();
  if (s == "?") { sendStatus(); return; }
  if (s.startsWith("t ")) {
    offStart = millis();
    offLen = constrain(s.substring(2).toInt(), 0, 1440) * 60000UL;
    return;
  }
  if (s.length() < 3 || (s[0] != '1' && s[0] != '2') || s[1] != ' ') return;
  Den &d = den[s[0] - '1'];
  String a = s.substring(2);
  if (a == "on") d.on = 1;
  else if (a == "off") d.on = 0;
  else if (a[0] == 'm') d.mode = constrain(a.substring(1).toInt(), 0, 5);
  else if (a[0] == 'p') d.period = constrain(a.substring(1).toInt(), 200, 3000);
  else if (isDigit(a[0])) {
    int v = a.toInt();
    d.on = v > 0;
    if (v > 0) d.b = constrain(v, 1, 100);
  }
  changed();
}

void shortPress() {
  if (!den[0].on && !den[1].on)      den[0].on = 1;                  // tat -> den 1
  else if (den[0].on && !den[1].on) { den[0].on = 0; den[1].on = 1; } // den 1 -> den 2
  else                              { den[0].on = 0; den[1].on = 0; } // -> tat
  changed();
  sendStatus();
}

void button() {
  static bool raw = HIGH, state = HIGH, holding = false;
  static uint32_t rawAt = 0, downAt = 0, stepAt = 0;
  static int dir = 1;
  uint32_t now = millis();
  bool r = digitalRead(PIN_BTN);
  if (r != raw) { raw = r; rawAt = now; }
  if (now - rawAt >= 30 && raw != state) {   // chong doi
    state = raw;
    if (state == LOW) { downAt = now; holding = false; }
    else if (!holding) shortPress();
    else if (den[0].on || den[1].on) { dir = -dir; sendStatus(); }
  }
  if (state == LOW && now - downAt >= 500 && now - stepAt >= 30) {
    holding = true;
    stepAt = now;
    for (int i = 0; i < 2; i++)
      if (den[i].on) { den[i].b = constrain(den[i].b + dir, 1, 100); changed(); }
  }
}

void bleInit() {
  cmdQueue = xQueueCreate(16, sizeof(Cmd));
  BLEDevice::init("ESP32C3-Den");
  BLEServer *srv = BLEDevice::createServer();
  srv->setCallbacks(new SrvCB());
  BLEService *svc = srv->createService(UART_SVC);
  txChar = svc->createCharacteristic(UART_TX, BLECharacteristic::PROPERTY_NOTIFY);
  txChar->addDescriptor(new BLE2902());
  BLECharacteristic *rx = svc->createCharacteristic(UART_RX,
      BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setCallbacks(new RxCB());
  svc->start();
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(UART_SVC);
  adv->setScanResponse(true);
  BLEDevice::startAdvertising();
}

void writeDuty(int i, float pct) {
  int duty = (int)lroundf(powf(pct / 100.0f, 2.2f) * PWM_MAX);
  if (pct > 0 && duty == 0) duty = 1;
  if (duty == lastDuty[i]) return;
  lastDuty[i] = duty;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(PIN_DEN[i], duty);
#else
  ledcWrite(i, duty);
#endif
}

void effects() {
  uint32_t now = millis();
  if (now - candleAt >= 80) {
    candleAt = now;
    for (int i = 0; i < 2; i++) candle[i] = random(50, 101) / 100.0f;
  }
  static const char SOS[] = "1010100011101110111000101010000000";
  for (int i = 0; i < 2; i++) {
    Den &d = den[i];
    float k = 1;
    float phase = (now % d.period) / (float)d.period;
    switch (d.mode) {
      case 1: k = phase < 0.5f ? 1 : 0; break;
      case 2: k = phase < 0.5f ? 0 : 1; break;
      case 3: {   // chu ky tho = 3 lan chu ky nhay
        float p = (now % (d.period * 3)) / (float)(d.period * 3);
        k = (1 - cosf(p * 2 * PI)) / 2;
        break;
      }
      case 4: k = SOS[(now / (d.period / 5)) % (sizeof(SOS) - 1)] == '1'; break;
      case 5: k = candle[i]; break;
    }
    writeDuty(i, d.on ? d.b * k : 0);
  }
}

void save() {
  prefs.putBytes("den", den, sizeof(den));
  dirty = false;
}

const char PAGE[] PROGMEM = R"HTML(
<!doctype html><html lang="vi"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Điều khiển đèn</title>
<style>
*{box-sizing:border-box}
body{margin:0;padding:16px;font-family:system-ui,sans-serif;background:#111827;color:#f3f4f6;max-width:480px;margin:auto}
h1{font-size:22px;text-align:center}
.card{background:#1f2937;border-radius:16px;padding:16px;margin-bottom:14px}
.row{display:flex;justify-content:space-between;align-items:center;gap:8px}
input[type=range]{width:100%;height:36px;accent-color:#fbbf24}
button,select{font-size:16px;padding:12px;border:0;border-radius:10px;background:#374151;color:#fff}
button.on{background:#f59e0b;color:#111}
select{width:100%;margin:6px 0}
label{font-size:14px;color:#9ca3af}
.row button{flex:1}
</style></head><body>
<h1>💡 Điều khiển đèn</h1>
<div id="cards"></div>
<div class="card">
<div class="row"><button onclick="all(1)">Bật cả hai</button><button onclick="all(0)">Tắt cả hai</button></div>
<p><label>Hẹn giờ tắt: <span id="left">không</span></label></p>
<div class="row"><button onclick="timer(5)">5p</button><button onclick="timer(15)">15p</button>
<button onclick="timer(30)">30p</button><button onclick="timer(0)">Hủy</button></div>
</div>
<script>
const $=id=>document.getElementById(id);
const MODES=['Sáng đều','Nhấp nháy','Nháy so le','Thở','SOS','Ánh nến'];
let S=[],busy=0,q=Promise.resolve();
for(let i=0;i<2;i++)$('cards').innerHTML+=`<div class="card">
<div class="row"><b>Đèn ${i+1}</b><button id="on${i}" style="flex:0 0 90px" onclick="set(${i},'on',S[${i}].on?0:1)">--</button></div>
<label>Độ sáng <span id="bt${i}"></span>%</label>
<input id="b${i}" type="range" min="1" max="100" oninput="set(${i},'b',+this.value)">
<select id="m${i}" onchange="set(${i},'mode',+this.value)">${MODES.map((m,n)=>`<option value="${n}">${m}</option>`).join('')}</select>
<label>Chu kỳ hiệu ứng <span id="pt${i}"></span> giây (nhỏ = nhanh)</label>
<input id="p${i}" type="range" min="200" max="3000" step="100" oninput="set(${i},'period',+this.value)">
</div>`;
function draw(){S.forEach((d,i)=>{
$('on'+i).textContent=d.on?'BẬT':'TẮT';$('on'+i).className=d.on?'on':'';
$('b'+i).value=d.b;$('bt'+i).textContent=d.b;$('m'+i).value=d.mode;
$('p'+i).value=d.period;$('pt'+i).textContent=(d.period/1000).toFixed(1)})}
let wait={};
function set(i,k,v){S[i][k]=v;draw();clearTimeout(wait[i+k]);busy++;
wait[i+k]=setTimeout(()=>send(`/set?d=${i}&${k}=${v}`),80);setTimeout(()=>busy--,600)}
function send(u){q=q.then(()=>fetch(u)).catch(()=>{})}
function all(v){set(0,'on',v);set(1,'on',v)}
function timer(m){send('/timer?min='+m);setTimeout(load,300)}
function load(){fetch('/get').then(r=>r.json()).then(j=>{if(busy)return;S=j.den;draw();
$('left').textContent=j.left?Math.floor(j.left/60)+' phút '+j.left%60+' giây':'không'}).catch(()=>{})}
load();setInterval(load,2000);
</script></body></html>
)HTML";

void handleGet() {
  uint32_t left = 0;
  if (offLen) {
    uint32_t e = millis() - offStart;
    if (e < offLen) left = (offLen - e) / 1000;
  }
  String s = "{\"left\":" + String(left) + ",\"den\":[";
  for (int i = 0; i < 2; i++) {
    if (i) s += ",";
    s += "{\"on\":" + String(den[i].on) + ",\"b\":" + String(den[i].b) +
         ",\"mode\":" + String(den[i].mode) + ",\"period\":" + String(den[i].period) + "}";
  }
  server.send(200, "application/json", s + "]}");
}

void handleSet() {
  int i = server.arg("d").toInt();
  if (i < 0 || i > 1) { server.send(400, "text/plain", "sai den"); return; }
  Den &d = den[i];
  if (server.hasArg("on"))     d.on = server.arg("on").toInt() != 0;
  if (server.hasArg("b"))      d.b = constrain(server.arg("b").toInt(), 1, 100);
  if (server.hasArg("mode"))   d.mode = constrain(server.arg("mode").toInt(), 0, 5);
  if (server.hasArg("period")) d.period = constrain(server.arg("period").toInt(), 200, 3000);
  changed();
  server.send(200, "text/plain", "OK");
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BTN, INPUT_PULLUP);
  prefs.begin("den", false);
  if (prefs.getBytesLength("den") == sizeof(den)) prefs.getBytes("den", den, sizeof(den));

  for (int i = 0; i < 2; i++) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcAttach(PIN_DEN[i], PWM_FREQ, PWM_BITS);
#else
    ledcSetup(i, PWM_FREQ, PWM_BITS);
    ledcAttachPin(PIN_DEN[i], i);
#endif
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  // WiFi.setTxPower(WIFI_POWER_8_5dBm);  // bo comment neu song yeu

  server.on("/", []() { server.send_P(200, "text/html", PAGE); });
  server.on("/get", handleGet);
  server.on("/set", handleSet);
  server.on("/timer", []() {
    long m = constrain(server.arg("min").toInt(), 0, 1440);
    offStart = millis();
    offLen = m * 60000UL;
    server.send(200, "text/plain", "OK");
  });
  server.begin();
  bleInit();
}

void loop() {
  server.handleClient();

  if (Serial.available()) runCmd(Serial.readStringUntil('\n'));
  Cmd m;
  while (xQueueReceive(cmdQueue, &m, 0)) runCmd(String(m.t));

  if (offLen && millis() - offStart >= offLen) {
    offLen = 0;
    den[0].on = den[1].on = 0;
    changed();
  }

  button();
  effects();
  if (dirty && millis() - dirtyAt > 3000) save();   // do ghi flash
  delay(2);
}
