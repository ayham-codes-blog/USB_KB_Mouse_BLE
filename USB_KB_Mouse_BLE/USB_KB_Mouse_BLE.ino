#include <LovyanGFX.hpp>
#include <EspUsbHost.h>
#include <BleConnectionStatus.h>
#include <BleCompositeHID.h>
#include <KeyboardDevice.h>
#include <MouseDevice.h>
#include <GamepadDevice.h>
#include "esp_ota_ops.h"
#include "esp_partition.h"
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

// Composite BLE Devices (Simultaneous Keyboard + Mouse + Gamepad)
BleCompositeHID compositeHID("ESP32 All-in-One HID", "Espressif", 100);
KeyboardDevice* keyboard;
MouseDevice* mouse;
GamepadDevice* gamepad;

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
int padType = 0; // 0 = None, 1 = PS1 / Wireless, 2 = Sega 6-Button
int lastPadType = -1;

#define BTN_SELECT   (1 << 0)
#define BTN_L3       (1 << 1)
#define BTN_R3       (1 << 2)
#define BTN_START    (1 << 3)
#define BTN_UP       (1 << 4)
#define BTN_RIGHT    (1 << 5)
#define BTN_DOWN     (1 << 6)
#define BTN_LEFT     (1 << 7)
#define BTN_L2       (1 << 8)
#define BTN_R2       (1 << 9)
#define BTN_L1       (1 << 10)
#define BTN_R1       (1 << 11)
#define BTN_TRIANGLE (1 << 12)
#define BTN_CIRCLE   (1 << 13)
#define BTN_CROSS    (1 << 14)
#define BTN_SQUARE   (1 << 15)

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

  // Header
  tft.fillRect(0, 0, 320, 36, TFT_NAVY);
  tft.setTextSize(2);
  tft.setTextColor(TFT_WHITE, TFT_NAVY);
  tft.setCursor(16, 10);
  tft.println("ALL-IN-ONE BLE BRIDGE");

  bool btConn = compositeHID.isConnected();
  lastBleConn = btConn;
  lastUsbActive = usbActive;
  lastPadType = padType;

  // Status Cards
  tft.setTextSize(2);
  tft.setCursor(18, 50);
  tft.setTextColor(btConn ? TFT_GREEN : TFT_ORANGE, TFT_BLACK);
  tft.println(btConn ? "BT : CONNECTED" : "BT : Waiting...");

  tft.setCursor(18, 80);
  tft.setTextColor(usbActive ? TFT_GREEN : TFT_CYAN, TFT_BLACK);
  tft.println(usbActive ? "USB: KB & MOUSE ACTIVE" : "USB: Hub Ready");

  tft.setCursor(18, 110);
  if (padType == 1) {
    tft.setTextColor(TFT_GREEN, TFT_BLACK);
    tft.println("PAD: PS1 / WIRELESS");
  } else if (padType == 2) {
    tft.setTextColor(TFT_GREEN, TFT_BLACK);
    tft.println("PAD: SEGA 6-BUTTON");
  } else {
    tft.setTextColor(TFT_DARKGREY, TFT_BLACK);
    tft.println("PAD: None (Optional)");
  }

  // Footer Shortcuts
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

  // Check newly pressed keys for shortcuts
  for (int i = 0; i < 6; i++) {
    uint8_t code = keycode[i];
    if (code == 0) continue;
    bool wasHeld = false;
    for (int j = 0; j < 6; j++) {
      if (prevKeys[j] == code) { wasHeld = true; break; }
    }
    if (!wasHeld) {
      // Ctrl + Alt + Esc -> Return to Boot Menu
      if (ctrl && alt && code == 0x29) {
        keyboard->resetKeys();
        returnToBootMenu();
      }
      // Scroll Lock (0x47) -> Toggle Screen On/Off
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

  // Sync Modifiers
  for (int i = 0; i < 8; i++) {
    uint8_t bit = (1 << i);
    bool nowOn  = (modifier & bit);
    bool prevOn = (prevMod & bit);
    if (nowOn && !prevOn) keyboard->modifierKeyPress(bit);
    else if (!nowOn && prevOn) keyboard->modifierKeyRelease(bit);
  }
  prevMod = modifier;

  // Release old keys
  for (int i = 0; i < 6; i++) {
    uint8_t oldCode = prevKeys[i];
    if (oldCode == 0 || oldCode == 0x47) continue;
    bool stillHeld = false;
    for (int j = 0; j < 6; j++) {
      if (keycode[j] == oldCode) { stillHeld = true; break; }
    }
    if (!stillHeld) keyboard->keyRelease(oldCode);
  }

  // Press new keys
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

  if (dx != 0 || dy != 0 || wheel != 0) {
    mouse->mouseMove(dx, dy, wheel, 0);
  }
}

class MyUsbHost : public EspUsbHost {
public:
  void onKeyboard(hid_keyboard_report_t report, hid_keyboard_report_t last_report) {
    processKeyboardReport(report.modifier, report.keycode);
  }
  void onMouse(hid_mouse_report_t report, uint8_t last_report) {
    processMouseReport(report.buttons, report.x, report.y, report.wheel);
  }
  void onReceive(const usb_transfer_t *transfer) {
    if (!transfer || !transfer->data_buffer || transfer->actual_num_bytes < 3) return;
    const uint8_t *buf = transfer->data_buffer;
    size_t len = transfer->actual_num_bytes;
    if (len == 8) {
      processKeyboardReport(buf[0], &buf[2]);
    } else if (len >= 3 && len <= 7) {
      int8_t wheel = (len >= 4) ? (int8_t)buf[3] : 0;
      processMouseReport(buf[0], (int8_t)buf[1], (int8_t)buf[2], wheel);
    }
  }
};

MyUsbHost usbHost;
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
    btnCurr = ~((uint16_t)psxData[3] | ((uint16_t)psxData[4] << 8));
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
  if (tryPsxPoll()) { padType = 1; return 1; }
  if (trySegaPoll()) { padType = 2; return 2; }
  btnCurr = 0;
  padType = 0;
  return 0;
}

bool btnPressed(uint16_t mask) { return (btnCurr & mask) != 0; }
bool btnJustPressed(uint16_t mask) { return (btnCurr & mask) && !(btnPrev & mask); }

int16_t formatAxis(byte val) {
  int diff = (int)val - 128;
  if (abs(diff) < 12) return 0;
  if (diff < -127) diff = -127;
  if (diff > 127) diff = 127;
  return (int16_t)(diff * 258);
}

void updateGamepadBle() {
  btnPressed(BTN_CROSS)    ? gamepad->press(BUTTON_1) : gamepad->release(BUTTON_1);
  btnPressed(BTN_CIRCLE)   ? gamepad->press(BUTTON_2) : gamepad->release(BUTTON_2);
  btnPressed(BTN_SQUARE)   ? gamepad->press(BUTTON_3) : gamepad->release(BUTTON_3);
  btnPressed(BTN_TRIANGLE) ? gamepad->press(BUTTON_4) : gamepad->release(BUTTON_4);
  btnPressed(BTN_L1)       ? gamepad->press(BUTTON_5) : gamepad->release(BUTTON_5);
  btnPressed(BTN_R1)       ? gamepad->press(BUTTON_6) : gamepad->release(BUTTON_6);
  btnPressed(BTN_L2)       ? gamepad->press(BUTTON_7) : gamepad->release(BUTTON_7);
  btnPressed(BTN_R2)       ? gamepad->press(BUTTON_8) : gamepad->release(BUTTON_8);
  btnPressed(BTN_SELECT)   ? gamepad->press(BUTTON_9) : gamepad->release(BUTTON_9);
  btnPressed(BTN_START)    ? gamepad->press(BUTTON_10): gamepad->release(BUTTON_10);
  btnPressed(BTN_L3)       ? gamepad->press(BUTTON_11): gamepad->release(BUTTON_11);
  btnPressed(BTN_R3)       ? gamepad->press(BUTTON_12): gamepad->release(BUTTON_12);

  uint8_t hat = DPAD_CENTERED;
  bool up = btnPressed(BTN_UP);
  bool down = btnPressed(BTN_DOWN);
  bool left = btnPressed(BTN_LEFT);
  bool right = btnPressed(BTN_RIGHT);

  if (up && right) hat = DPAD_UP_RIGHT;
  else if (up && left) hat = DPAD_UP_LEFT;
  else if (down && right) hat = DPAD_DOWN_RIGHT;
  else if (down && left) hat = DPAD_DOWN_LEFT;
  else if (up) hat = DPAD_UP;
  else if (down) hat = DPAD_DOWN;
  else if (left) hat = DPAD_LEFT;
  else if (right) hat = DPAD_RIGHT;
  gamepad->setHat1(hat);

  gamepad->setRightThumb(formatAxis(psxData[5]), formatAxis(psxData[6]));
  gamepad->setLeftThumb(formatAxis(psxData[7]), formatAxis(psxData[8]));
  gamepad->sendGamepadReport();
}

void setup() {
  tft.init();
  tft.setRotation(3);

  KeyboardConfiguration kbConfig;
  kbConfig.setAutoReport(true);
  keyboard = new KeyboardDevice(kbConfig);

  MouseConfiguration mouseConfig;
  mouseConfig.setAutoReport(true);
  mouse = new MouseDevice(mouseConfig);

  GamepadConfiguration padConfig;
  padConfig.setAutoReport(false);
  padConfig.setAxesMin(-32767);
  padConfig.setAxesMax(32767);
  gamepad = new GamepadDevice(padConfig);

  compositeHID.addDevice(keyboard);
  compositeHID.addDevice(mouse);
  compositeHID.addDevice(gamepad);
  compositeHID.begin();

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

  // Poll PS1/Sega controller every 10ms (100Hz)
  static unsigned long lastPadPoll = 0;
  if (millis() - lastPadPoll >= 10) {
    lastPadPoll = millis();
    int currentPad = pollController();

    if (currentPad != lastPadType) {
      manualWake = false;
      drawStatusScreen(false);
    }

    if (currentPad > 0) {
      // Toggle screen: PS1 (SELECT + TRIANGLE) or Sega (MODE + X)
      if (btnPressed(BTN_SELECT) && btnJustPressed(BTN_TRIANGLE)) {
        toggleScreenManual();
      }

      // Return to Boot Menu: PS1 (SEL+ST+L1+R1) or Sega (ST+MODE+A+C)
      bool exitPsx  = (currentPad == 1 && btnPressed(BTN_SELECT) && btnPressed(BTN_START) && btnPressed(BTN_L1) && btnPressed(BTN_R1));
      bool exitSega = (currentPad == 2 && btnPressed(BTN_SELECT) && btnPressed(BTN_START) && btnPressed(BTN_CROSS) && btnPressed(BTN_SQUARE));
      if (exitPsx || exitSega) {
        returnToBootMenu();
      }

      if (btNow) {
        updateGamepadBle();
      }
    }
  }
  delay(2);
}
