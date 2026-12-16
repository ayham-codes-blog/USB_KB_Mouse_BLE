#include <LovyanGFX.hpp>
#include <EspUsbHost.h>
#include <BleConnectionStatus.h>
#include <BleCompositeHID.h>
#include <KeyboardDevice.h>
#include <MouseDevice.h>
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include <NimBLEDevice.h>
#include "host/ble_hs.h"

extern "C" int lwip_hook_ip6_input(void *pbuf, void *netif) {
  return 0;
}

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ILI9341 _panel;
  lgfx::Bus_SPI       _bus;
  lgfx::Light_PWM     _light;
public:
  LGFX(void) {
    {
      auto cfg = _bus.config();
      cfg.spi_host   = SPI2_HOST;
      cfg.spi_mode   = 0;
      cfg.freq_write = 40000000;
      cfg.pin_sclk   = 48;
      cfg.pin_mosi   = 12;
      cfg.pin_miso   = -1;
      cfg.pin_dc     = 47;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs       = -1;
      cfg.pin_rst      = 3;
      cfg.panel_width  = 240;
      cfg.panel_height = 320;
      cfg.invert       = false;
      cfg.rgb_order    = false;
      _panel.config(cfg);
    }
    {
      auto cfg = _light.config();
      cfg.pin_bl      = 39;
      cfg.invert      = false;
      cfg.freq        = 44100;
      cfg.pwm_channel = 7;
      _light.config(cfg);
      _panel.setLight(&_light);
    }
    setPanel(&_panel);
  }
};

LGFX tft;

// Pure Keyboard + Mouse Composite BLE (Preserves real WASD / Shift / Ctrl keys on Android)
BleCompositeHID compositeHID("ESP32 Dual-Player KB/Mouse", "Espressif", 100);
KeyboardDevice* keyboard;
MouseDevice* mouse;
EspUsbHost usbHost;

// Shared PS1 + Sega Pins
const byte PIN_PSX_DAT  = 15; // Also Sega Pin 1 (White - Up / Z)
const byte PIN_PSX_CMD  = 16; // Also Sega Pin 2 (Blue - Down / Y)
const byte PIN_PSX_ATT  = 17; // Also Sega Pin 3 (Green - Left / X)
const byte PIN_PSX_CLK  = 18; // Also Sega Pin 4 (Brown - Right / Mode)
const byte PIN_SEGA_BA  = 7;  // Sega Pin 6 (Orange - B / A)
const byte PIN_SEGA_SEL = 5;  // Sega Pin 7 (Red - SELECT Mux)
const byte PIN_SEGA_CS  = 6;  // Sega Pin 9 (Grey - C / Start)

uint8_t psxData[9];
uint16_t btnCurr = 0;
uint16_t btnPrev = 0;
uint32_t btnCurr32 = 0;
uint32_t btnPrev32 = 0;
uint32_t padSentMask32 = 0;
int padType = 0; // 0 = None, 1 = PS1 / Wireless, 2 = Sega 6-Button
int lastPadType = -1;

#define BTN_SELECT   (1UL << 0)
#define BTN_L3       (1UL << 1)
#define BTN_R3       (1UL << 2)
#define BTN_START    (1UL << 3)
#define BTN_UP       (1UL << 4)
#define BTN_RIGHT    (1UL << 5)
#define BTN_DOWN     (1UL << 6)
#define BTN_LEFT     (1UL << 7)
#define BTN_L2       (1UL << 8)
#define BTN_R2       (1UL << 9)
#define BTN_L1       (1UL << 10)
#define BTN_R1       (1UL << 11)
#define BTN_TRIANGLE (1UL << 12)
#define BTN_CIRCLE   (1UL << 13)
#define BTN_CROSS    (1UL << 14)
#define BTN_SQUARE   (1UL << 15)
#define BTN_RS_UP    (1UL << 16)
#define BTN_RS_DOWN  (1UL << 17)
#define BTN_RS_LEFT  (1UL << 18)
#define BTN_RS_RIGHT (1UL << 19)

bool usbActive = false;
bool lastUsbActive = false;
bool lastBleConn = false;
bool screenSleeping = false;
bool manualWake = false;
unsigned long wakeTimer = 0;
uint8_t prevKeys[6] = {0};
uint8_t prevMod = 0;

void returnToBootMenu() {
  const esp_partition_t* bootMenu = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "boot-menu");
  if (bootMenu != NULL) {
    tft.setBrightness(220);
    tft.fillScreen(TFT_BLACK);
    tft.setTextSize(2);
    tft.setTextColor(TFT_CYAN, TFT_BLACK);
    tft.setCursor(20, 105);
    tft.println("Returning to Menu...");
    delay(250);
    esp_ota_set_boot_partition(bootMenu);
    esp_restart();
  }
}

void drawStatusScreen(bool keepAwake) {
  screenSleeping = false;
  wakeTimer = millis();
  tft.setBrightness(160);
  tft.fillScreen(TFT_BLACK);

  tft.fillRect(0, 0, 320, 36, TFT_NAVY);
  tft.setTextSize(2);
  tft.setTextColor(TFT_WHITE, TFT_NAVY);
  tft.setCursor(16, 10);
  tft.println("2P PURE KB & MOUSE BLE");

  bool btConn = compositeHID.isConnected();
  lastBleConn = btConn;
  lastUsbActive = usbActive;
  lastPadType = padType;

  tft.setTextSize(2);
  tft.setCursor(18, 50);
  tft.setTextColor(btConn ? TFT_GREEN : TFT_ORANGE, TFT_BLACK);
  tft.println(btConn ? "BT : CONNECTED" : "BT : Waiting...");

  tft.setCursor(18, 80);
  tft.setTextColor(usbActive ? TFT_GREEN : TFT_CYAN, TFT_BLACK);
  tft.println(usbActive ? "P1 : USB KB & MOUSE ON" : "P1 : USB Hub Ready");

  tft.setCursor(18, 110);
  if (padType == 1) {
    tft.setTextColor(TFT_GREEN, TFT_BLACK);
    tft.println("P2 : PS1 (IJKL + 7890)");
  } else if (padType == 2) {
    tft.setTextColor(TFT_GREEN, TFT_BLACK);
    tft.println("P2 : SEGA (IJKL + ;'.,)");
  } else {
    tft.setTextColor(TFT_DARKGREY, TFT_BLACK);
    tft.println("P2 : No Pad Connected");
  }

  tft.drawFastHLine(16, 145, 288, TFT_DARKGREY);
  tft.setTextSize(1);
  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.setCursor(18, 156);
  tft.println(keepAwake ? "Screen Locked ON (ScrollLock / SEL+TRI to sleep)" : "Auto-sleep in 3s (ScrollLock to toggle)");

  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.setCursor(18, 182);
  tft.println("Screen : ScrollLock | SEL+TRI | MODE+X");
  tft.setCursor(18, 200);
  tft.println("Menu   : Ctrl+Alt+Esc | SEL+ST+L1+R1");
  tft.setCursor(18, 218);
  tft.println("Sega Menu: START+MODE+A+C");
}

void toggleScreenManual() {
  if (screenSleeping) {
    manualWake = true;
    drawStatusScreen(true);
  } else {
    manualWake = false;
    screenSleeping = true;
    tft.setBrightness(0);
  }
}

void processKeyboardReport(uint8_t modifier, const uint8_t* keycode) {
  usbActive = true;
  bool ctrl = (modifier & 0x11) != 0;
  bool alt  = (modifier & 0x44) != 0;

  for (int i = 0; i < 6; i++) {
    uint8_t code = keycode[i];
    if (code == 0) continue;
    bool wasHeld = false;
    for (int j = 0; j < 6; j++) {
      if (prevKeys[j] == code) { wasHeld = true; break; }
    }
    if (!wasHeld) {
      if (ctrl && alt && code == 0x29) {
        keyboard->resetKeys();
        returnToBootMenu();
      }
      if (code == 0x47) {
        toggleScreenManual();
      }
    }
  }

  if (!compositeHID.isConnected()) {
    memcpy(prevKeys, keycode, 6);
    prevMod = modifier;
    return;
  }

  for (int i = 0; i < 8; i++) {
    uint8_t bit = (1 << i);
    bool nowOn  = (modifier & bit);
    bool prevOn = (prevMod & bit);
    if (nowOn && !prevOn) keyboard->modifierKeyPress(bit);
    else if (!nowOn && prevOn) keyboard->modifierKeyRelease(bit);
  }
  prevMod = modifier;

  for (int i = 0; i < 6; i++) {
    uint8_t oldCode = prevKeys[i];
    if (oldCode == 0 || oldCode == 0x47) continue;
    bool stillHeld = false;
    for (int j = 0; j < 6; j++) {
      if (keycode[j] == oldCode) { stillHeld = true; break; }
    }
    if (!stillHeld) keyboard->keyRelease(oldCode);
  }

  for (int i = 0; i < 6; i++) {
    uint8_t newCode = keycode[i];
    if (newCode == 0 || newCode == 0x47) continue;
    bool wasHeld = false;
    for (int j = 0; j < 6; j++) {
      if (prevKeys[j] == newCode) { wasHeld = true; break; }
    }
    if (!wasHeld) keyboard->keyPress(newCode);
  }
  memcpy(prevKeys, keycode, 6);
}

void processMouseReport(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel) {
  usbActive = true;
  if (!compositeHID.isConnected()) return;

  if (buttons & 0x01) mouse->mousePress(MOUSE_LOGICAL_LEFT_BUTTON);
  else                mouse->mouseRelease(MOUSE_LOGICAL_LEFT_BUTTON);

  if (buttons & 0x02) mouse->mousePress(MOUSE_LOGICAL_RIGHT_BUTTON);
  else                mouse->mouseRelease(MOUSE_LOGICAL_RIGHT_BUTTON);

  if (buttons & 0x04) mouse->mousePress(0x04);
  else                mouse->mouseRelease(0x04);

  if (dx != 0 || dy != 0) {
    mouse->mouseMove(dx, dy, 0, 0);
  }
  if (wheel != 0) {
    mouse->mouseMove(0, 0, wheel, 0);
  }
}
void setPsxPinModes() {
  pinMode(PIN_PSX_DAT, INPUT_PULLUP);
  pinMode(PIN_PSX_CMD, OUTPUT);
  pinMode(PIN_PSX_ATT, OUTPUT);
  pinMode(PIN_PSX_CLK, OUTPUT);
  digitalWrite(PIN_PSX_ATT, HIGH);
  digitalWrite(PIN_PSX_CLK, HIGH);
  digitalWrite(PIN_PSX_CMD, HIGH);

  pinMode(PIN_SEGA_BA, INPUT_PULLUP);
  pinMode(PIN_SEGA_CS, INPUT_PULLUP);
  pinMode(PIN_SEGA_SEL, INPUT_PULLUP);
}

void setSegaPinModes() {
  pinMode(PIN_PSX_DAT, INPUT_PULLUP);
  pinMode(PIN_PSX_CMD, INPUT_PULLUP);
  pinMode(PIN_PSX_ATT, INPUT_PULLUP);
  pinMode(PIN_PSX_CLK, INPUT_PULLUP);
  pinMode(PIN_SEGA_BA, INPUT_PULLUP);
  pinMode(PIN_SEGA_CS, INPUT_PULLUP);
  pinMode(PIN_SEGA_SEL, OUTPUT);
  digitalWrite(PIN_SEGA_SEL, HIGH);
}

byte psxTransfer(byte outByte) {
  byte inByte = 0;
  for (int i = 0; i < 8; i++) {
    digitalWrite(PIN_PSX_CMD, (outByte & (1 << i)) ? HIGH : LOW);
    digitalWrite(PIN_PSX_CLK, LOW);
    delayMicroseconds(10);
    if (digitalRead(PIN_PSX_DAT)) inByte |= (1 << i);
    digitalWrite(PIN_PSX_CLK, HIGH);
    delayMicroseconds(10);
  }
  delayMicroseconds(15);
  return inByte;
}

bool tryPsxPoll() {
  setPsxPinModes();
  delayMicroseconds(15);
  digitalWrite(PIN_PSX_ATT, LOW);
  delayMicroseconds(15);
  psxData[0] = psxTransfer(0x01);
  psxData[1] = psxTransfer(0x42);
  psxData[2] = psxTransfer(0x00);
  psxData[3] = psxTransfer(0x00);
  psxData[4] = psxTransfer(0x00);
  if ((psxData[1] & 0xF0) == 0x70) {
    for (int i = 5; i < 9; i++) psxData[i] = psxTransfer(0x00);
  } else {
    psxData[5] = psxData[6] = psxData[7] = psxData[8] = 128;
  }
  digitalWrite(PIN_PSX_ATT, HIGH);

  if (psxData[2] == 0x5A) {
    uint16_t rawBtn = ~((uint16_t)psxData[3] | ((uint16_t)psxData[4] << 8));
    btnCurr = rawBtn;
    btnCurr32 = rawBtn;

    if ((psxData[1] & 0xF0) == 0x70) {
      // Left Analog Stick -> D-Pad (I, K, J, L)
      if (psxData[8] < 60)  btnCurr32 |= BTN_UP;
      if (psxData[8] > 195) btnCurr32 |= BTN_DOWN;
      if (psxData[7] < 60)  btnCurr32 |= BTN_LEFT;
      if (psxData[7] > 195) btnCurr32 |= BTN_RIGHT;

      // Right Analog Stick -> Dedicated Keys (7, 8, 9, 0)
      if (psxData[6] < 60)  btnCurr32 |= BTN_RS_UP;
      if (psxData[6] > 195) btnCurr32 |= BTN_RS_DOWN;
      if (psxData[5] < 60)  btnCurr32 |= BTN_RS_LEFT;
      if (psxData[5] > 195) btnCurr32 |= BTN_RS_RIGHT;
    }
    return true;
  }
  return false;
}

bool trySegaPoll() {
  setSegaPinModes();
  psxData[5] = psxData[6] = psxData[7] = psxData[8] = 128;

  digitalWrite(PIN_SEGA_SEL, HIGH);
  delayMicroseconds(15);
  bool up1    = !digitalRead(PIN_PSX_DAT);
  bool down1  = !digitalRead(PIN_PSX_CMD);
  bool left1  = !digitalRead(PIN_PSX_ATT);
  bool right1 = !digitalRead(PIN_PSX_CLK);
  bool btnB   = !digitalRead(PIN_SEGA_BA);
  bool btnC   = !digitalRead(PIN_SEGA_CS);

  digitalWrite(PIN_SEGA_SEL, LOW);
  delayMicroseconds(15);
  bool left0  = !digitalRead(PIN_PSX_ATT);
  bool right0 = !digitalRead(PIN_PSX_CLK);
  bool btnA   = !digitalRead(PIN_SEGA_BA);
  bool start  = !digitalRead(PIN_SEGA_CS);

  if (!(left0 && right0)) return false;

  digitalWrite(PIN_SEGA_SEL, HIGH); delayMicroseconds(12);
  digitalWrite(PIN_SEGA_SEL, LOW);  delayMicroseconds(12);
  digitalWrite(PIN_SEGA_SEL, HIGH); delayMicroseconds(12);
  digitalWrite(PIN_SEGA_SEL, LOW);  delayMicroseconds(12);
  bool is6Btn = (!digitalRead(PIN_PSX_DAT) && !digitalRead(PIN_PSX_CMD));

  digitalWrite(PIN_SEGA_SEL, HIGH);
  delayMicroseconds(12);
  bool btnZ = false, btnY = false, btnX = false, mode = false;
  if (is6Btn) {
    btnZ = !digitalRead(PIN_PSX_DAT);
    btnY = !digitalRead(PIN_PSX_CMD);
    btnX = !digitalRead(PIN_PSX_ATT);
    mode = !digitalRead(PIN_PSX_CLK);
  }

  uint16_t mask = 0;
  if (up1)    mask |= BTN_UP;
  if (down1)  mask |= BTN_DOWN;
  if (left1)  mask |= BTN_LEFT;
  if (right1) mask |= BTN_RIGHT;
  if (btnA)   mask |= BTN_CROSS;
  if (btnB)   mask |= BTN_CIRCLE;
  if (btnC)   mask |= BTN_SQUARE;
  if (btnX)   mask |= BTN_TRIANGLE;
  if (btnY)   mask |= BTN_L1;
  if (btnZ)   mask |= BTN_R1;
  if (start)  mask |= BTN_START;
  if (mode)   mask |= BTN_SELECT;

  btnCurr = mask;
  return true;
}

int pollController() {
  btnPrev = btnCurr;
  btnPrev32 = btnCurr32;
  if (tryPsxPoll()) { padType = 1; return 1; }
  if (trySegaPoll()) { btnCurr32 = btnCurr; padType = 2; return 2; }
  btnCurr = 0;
  btnCurr32 = 0;
  padType = 0;
  return 0;
}

bool btnPressed(uint16_t mask) { return (btnCurr & mask) != 0; }
bool btnJustPressed(uint16_t mask) { return (btnCurr & mask) && !(btnPrev & mask); }

// Maps all 16 PS1/Sega buttons + 4 Right Analog Stick directions to right-side keyboard HID keycodes
struct PadKeyBind {
  uint32_t btnMask;
  uint8_t  hidKey;
};

const PadKeyBind p2Bindings[20] = {
  { BTN_UP,       0x0C }, // 'i'
  { BTN_DOWN,     0x0E }, // 'k'
  { BTN_LEFT,     0x0D }, // 'j'
  { BTN_RIGHT,    0x0F }, // 'l'
  { BTN_CROSS,    0x33 }, // ';'  (PS1 Cross / Sega A)
  { BTN_CIRCLE,   0x34 }, // '\'' (PS1 Circle / Sega B)
  { BTN_SQUARE,   0x36 }, // ','  (PS1 Square / Sega C)
  { BTN_TRIANGLE, 0x37 }, // '.'  (PS1 Triangle / Sega X)
  { BTN_L1,       0x18 }, // 'u'  (PS1 L1 / Sega Y)
  { BTN_R1,       0x12 }, // 'o'  (PS1 R1 / Sega Z)
  { BTN_L2,       0x13 }, // 'p'  (PS1 L2)
  { BTN_R2,       0x2F }, // '['  (PS1 R2)
  { BTN_SELECT,   0x30 }, // ']'  (PS1 Select / Sega Mode)
  { BTN_START,    0x31 }, // '\'  (PS1 Start / Sega Start)
  { BTN_L3,       0x38 }, // '/'  (PS1 L3)
  { BTN_R3,       0x2E }, // '='  (PS1 R3)
  { BTN_RS_UP,    0x24 }, // '7'  (PS1 Right Stick Up)
  { BTN_RS_DOWN,  0x25 }, // '8'  (PS1 Right Stick Down)
  { BTN_RS_LEFT,  0x26 }, // '9'  (PS1 Right Stick Left)
  { BTN_RS_RIGHT, 0x27 }  // '0'  (PS1 Right Stick Right)
};

void syncPadAsPlayer2Keys(uint32_t activeMask) {
  for (int i = 0; i < 20; i++) {
    uint32_t bit = p2Bindings[i].btnMask;
    uint8_t  key = p2Bindings[i].hidKey;
    bool nowOn  = (activeMask & bit) != 0;
    bool prevOn = (padSentMask32 & bit) != 0;

    if (nowOn && !prevOn) {
      keyboard->keyPress(key);
    } else if (!nowOn && prevOn) {
      keyboard->keyRelease(key);
    }
  }
  padSentMask32 = activeMask;
}

void setup() {
  uint8_t customMac[6] = {0x02, 0x12, 0x34, 0x56, 0x78, 0x9A};

  tft.init();
  tft.setRotation(3);

  KeyboardConfiguration kbConfig;
  kbConfig.setAutoReport(true);
  keyboard = new KeyboardDevice(kbConfig);

  MouseConfiguration mouseConfig;
  mouseConfig.setAutoReport(true);
  mouse = new MouseDevice(mouseConfig);

    compositeHID.addDevice(keyboard);
  compositeHID.addDevice(mouse);
  compositeHID.begin();

  // Assign permanent Static Random BLE MAC so Tab S8+ keeps both devices paired
  uint8_t rndAddr[6] = {0x9A, 0x78, 0x56, 0x34, 0x12, 0xD2}; // Top 2 bits of last byte = 11 (Static Random)
  ble_hs_id_set_rnd(rndAddr);
  NimBLEDevice::setOwnAddrType(BLE_OWN_ADDR_RANDOM);
  NimBLEDevice::getAdvertising()->stop();
  NimBLEDevice::getAdvertising()->start();

  usbHost.onKeyboard([](const auto& event) {
    uint8_t keys[6] = {0};
    if (event.pressed) keys[0] = event.keycode;
    processKeyboardReport(event.modifiers, keys);
  });

  usbHost.onMouse([](const auto& event) {
    processMouseReport(event.buttons, event.x, event.y, event.wheel);
  });

  usbHost.begin();
  pollController();
  drawStatusScreen(false);
}

void loop() {
  bool btNow = compositeHID.isConnected();
  if (btNow != lastBleConn || usbActive != lastUsbActive) {
    manualWake = false;
    drawStatusScreen(false);
  }

  if (!screenSleeping && !manualWake && (millis() - wakeTimer > 3000)) {
    screenSleeping = true;
    tft.setBrightness(0);
  }

  static unsigned long lastPadPoll = 0;
  if (millis() - lastPadPoll >= 10) {
    lastPadPoll = millis();
    int currentPad = pollController();

    if (currentPad != lastPadType) {
      manualWake = false;
      drawStatusScreen(false);
    }

    if (currentPad > 0) {
      if (btnPressed(BTN_SELECT) && btnJustPressed(BTN_TRIANGLE)) {
        toggleScreenManual();
      }

      bool exitPsx  = (currentPad == 1 && btnPressed(BTN_SELECT) && btnPressed(BTN_START) && btnPressed(BTN_L1) && btnPressed(BTN_R1));
      bool exitSega = (currentPad == 2 && btnPressed(BTN_SELECT) && btnPressed(BTN_START) && btnPressed(BTN_CROSS) && btnPressed(BTN_SQUARE));
      if (exitPsx || exitSega) {
        if (btNow) syncPadAsPlayer2Keys(0);
        returnToBootMenu();
      }

      if (btNow) {
        syncPadAsPlayer2Keys(btnCurr32);
      }
    } else if (padSentMask32 != 0 && btNow) {
      syncPadAsPlayer2Keys(0);
    }
  }
  delay(2);
}
