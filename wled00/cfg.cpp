#include "wled.h"
#include <StreamUtils.h>

/*
 * Serializes and parses the cfg.json and wsec.json settings files, stored in internal FS.
 * The structure of the JSON is not to be considered an official API and may change without notice.
 */

#ifndef PIXEL_COUNTS
  #define PIXEL_COUNTS DEFAULT_LED_COUNT
#endif

#ifndef DATA_PINS
  #define DATA_PINS DEFAULT_LED_PIN
#endif

#ifndef LED_TYPES
  #define LED_TYPES DEFAULT_LED_TYPE
#endif

#ifndef DEFAULT_LED_COLOR_ORDER
  #define DEFAULT_LED_COLOR_ORDER COL_ORDER_GRB  //default to GRB
#endif

static constexpr unsigned sumPinsRequired(const unsigned* current, size_t count) {
  return (count > 0) ? (Bus::getNumberOfPins(*current) + sumPinsRequired(current+1,count-1)) : 0;
}

static constexpr bool validatePinsAndTypes(const unsigned* types, unsigned numTypes, unsigned numPins ) {
  // Pins provided < pins required -> always invalid
  // Pins provided = pins required -> always valid
  // Pins provided > pins required -> valid if excess pins are a product of last type pins since it will be repeated
  return (sumPinsRequired(types, numTypes) > numPins) ? false :
          (numPins - sumPinsRequired(types, numTypes)) % Bus::getNumberOfPins(types[numTypes-1]) == 0;
}


//simple macro for ArduinoJSON's or syntax
#define CJSON(a,b) a = b | a

static inline void getStringFromJson(char* dest, const char* src, size_t len) {
  if (src != nullptr) strlcpy(dest, src, len);
}

bool deserializeConfig(JsonObject doc, bool fromFS) {
  bool needsSave = false;
  bool rebootNeeded = doReboot;
  //int rev_major = doc["rev"][0]; // 1
  //int rev_minor = doc["rev"][1]; // 0

  long vid = doc[F("vid")] | build; // note: "vid" can be used to detect an update from older versions but only on first call, it is written to the new VID after buses are initialized

  JsonObject id = doc["id"];
  // legacy behaviour
  if (fromFS) {
    getStringFromJson(hostName, id[F("mdns")], sizeof(hostName));
    if (strlen(hostName) == 0) {
      mDNSenabled = false; // if no host name is set, disable mDNS
      sprintf_P(hostName, PSTR("wled-%.*s"), 6, escapedMac + 6);
      needsSave = true; // we need to re-save config to remove legacy parameter
    }
  }

  getStringFromJson(serverDescription, id["name"], sizeof(serverDescription));
#ifndef WLED_DISABLE_ALEXA
  getStringFromJson(alexaInvocationName, id[F("inv")], sizeof(alexaInvocationName));
#endif
  CJSON(simplifiedUI, id[F("sui")]);

  // doc["nw"] will be missing from JSON POST if supplied password (in ota["psk"]) didn't match and otaLock is enabled (taken care of in wled_server.cpp)
  JsonObject nw = doc["nw"];
  CJSON(mDNSenabled, nw[F("mdns")]);
  getStringFromJson(hostName, nw["name"], sizeof(hostName));
#ifndef WLED_DISABLE_ESPNOW
  CJSON(enableESPNow, nw[F("espnow")]);
  JsonVariant lrem = nw[F("linked_remote")];
  if (!lrem.isNull()) {
    masterRemotes.clear();
    if (lrem.is<JsonArray>()) {
      for (const auto &remote : lrem.as<JsonArray>()) {
        std::array<uint8_t, 6> entry{};
        fillStr2MAC(entry.data(), remote.as<const char*>());
        if (entry[0] != '\0') {
          masterRemotes.push_back(entry);
          DEBUG_PRINTF_P(PSTR("ESP-NOW linked remote: " MACSTR "\n"), MAC2STR(entry.data()));
        } else break; // invalid MAC address
      }
    } else { // legacy support for single MAC address in config
      std::array<uint8_t, 6> entry{};
      fillStr2MAC(entry.data(), lrem.as<const char*>());
      if (entry[0] != '\0') {
        masterRemotes.push_back(entry);
        DEBUG_PRINTF_P(PSTR("ESP-NOW linked remote: " MACSTR "\n"), MAC2STR(entry.data()));
      }
    }
  }
#endif

  size_t n = 0;
  JsonArray nw_ins = nw["ins"];
  if (!nw_ins.isNull()) {
    // as password are stored separately in wsec.json when reading configuration vector resize happens there, but for dynamic config we need to resize if necessary
    if (nw_ins.size() > 1 && nw_ins.size() > multiWiFi.size()) multiWiFi.resize(min(nw_ins.size(), (size_t)WLED_MAX_WIFI_COUNT)); // resize constructs objects while resizing
    for (JsonObject wifi : nw_ins) {
      JsonArray ip = wifi["ip"];
      JsonArray gw = wifi["gw"];
      JsonArray sn = wifi["sn"];
      char ssid[33] = "";
      char pass[65] = "";
      char bssid[13] = "";
      IPAddress nIP = (uint32_t)0U, nGW = (uint32_t)0U, nSN = (uint32_t)0x00FFFFFF; // little endian
      getStringFromJson(ssid, wifi[F("ssid")], sizeof(ssid));
      getStringFromJson(pass, wifi["psk"], sizeof(pass)); // password is not normally present but if it is, use it
      getStringFromJson(bssid, wifi[F("bssid")], sizeof(bssid));
      for (size_t i = 0; i < 4; i++) {
        CJSON(nIP[i], ip[i]);
        CJSON(nGW[i], gw[i]);
        CJSON(nSN[i], sn[i]);
      }
      if (strlen(ssid) > 0) strlcpy(multiWiFi[n].clientSSID, ssid, sizeof(multiWiFi[0].clientSSID)); // this will keep old SSID intact if not present in JSON
      if (strlen(pass) > 0) strlcpy(multiWiFi[n].clientPass, pass, sizeof(multiWiFi[0].clientPass)); // this will keep old password intact if not present in JSON
      if (strlen(bssid) > 0) fillStr2MAC(multiWiFi[n].bssid, bssid);
      multiWiFi[n].staticIP = nIP;
      multiWiFi[n].staticGW = nGW;
      multiWiFi[n].staticSN = nSN;
      if (++n >= WLED_MAX_WIFI_COUNT) break;
    }
  }

  JsonArray dns = nw[F("dns")];
  if (!dns.isNull()) {
    for (size_t i = 0; i < 4; i++) {
      CJSON(dnsAddress[i], dns[i]);
    }
  }

#ifdef WLED_USE_ETHERNET
  uint8_t oldEth = ethernetType;
  JsonObject ethernet = doc[F("eth")];
  CJSON(ethernetType, ethernet["type"]);
  // NOTE: Ethernet configuration takes priority over other use of pins
  if (fromFS) initEthernet();
  else if (oldEth != ethernetType) rebootNeeded = true;
#endif

  // doc["ap"] will be missing from JSON POST if supplied password (in ota["psk"]) didn't match and otaLock is enabled (taken care of in wled_server.cpp)
  JsonObject ap = doc["ap"];
  getStringFromJson(apSSID, ap[F("ssid")], sizeof(apSSID));
  getStringFromJson(apPass, ap["psk"] , sizeof(apPass)); //normally not present due to security
  //int ap_pskl = ap[F("pskl")];
  CJSON(apChannel, ap[F("chan")]);
  if (apChannel > 13 || apChannel < 1) apChannel = 1;
  CJSON(apHide, ap[F("hide")]);
  if (apHide > 1) apHide = 1;
  CJSON(apBehavior, ap[F("behav")]);
  /*
  JsonArray ap_ip = ap["ip"];
  for (unsigned i = 0; i < 4; i++) {
    apIP[i] = ap_ip;
  }
  */

  // doc["wifi"] will be missing from JSON POST if supplied password (in ota["psk"]) didn't match and otaLock is enabled (taken care of in wled_server.cpp)
  JsonObject wifi = doc[F("wifi")];
  noWifiSleep = !(wifi[F("sleep")] | !noWifiSleep); // inverted
  CJSON(force802_3g, wifi[F("phy")]); //force phy mode g?
#ifdef ARDUINO_ARCH_ESP32
  CJSON(txPower, wifi[F("txpwr")]);
  txPower = min(max((int)txPower, (int)WIFI_POWER_2dBm), (int)WIFI_POWER_19_5dBm);
#endif

  // apply WiFi options from above (regardless of fromFS or not)
#ifdef ARDUINO_ARCH_ESP32
  WiFi.setSleep(!noWifiSleep);
  WiFi.setHostname(hostName); // Sets the hostName in the wifi lib; does not necessarily propagate it to the network interface
  #if (ESP_IDF_VERSION > ESP_IDF_VERSION_VAL(4, 4, 4)) && (ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(4, 5, 0))
  set_esp_interface_hostname(ESP_IF_WIFI_STA, hostName); // ensure hostName propagates to network interface for DHCP and mDNS
  #endif
#else
  WiFi.setPhyMode(force802_3g ? WIFI_PHY_MODE_11G : WIFI_PHY_MODE_11N);
  wifi_set_sleep_type((noWifiSleep) ? NONE_SLEEP_T : MODEM_SLEEP_T);
  WiFi.hostname(hostName);
#endif

  JsonObject hw = doc[F("hw")];

  // initialize LED pins and lengths prior to other HW (except for ethernet)
  JsonObject hw_led = hw["led"];

  CJSON(strip.milliAmpsMax, hw_led[F("maxpwr")]); // milliAmps max for strip ABL, 0 means no ABL or PP-ABL
  //Bus::setGlobalAWMode(hw_led[F("rgbwm")] | Bus::getGlobalAWMode());  // legacy global AW mode setting (remove at some point)
  CJSON(strip.correctWB, hw_led["cct"]);
  CJSON(strip.cctFromRgb, hw_led[F("cr")]);
  CJSON(cctICused, hw_led[F("ic")]);
  uint8_t cctBlending = hw_led[F("cb")] | Bus::getCCTBlend();
  Bus::setCCTBlend(cctBlending);
  strip.setTargetFps(hw_led["fps"]); //NOP if 0, default 42 FPS
#if defined(ARDUINO_ARCH_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32C3)
  CJSON(useParallelI2S, hw_led[F("prl")]);
#endif

#ifndef WLED_DISABLE_2D
  // 2D Matrix Settings
  JsonObject matrix = hw_led[F("matrix")];
  if (!matrix.isNull()) {
    strip.isMatrix = true;
    unsigned numPanels = matrix[F("mpc")] | 1;
    numPanels = constrain(numPanels, 1, WLED_MAX_PANELS);
    strip.panel.clear();
    JsonArray panels = matrix[F("panels")];
    unsigned s = 0;
    if (!panels.isNull()) {
      strip.panel.reserve(numPanels);  // pre-allocate default 8x8 panels
      for (JsonObject pnl : panels) {
        WS2812FX::Panel p;
        CJSON(p.bottomStart, pnl["b"]);
        CJSON(p.rightStart,  pnl["r"]);
        CJSON(p.vertical,    pnl["v"]);
        CJSON(p.serpentine,  pnl["s"]);
        CJSON(p.xOffset,     pnl["x"]);
        CJSON(p.yOffset,     pnl["y"]);
        CJSON(p.height,      pnl["h"]);
        CJSON(p.width,       pnl["w"]);
        strip.panel.push_back(p);
        if (++s >= numPanels) break; // max panels reached
      }
    }
    strip.panel.shrink_to_fit();  // release unused memory (just in case)
    // cannot call strip.deserializeLedmap()/strip.setUpMatrix() here due to already locked JSON buffer
    if (!fromFS) doInit |= INIT_2D; // if called at boot (fromFS==true), WLED::beginStrip() will take care of setting up matrix
  }
#endif

  JsonArray ins = hw_led["ins"];
  if (!ins.isNull()) {
    int s = 0;  // bus iterator
    for (JsonObject elm : ins) {
      if (s >= WLED_MAX_BUSSES) break; // only counts physical buses
      uint8_t pins[OUTPUT_MAX_PINS] = {255, 255, 255, 255, 255};
      JsonArray pinArr = elm["pin"];
      if (pinArr.size() == 0) continue;
      //pins[0] = pinArr[0];
      unsigned i = 0;
      for (int p : pinArr) {
        pins[i++] = p;
        if (i >= OUTPUT_MAX_PINS) break; // max pins reached ignore the rest
      }
      uint16_t length = elm["len"] | 1;
      uint8_t colorOrder = (int)elm[F("order")]; // contains white channel swap option in upper nibble
      uint8_t skipFirst = elm[F("skip")];
      uint16_t start = elm["start"] | 0;
      if (length==0 || start + length > MAX_LEDS) continue; // zero length or we reached max. number of LEDs, just stop
      uint8_t ledType = elm["type"] | DEFAULT_LED_TYPE;
      bool reversed = elm["rev"];
      bool refresh = elm["ref"] | false;
      uint16_t freqkHz = elm[F("freq")] | 0;  // will be in kHz for DotStar and Hz for PWM
      uint8_t AWmode = elm[F("rgbwm")] | (Bus::getGlobalAWMode() == AW_GLOBAL_DISABLED ? RGBW_MODE_MANUAL_ONLY : Bus::getGlobalAWMode());
      uint8_t scale = elm[F("bf")] | 100;
      uint8_t maPerLed = elm[F("ledma")] | LED_MILLIAMPS_DEFAULT;
      uint16_t maMax = elm[F("maxpwr")] | 0; // maMax > 0 means per bus PP-ABL is enabled (bus has its own maximum allowable current)
      // To disable brightness limiter we either set output max current to 0 or single LED current to 0
      if (Bus::isPWM(ledType) || Bus::isOnOff(ledType) || Bus::isVirtual(ledType)) { // analog and virtual
        maPerLed = 0;
        maMax = 0;
      }
      ledType |= refresh << 7; // hack bit 7 to indicate strip requires off refresh
      String host = elm[F("text")] | String();
      busConfigs.emplace_back(ledType, pins, start, length, colorOrder, reversed, skipFirst, AWmode, freqkHz, maPerLed, maMax, host, scale);
      doInit |= INIT_BUS;  // finalization done in beginStrip()
      if (!Bus::isVirtual(ledType)) s++; // have as many virtual buses as you want
    }
  } else if (fromFS) {
    //if busses failed to load, add default (fresh install, FS issue, ...)
    BusManager::removeAll();
    busConfigs.clear();

    DEBUG_PRINTLN(F("No busses, init default"));
    constexpr unsigned defDataTypes[] = {LED_TYPES};
    constexpr unsigned defDataPins[]  = {DATA_PINS};
    constexpr unsigned defCounts[]    = {PIXEL_COUNTS};
    constexpr unsigned defNumTypes    = countof(defDataTypes);
    constexpr unsigned defNumPins     = countof(defDataPins);
    constexpr unsigned defNumCounts   = countof(defCounts);

    static_assert(validatePinsAndTypes(defDataTypes, defNumTypes, defNumPins),
                  "The default pin list defined in DATA_PINS does not match the pin requirements for the default buses defined in LED_TYPES");

    unsigned pinsIndex = 0;
    for (unsigned i = 0; i < WLED_MAX_BUSSES; i++) {
      std::vector<uint8_t> defPin;
      // if we have less types than requested outputs and they do not align, use last known type to set current type
      unsigned dataType = defDataTypes[(i < defNumTypes) ? i : defNumTypes -1];
      unsigned busPins = Bus::getNumberOfPins(dataType);

      // if we need more pins than available all outputs have been configured
      if (pinsIndex + busPins > defNumPins) break;

      // Assign all pins first so we can check for conflicts on this bus
      for (unsigned j = 0; j < busPins; j++) defPin.push_back(defDataPins[pinsIndex + j]);
      for (unsigned j = 0; j < busPins; j++) {
        bool validPin = true;
        // When booting without config (1st boot) we need to make sure GPIOs defined for LED output don't clash with hardware
        // i.e. DEBUG (GPIO1), DMX (2), SPI RAM/FLASH (16&17 on ESP32-WROVER/PICO), read/only pins, etc.
        // Pin should not be already allocated, read/only or defined for current bus
        while (PinManager::isPinAllocated(defPin[j]) || !PinManager::isPinOk(defPin[j],true)) {
          if (validPin) {
            DEBUG_PRINTLN(F("Some of the provided pins cannot be used to configure this LED output."));
            defPin[j] = 1; // start with GPIO1 and work upwards
            validPin = false;
          } else if (defPin[j] < WLED_NUM_PINS) {
            defPin[j]++;
          } else {
            DEBUG_PRINTLN(F("No available pins left! Can't configure output."));
            break;
          }
          // is the newly assigned pin already defined or used previously?
          // try next in line until there are no clashes or we run out of pins
          bool clash;
          do {
            clash = false;
            // check for conflicts on current bus
            for (const auto &pin : defPin) {
              if (&pin != &defPin[j] && pin == defPin[j]) {
                clash = true;
                break;
              }
            }
            // We already have a clash on current bus, no point checking next buses
            if (!clash) {
              // check for conflicts in defined pins
              for (const auto &pin : defDataPins) {
                if (pin == defPin[j]) {
                  clash = true;
                  break;
                }
              }
            }
            if (clash) defPin[j]++;
            if (defPin[j] >= WLED_NUM_PINS) break;
          } while (clash);
        }
      }
      pinsIndex += busPins;

      // if we have less counts than pins and they do not align, use last known count to set current count
      unsigned count = defCounts[(i < defNumCounts) ? i : defNumCounts -1];
      unsigned start = 0;
      // analog always has length 1
      if (Bus::isPWM(dataType) || Bus::isOnOff(dataType)) count = 1;
      busConfigs.emplace_back(dataType, static_cast<uint8_t*>(&defPin[0]), start, count, DEFAULT_LED_COLOR_ORDER, false, 0, RGBW_MODE_MANUAL_ONLY, 0);
      doInit |= INIT_BUS;  // finalization done in beginStrip()
    }
  }
  if (hw_led["rev"] && BusManager::getNumBusses()) BusManager::getBus(0)->setReversed(true); //set 0.11 global reversed setting for first bus

  // determine if any (one) of the buses uses HSPI (2-pin digital bus) while at the same time compiled with Ethernet
  bool hspiInUse = false;
#ifdef WLED_USE_ETHERNET
  for (const auto &bus : busConfigs) {
    if (bus.type >= TYPE_2PIN_MIN && bus.type <= TYPE_2PIN_MAX) {
      DEBUG_PRINTLN(F("HSPI in use by bus."));
      hspiInUse = true;
      break;
    }
  }
#endif

  // read color order map configuration
  JsonArray hw_com = hw[F("com")];
  if (!hw_com.isNull()) {
    BusManager::getColorOrderMap().reserve(std::min(hw_com.size(), (size_t)WLED_MAX_COLOR_ORDER_MAPPINGS));
    for (JsonObject entry : hw_com) {
      uint16_t start = entry["start"] | 0;
      uint16_t len = entry["len"] | 0;
      uint8_t colorOrder = (int)entry[F("order")];
      if (!BusManager::getColorOrderMap().add(start, len, colorOrder)) break;
    }
  }

  // read multiple button configuration
  JsonObject btn_obj = hw["btn"];
  CJSON(touchThreshold, btn_obj[F("tt")]);
  bool pull = btn_obj[F("pull")] | (!disablePullUp); // if true, pullup is enabled
  disablePullUp = !pull;
  JsonArray hw_btn_ins = btn_obj["ins"];
  if (!hw_btn_ins.isNull()) {
    // deallocate existing button pins
    for (const auto &button : buttons) PinManager::deallocatePin(button.pin, PinOwner::Button); // does nothing if trying to deallocate a pin with PinOwner != Button
    buttons.clear(); // clear existing buttons
    unsigned s = 0;
    for (JsonObject btn : hw_btn_ins) {
      uint8_t type = btn["type"] | BTN_TYPE_NONE;
      int8_t  pin  = btn["pin"][0] | -1;
      if (pin > -1 && PinManager::allocatePin(pin, false, PinOwner::Button)) {
        #ifdef ARDUINO_ARCH_ESP32
        // ESP32 only: check that analog button pin is a valid ADC gpio
        if ((type == BTN_TYPE_ANALOG) || (type == BTN_TYPE_ANALOG_INVERTED)) {
          if (digitalPinToAnalogChannel(pin) < 0) {
            // not an ADC analog pin
            DEBUG_PRINTF_P(PSTR("PIN ALLOC error: GPIO%d for analog button #%d is not an analog pin!\n"), pin, s);
            PinManager::deallocatePin(pin, PinOwner::Button);
            pin = -1;
            continue;
          } else {
            analogReadResolution(12); // see #4040
          }
        } else if ((type == BTN_TYPE_TOUCH || type == BTN_TYPE_TOUCH_SWITCH)) {
          if (digitalPinToTouchChannel(pin) < 0) {
            // not a touch pin
            DEBUG_PRINTF_P(PSTR("PIN ALLOC error: GPIO%d for touch button #%d is not a touch pin!\n"), pin, s);
            PinManager::deallocatePin(pin, PinOwner::Button);
            pin = -1;
            continue;
          }
          //if touch pin, enable the touch interrupt on ESP32 S2 & S3
          #ifdef SOC_TOUCH_VERSION_2    // ESP32 S2 and S3 have a function to check touch state but need to attach an interrupt to do so
          else touchAttachInterrupt(pin, touchButtonISR, touchThreshold << 4); // threshold on Touch V2 is much higher (1500 is a value given by Espressif example, I measured changes of over 5000)
          #endif
        } else
        #endif
        {
          // regular buttons and switches
          if (disablePullUp) {
            pinMode(pin, INPUT);
          } else {
            #ifdef ARDUINO_ARCH_ESP32
            pinMode(pin, type==BTN_TYPE_PUSH_ACT_HIGH ? INPUT_PULLDOWN : INPUT_PULLUP);
            #else
            pinMode(pin, INPUT_PULLUP);
            #endif
          }
        }
        JsonArray hw_btn_ins_0_macros = btn["macros"];
        uint8_t press       = hw_btn_ins_0_macros[0] | 0;
        uint8_t longPress   = hw_btn_ins_0_macros[1] | 0;
        uint8_t doublePress = hw_btn_ins_0_macros[2] | 0;
        buttons.emplace_back(pin, type, press, longPress, doublePress); // add button to vector
      }
      if (++s >= WLED_MAX_BUTTONS) break; // max buttons reached
    }
  } else if (fromFS) {
    // new install/missing configuration (button 0 has defaults)
    // relies upon only being called once with fromFS == true, which is currently true.
    constexpr uint8_t  defTypes[] = {BTNTYPE};
    constexpr int8_t   defPins[]  = {BTNPIN};
    constexpr unsigned numTypes   = countof(defTypes);
    constexpr unsigned numPins    = countof(defPins);
    // check if the number of pins and types are valid; count of pins must be greater than or equal to types
    static_assert(numTypes <= numPins, "The default button pins defined in BTNPIN do not match the button types defined in BTNTYPE");

    uint8_t type = BTN_TYPE_NONE;
    buttons.clear(); // clear existing buttons (just in case)
    for (size_t s = 0; s < WLED_MAX_BUTTONS && s < numPins; s++) {
      type = defTypes[s < numTypes ? s : numTypes - 1]; // use last known type to set current type if types less than pins
      if (type == BTN_TYPE_NONE || defPins[s] < 0 || !PinManager::allocatePin(defPins[s], false, PinOwner::Button)) {
        continue; // pin not available or invalid, skip configuring this GPIO
      }
      #ifdef ARDUINO_ARCH_ESP32
      // ESP32 only: check that analog button pin is a valid ADC gpio
      if ((type == BTN_TYPE_ANALOG) || (type == BTN_TYPE_ANALOG_INVERTED)) {
        if (digitalPinToAnalogChannel(defPins[s]) < 0) {
          // not an ADC analog pin
          DEBUG_PRINTF_P(PSTR("PIN ALLOC error: GPIO%d for analog button #%d is not an analog pin!\n"), defPins[s], s);
          PinManager::deallocatePin(defPins[s], PinOwner::Button);
          continue;
        } else {
          analogReadResolution(12); // see #4040
        }
      } else if ((type == BTN_TYPE_TOUCH || type == BTN_TYPE_TOUCH_SWITCH)) {
        if (digitalPinToTouchChannel(defPins[s]) < 0) {
          // not a touch pin
          DEBUG_PRINTF_P(PSTR("PIN ALLOC error: GPIO%d for touch button #%d is not a touch pin!\n"), defPins[s], s);
          PinManager::deallocatePin(defPins[s], PinOwner::Button);
          continue;
        }
        //if touch pin, enable the touch interrupt on ESP32 S2 & S3
        #ifdef SOC_TOUCH_VERSION_2    // ESP32 S2 and S3 have a function to check touch state but need to attach an interrupt to do so
        else touchAttachInterrupt(defPins[s], touchButtonISR, touchThreshold << 4); // threshold on Touch V2 is much higher (1500 is a value given by Espressif example, I measured changes of over 5000)
        #endif
      } else
      #endif
      {
        if (disablePullUp) {
          pinMode(defPins[s], INPUT);
        } else {
          #ifdef ARDUINO_ARCH_ESP32
          pinMode(defPins[s], type==BTN_TYPE_PUSH_ACT_HIGH ? INPUT_PULLDOWN : INPUT_PULLUP);
          #else
          pinMode(defPins[s], INPUT_PULLUP);
          #endif
        }
        buttons.emplace_back(defPins[s], type); // add button to vector
      }
    }
    if (buttons.empty()) buttons.emplace_back(-1, BTN_TYPE_NONE); // add disabled button to vector (so we have at least one button)
  }

  CJSON(buttonPublishMqtt, btn_obj["mqtt"]);

#ifndef WLED_DISABLE_INFRARED
  int hw_ir_pin = hw["ir"]["pin"] | -2; // 4
  if (hw_ir_pin > -2) {
    PinManager::deallocatePin(irPin, PinOwner::IR);
    if (PinManager::allocatePin(hw_ir_pin, false, PinOwner::IR)) {
      irPin = hw_ir_pin;
    } else {
      irPin = -1;
    }
  }
  CJSON(irEnabled, hw["ir"]["type"]);
#endif
  CJSON(irApplyToAllSelected, hw["ir"]["sel"]);

  JsonObject relay = hw[F("relay")];

  rlyOpenDrain  = relay[F("odrain")] | rlyOpenDrain;
  int hw_relay_pin = relay["pin"] | -2;
  if (hw_relay_pin > -2) {
    PinManager::deallocatePin(rlyPin, PinOwner::Relay);
    if (PinManager::allocatePin(hw_relay_pin,true, PinOwner::Relay)) {
      rlyPin = hw_relay_pin;
      pinMode(rlyPin, rlyOpenDrain ? OUTPUT_OPEN_DRAIN : OUTPUT);
    } else {
      rlyPin = -1;
    }
  }
  if (relay.containsKey("rev")) {
    rlyMde = !relay["rev"];
  }
  rlyDelay = relay[F("delay")] | rlyDelay;

  CJSON(serialBaud, hw[F("baud")]);
  if (serialBaud < 96 || serialBaud > 15000) serialBaud = 1152;
  updateBaudRate(serialBaud *100);

  int8_t hw_sda_pin = i2c_sda;
  int8_t hw_scl_pin = i2c_scl;
  JsonArray hw_if_i2c = hw["if"][F("i2c-pin")];
  CJSON(hw_sda_pin, hw_if_i2c[0]);
  CJSON(hw_scl_pin, hw_if_i2c[1]);
  PinManagerPinType i2c[2] = { { hw_sda_pin, true }, { hw_scl_pin, true } };
  if (hw_scl_pin >= 0 && hw_sda_pin >= 0 && PinManager::allocateMultiplePins(i2c, 2, PinOwner::HW_I2C)) {
    if (fromFS) {
      i2c_sda = hw_sda_pin;
      i2c_scl = hw_scl_pin;
      Wire.begin((int)hw_sda_pin, (int)hw_scl_pin); // on ESP32 begin() will return false if low-level I2C initialization failed
    } else {
      // no bus re-initialization as usermods do not get any notification (so send reboot request)
      int8_t i2c[2] = { i2c_sda, i2c_scl };
      PinManager::deallocateMultiplePins(i2c, 2, PinOwner::HW_I2C);
      i2c_sda = hw_sda_pin;
      i2c_scl = hw_scl_pin;
      if (!hw_if_i2c.isNull()) rebootNeeded = true;
    }
  } else if (fromFS) {
    // if we couldn't allocate pins, remove them
    i2c_sda = -1;
    i2c_scl = -1;
  }

  int8_t hw_spi_mosi = spi_mosi;
  int8_t hw_spi_sclk = spi_sclk;
  int8_t hw_spi_miso = spi_miso;
  int8_t hw_spi_ssel = spi_ssel;
  JsonArray hw_if_spi = hw["if"][F("spi-pin")];
  CJSON(hw_spi_mosi, hw_if_spi[0]);
  CJSON(hw_spi_sclk, hw_if_spi[1]);
  CJSON(hw_spi_miso, hw_if_spi[2]);
  CJSON(hw_spi_ssel, hw_if_spi[3]);
  PinManagerPinType spi[4] = { { hw_spi_mosi, true }, { hw_spi_miso, false }, { hw_spi_sclk, true }, { hw_spi_ssel, true } };
  PinManager::deallocateMultiplePins(spi, 4, PinOwner::HW_SPI);
  // when using Ethernet Bus will use HSPI for 2-wire LED chips as apparently Ethernet uses VSPI (or at least makes it non-functional)
  // if HSPI is used by bus we can't initialise it so don't bother with it (both are used VSPI & HSPI)
  if (!hspiInUse && hw_spi_mosi >= 0 && hw_spi_sclk >= 0 && hw_spi_miso >= 0 && PinManager::allocateMultiplePins(spi, 4, PinOwner::HW_SPI)) {
    if (fromFS) {
      #ifdef ARDUINO_ARCH_ESP32
      SPI.begin(hw_spi_sclk, hw_spi_miso, hw_spi_mosi, -1);  // SPI global uses VSPI on ESP32 and FSPI on C3, S3 (don't set SS as it will be set by SD card)
      #else
      SPI.begin();  // we can't change SPI pins on ESP8266 (hardwired to sck=14, miso=12, mosi=13)
      #endif
    } else {
      // warning: usermods are not notified of reinitialization
      #ifndef ESP8266
      if (sdCard) SD.end();
      #endif
      SPI.end(); // no harm if called uninitialised
      #ifdef ARDUINO_ARCH_ESP32
      SPI.begin(hw_spi_sclk, hw_spi_miso, hw_spi_mosi, -1);  // SPI global uses VSPI on ESP32 and FSPI on C3, S3 (don't set SS as it will be set by SD card)
      #else
      SPI.begin();  // we can't change SPI pins on ESP8266 (hardwired to sck=14, miso=12, mosi=13)
      #endif
      if (!hw_if_spi.isNull()) rebootNeeded = true;
    }
    spi_mosi = hw_spi_mosi;
    spi_sclk = hw_spi_sclk;
    spi_miso = hw_spi_miso;
    spi_ssel = hw_spi_ssel;
  } else if (fromFS) {
    // if we couldn't allocate pins or we have VSPI/HSPI conflict remove SPI pins
    spi_mosi = -1;
    spi_miso = -1;
    spi_sclk = -1;
    spi_ssel = -1;
  }
#ifndef ESP8266
  bool spiConfigured = !hspiInUse && spi_mosi >= 0 && spi_miso >= 0 && spi_sclk >= 0 && spi_ssel >= 0;
  CJSON(sdCard, hw["if"][F("spi-sd")]);
  sdCard = sdCard && spiConfigured;
  if (sdCard) {
    DEBUG_PRINTLN(F("Starting SD card driver."));
    if (!SD.begin(spi_ssel, SPI)) DEBUG_PRINTLN(F("SD card driver failed."));
    #ifdef WLED_DEBUG
    unsigned cardType = SD.cardType();
    switch (cardType) {
      case CARD_NONE: DEBUG_PRINTLN(F("No SD card present.")); break;
      case CARD_SD:
      case CARD_SDHC:
      case CARD_MMC:  DEBUG_PRINTF_P(PSTR("SD card present: %u\n"), cardType); break;
    }
    #endif
  }
#endif

#if defined(STATUSLED)
  //int hw_status_pin = hw[F("status")]["pin"]; // -1
#endif

  JsonObject light = doc[F("light")];
  CJSON(briMultiplier, light[F("scale-bri")]);
  CJSON(paletteBlend, light[F("pal-mode")]);
  CJSON(strip.autoSegments, light[F("aseg")]);

  CJSON(gammaCorrectVal, light["gc"]["val"]); // default 2.2
  JsonVariant light_gc_bri = light["gc"]["bri"];
  JsonVariant light_gc_col = light["gc"]["col"];
  if (gammaCorrectVal > 1.0f && gammaCorrectVal <= 3.0f) {
    if (vid < 2610240) {
      // legacy format (remove in 0.15.4 or above)
      if (!light_gc_bri.isNull()) gammaCorrectBri = light_gc_bri.as<float>() > 1.0f;
      if (!light_gc_col.isNull()) gammaCorrectCol = light_gc_col.as<float>() > 1.0f;
    } else {
      if (!light_gc_bri.isNull()) gammaCorrectBri = light_gc_bri.as<bool>();
      if (!light_gc_col.isNull()) gammaCorrectCol = light_gc_col.as<bool>();
    }
  } else {
    gammaCorrectBri = false;
    gammaCorrectCol = false;
    gammaCorrectVal = 1.0f;
  }
  NeoGammaWLEDMethod::calcGammaTable(gammaCorrectVal); // fill look-up tables
  gamma32Func = gammaCorrectCol ? NeoGammaWLEDMethod::Correct32 : nullGamma32;

  JsonObject light_tr = light["tr"];
  int tdd = light_tr["dur"] | -1;
  if (tdd >= 0) transitionDelay = transitionDelayDefault = tdd * 100;
  strip.setTransition(transitionDelayDefault);
  CJSON(randomPaletteChangeTime, light_tr[F("rpc")]);
  CJSON(useHarmonicRandomPalette, light_tr[F("hrp")]);

  JsonObject light_nl = light["nl"];
  CJSON(nightlightMode, light_nl["mode"]);
  byte prev = nightlightDelayMinsDefault;
  CJSON(nightlightDelayMinsDefault, light_nl["dur"]);
  if (nightlightDelayMinsDefault != prev) nightlightDelayMins = nightlightDelayMinsDefault;

  CJSON(nightlightTargetBri, light_nl[F("tbri")]);
  CJSON(macroNl, light_nl["macro"]);

  JsonObject def = doc["def"];
  CJSON(bootPreset, def["ps"]);
  CJSON(turnOnAtBoot, def["on"]); // true
  CJSON(briS, def["bri"]); // 128

  JsonObject interfaces = doc["if"];

  JsonObject if_sync = interfaces["sync"];
  uint16_t port = udpPort;
  CJSON(port, if_sync[F("port0")]); // 21324
  if (port > 1024 && port != ntpLocalPort && port != udpRgbPort) {
    udpPort = port;
    if (!fromFS) doInit |= INIT_UDP;
  }
  port = udpPort2;
  CJSON(port, if_sync[F("port1")]); // 65506
  if (port > 1024 && port != ntpLocalPort && port != udpRgbPort && port != udpPort) {
    udpPort2 = port;
    if (!fromFS) doInit |= INIT_UDP;
  }

#ifndef WLED_DISABLE_ESPNOW
  CJSON(useESPNowSync, if_sync[F("espnow")]);
#endif

  JsonObject if_sync_recv = if_sync[F("recv")];
  CJSON(receiveNotificationBrightness, if_sync_recv["bri"]);
  CJSON(receiveNotificationColor, if_sync_recv["col"]);
  CJSON(receiveNotificationEffects, if_sync_recv["fx"]);
  CJSON(receiveNotificationPalette, if_sync_recv["pal"]);
  CJSON(receiveGroups, if_sync_recv["grp"]);
  CJSON(receiveSegmentOptions, if_sync_recv["seg"]);
  CJSON(receiveSegmentBounds, if_sync_recv["sb"]);
  CJSON(receiveApplyToAllSelected, if_sync_recv["all"]);

  JsonObject if_sync_send = if_sync[F("send")];
  CJSON(sendNotifications, if_sync_send["en"]);
  sendNotificationsRT = sendNotifications;
  CJSON(notifyDirect, if_sync_send[F("dir")]);
  CJSON(notifyButton, if_sync_send["btn"]);
  CJSON(notifyAlexa, if_sync_send["va"]);
  CJSON(notifyHue, if_sync_send["hue"]);
  CJSON(notifyMQTT, if_sync_send["mqtt"]);
  CJSON(syncGroups, if_sync_send["grp"]);
  if (if_sync_send[F("twice")]) udpNumRetries = 1; // import setting from 0.13 and earlier
  CJSON(udpNumRetries, if_sync_send["ret"]);

  JsonObject if_nodes = interfaces["nodes"];
  CJSON(nodeListEnabled, if_nodes[F("list")]);
  CJSON(nodeBroadcastEnabled, if_nodes[F("bcast")]);

  JsonObject if_live = interfaces["live"];
  CJSON(receiveDirect, if_live["en"]);  // UDP/Hyperion realtime
  CJSON(useMainSegmentOnly, if_live[F("mso")]);
  CJSON(realtimeRespectLedMaps, if_live[F("rlm")]);
#ifndef WLED_USE_DDP_ONLY
  port = e131Port;
  CJSON(port, if_live["port"]); // 5568
  // cycle random ports until unused is found
  while (port < 1025 || port == ntpLocalPort || port == udpRgbPort || port == udpPort || port == udpPort2 || port == DDP_DEFAULT_PORT) port = hw_random16(1025, 65535);
  if (port != e131Port) {
    e131Port = port;
    if (!fromFS) doInit |= INIT_UDP;
  }
  CJSON(e131Multicast, if_live[F("mc")]);
#endif

  JsonObject if_live_dmx = if_live["dmx"];
  CJSON(e131SkipOutOfSequence, if_live_dmx[F("seqskip")]);
  CJSON(DMXAddress, if_live_dmx[F("addr")]);
  if (!DMXAddress || DMXAddress > 510) DMXAddress = 1;
#ifndef WLED_USE_DDP_ONLY
  CJSON(e131Universe, if_live_dmx[F("uni")]);
  CJSON(DMXSegmentSpacing, if_live_dmx[F("dss")]);
  if (DMXSegmentSpacing > 150) DMXSegmentSpacing = 0;
  CJSON(e131Priority, if_live_dmx[F("e131prio")]);
  if (e131Priority > 200) e131Priority = 200;
  CJSON(DMXMode, if_live_dmx["mode"]);
#endif

  tdd = if_live[F("timeout")] | -1;
  if (tdd >= 0) realtimeTimeoutMs = tdd * 100;
  CJSON(arlsForceMaxBri, if_live[F("maxbri")]);
  CJSON(arlsDisableGammaCorrection, if_live[F("no-gc")]); // false
  CJSON(arlsOffset, if_live[F("offset")]); // 0

#ifndef WLED_DISABLE_ALEXA
  CJSON(alexaEnabled, interfaces["va"][F("alexa")]); // false
  CJSON(macroAlexaOn, interfaces["va"]["macros"][0]);
  CJSON(macroAlexaOff, interfaces["va"]["macros"][1]);
  CJSON(alexaNumPresets, interfaces["va"]["p"]);
#endif

#ifndef WLED_DISABLE_MQTT
  JsonObject if_mqtt = interfaces["mqtt"];
  CJSON(mqttEnabled, if_mqtt["en"]);
  getStringFromJson(mqttServer, if_mqtt[F("broker")], sizeof(mqttServer));
  CJSON(mqttPort, if_mqtt["port"]); // 1883
  getStringFromJson(mqttUser, if_mqtt[F("user")], sizeof(mqttUser));
  getStringFromJson(mqttPass, if_mqtt["psk"], sizeof(mqttPass)); //normally not present due to security
  getStringFromJson(mqttClientID, if_mqtt[F("cid")], sizeof(mqttClientID));
  if (mqttClientID[0] == 0) sprintf_P(mqttClientID, PSTR("WLED-%.*s"), 6, escapedMac + 6);
  getStringFromJson(mqttDeviceTopic, if_mqtt[F("topics")][F("device")], sizeof(mqttDeviceTopic)); // "wled/test"
  if (mqttDeviceTopic[0] == 0) sprintf_P(mqttDeviceTopic, PSTR("wled/%.*s"), 6, escapedMac + 6);
  getStringFromJson(mqttGroupTopic, if_mqtt[F("topics")][F("group")], sizeof(mqttGroupTopic)); // ""
  CJSON(retainMqttMsg, if_mqtt[F("rtn")]);
#endif

#ifndef WLED_DISABLE_HUESYNC
  JsonObject if_hue = interfaces["hue"];
  CJSON(huePollingEnabled, if_hue["en"]);
  CJSON(huePollLightId, if_hue["id"]);
  tdd = if_hue[F("iv")] | -1;
  if (tdd >= 2) huePollIntervalMs = tdd * 100;

  JsonObject if_hue_recv = if_hue["recv"];
  CJSON(hueApplyOnOff, if_hue_recv["on"]);
  CJSON(hueApplyBri, if_hue_recv["bri"]);
  CJSON(hueApplyColor, if_hue_recv["col"]);

  JsonArray if_hue_ip = if_hue["ip"];

  for (unsigned i = 0; i < 4; i++)
    CJSON(hueIP[i], if_hue_ip[i]);
#endif

  JsonObject if_ntp = interfaces[F("ntp")];
  CJSON(ntpEnabled, if_ntp["en"]);
  getStringFromJson(ntpServerName, if_ntp[F("host")], sizeof(ntpServerName)); // "1.wled.pool.ntp.org"
  CJSON(ntpPreferDHCP, if_ntp[F("dhcp")]);
  CJSON(currentTimezone, if_ntp[F("tz")]);
  CJSON(utcOffsetSecs, if_ntp[F("offset")]);
  CJSON(useAMPM, if_ntp[F("ampm")]);
  CJSON(longitude, if_ntp[F("ln")]);
  CJSON(latitude, if_ntp[F("lt")]);

  JsonObject ol = doc[F("ol")];
  CJSON(overlayCurrent ,ol[F("clock")]); // 0
  CJSON(countdownMode, ol[F("cntdwn")]);

  CJSON(overlayMin, ol["min"]);
  CJSON(overlayMax, ol[F("max")]);
  CJSON(analogClock12pixel, ol[F("o12pix")]);
  CJSON(analogClock5MinuteMarks, ol[F("o5m")]);
  CJSON(analogClockSecondsTrail, ol[F("osec")]);
  CJSON(analogClockSolidBlack, ol[F("osb")]);

  //timed macro rules
  JsonObject tm = doc[F("timers")];
  JsonObject cntdwn = tm[F("cntdwn")];
  JsonArray cntdwn_goal = cntdwn[F("goal")];
  CJSON(countdownYear,  cntdwn_goal[0]);
  CJSON(countdownMonth, cntdwn_goal[1]);
  CJSON(countdownDay,   cntdwn_goal[2]);
  CJSON(countdownHour,  cntdwn_goal[3]);
  CJSON(countdownMin,   cntdwn_goal[4]);
  CJSON(countdownSec,   cntdwn_goal[5]);
  CJSON(macroCountdown, cntdwn["macro"]);
  setCountdown();

  JsonArray timersArray = tm["ins"];
  if (!timersArray.isNull()) {
    clearTimers();
    bool legacySunriseLoaded = false;  // migration flag: pre 16.0 used hour=255 for both sunrise & sunset (type determined by array position)
    for (JsonObject timer : timersArray) {
      uint8_t p = timer[F("macro")] | 0;
      uint8_t h = timer[F("hour")] | 0;
      // legacy migration: first occurrence = sunrise, second occurrence = sunset
      if (vid <= 2607050 && h == 255) {
        if (legacySunriseLoaded) {
          h = TH_SUNSET;   // second "255" entry is actually sunset
        } else {
          legacySunriseLoaded = true;
        }
      }
      int8_t m = timer["min"] | 0;
      // if macro is unset ignore timer
      if (p == 0 && h == 0 && m == 0) continue;
      uint8_t dow = timer["dow"] | 127;
      uint8_t wd = (dow << 1) | ((timer["en"] | 0) ? 1 : 0);
      uint8_t ms = 1, me = 12, ds = 1, de = 31;
      JsonObject start = timer[F("start")];
      if (!start.isNull()) {
        ms = start[F("mon")] | 1;
        ds = start[F("day")] | 1;
      }
      JsonObject end = timer["end"];
      if (!end.isNull()) {
        me = end[F("mon")] | 12;
        de = end[F("day")] | 31;
      }
      addTimer(p, h, m, wd, ms, me, ds, de);
    }
  }

  // doc["ota"] will be missing from JSON POST if supplied password (in ota["psk"]) didn't match (taken care of in wled_server.cpp)
  // ota["psk"] and ota["pwd"] are not normally present in JSON (ota["psk"] being unlock password, and ota["pwd"] being password to store)
  JsonObject ota = doc["ota"];
  CJSON(otaLock, ota[F("lock")]);
  CJSON(wifiLock, ota[F("lock-wifi")]);
#ifdef WLED_ENABLE_AOTA
  CJSON(aOtaEnabled, ota[F("aota")]);
#endif
  getStringFromJson(otaPass, ota[F("pwd")], sizeof(otaPass)); //normally not present due to security
  CJSON(otaSameSubnet, ota[F("same-subnet")]);

#ifdef WLED_ENABLE_DMX
  JsonObject dmx = doc["dmx"];
  CJSON(DMXChannels, dmx[F("chan")]);
  CJSON(DMXGap,dmx[F("gap")]);
  CJSON(DMXStart, dmx["start"]);
  CJSON(DMXStartLED,dmx[F("start-led")]);

  JsonArray dmx_fixmap = dmx[F("fixmap")];
  for (int i = 0; i < dmx_fixmap.size(); i++) {
    if (i > 14) break;
    CJSON(DMXFixtureMap[i],dmx_fixmap[i]);
  }

  CJSON(e131ProxyUniverse, dmx[F("e131proxy")]);
#endif

  DEBUG_PRINTLN(F("Starting usermod config."));
  JsonObject usermods_settings = doc["um"];
  if (!usermods_settings.isNull()) {
    needsSave |= !UsermodManager::readFromConfig(usermods_settings);
  }

  if (fromFS) return needsSave;
  // if from /json/cfg
  doReboot = doc[F("rb")] | rebootNeeded;
  if (doInit & INIT_BUS) return false; // no save needed, will do after bus init in wled.cpp loop
  return (doc["sv"] | true);
}


static const char s_cfg_json[] PROGMEM = "/cfg.json";

bool deserializeConfigFromFS() {
  deserializeConfigSec();

  if (!requestJSONBufferLock(1)) return false;

  DEBUG_PRINTLN(F("Reading settings from /cfg.json..."));

  readJSONFromFile(s_cfg_json, pDoc);
  if (pDoc->overflowed()) pDoc->clear(); // partial content (too many elemnets!), clear and start from scratch

  // NOTE: This routine deserializes *and* applies the configuration
  //       Therefore, must also initialize ethernet from this function
  JsonObject root = pDoc->as<JsonObject>();
  bool needsSave = deserializeConfig(root, true);
  releaseJSONBufferLock();

  return needsSave;
}

void serializeConfig() {
  serializeConfigSec();

  DEBUG_PRINTLN(F("Writing settings to /cfg.json..."));

  if (!requestJSONBufferLock(2)) return;

  JsonObject root = pDoc->to<JsonObject>();

  JsonArray rev = root.createNestedArray("rev");
  rev.add(1); //major settings revision
  rev.add(0); //minor settings revision

  root[F("vid")] = build;

  JsonObject id = root.createNestedObject("id");
  id["name"] = serverDescription;
#ifndef WLED_DISABLE_ALEXA
  id[F("inv")] = alexaInvocationName;
#endif
  id[F("sui")] = simplifiedUI;

  JsonObject nw = root.createNestedObject("nw");
  nw["name"] = hostName;
  nw[F("mdns")] = mDNSenabled;
#ifndef WLED_DISABLE_ESPNOW
  nw[F("espnow")] = enableESPNow;
  char linked_remote[13];
  JsonArray lrem = nw.createNestedArray(F("linked_remote"));
  for (const auto &remote : masterRemotes) {
    fillMAC2Str(linked_remote, remote.data());
    lrem.add(linked_remote);
  }
#endif

  JsonArray nw_ins = nw.createNestedArray("ins");
  for (size_t n = 0; n < multiWiFi.size(); n++) {
    JsonObject wifi = nw_ins.createNestedObject();
    wifi[F("ssid")] = multiWiFi[n].clientSSID;
    wifi[F("pskl")] = strlen(multiWiFi[n].clientPass);
    char bssid[13];
    fillMAC2Str(bssid, multiWiFi[n].bssid);
    wifi[F("bssid")] = bssid;
    JsonArray wifi_ip = wifi.createNestedArray("ip");
    JsonArray wifi_gw = wifi.createNestedArray("gw");
    JsonArray wifi_sn = wifi.createNestedArray("sn");
    for (size_t i = 0; i < 4; i++) {
      wifi_ip.add(multiWiFi[n].staticIP[i]);
      wifi_gw.add(multiWiFi[n].staticGW[i]);
      wifi_sn.add(multiWiFi[n].staticSN[i]);
    }
  }

  JsonArray dns = nw.createNestedArray(F("dns"));
  for (size_t i = 0; i < 4; i++) {
    dns.add(dnsAddress[i]);
  }

  JsonObject ap = root.createNestedObject("ap");
  ap[F("ssid")] = apSSID;
  ap[F("pskl")] = strlen(apPass);
  ap[F("chan")] = apChannel;
  ap[F("hide")] = apHide;
  ap[F("behav")] = apBehavior;

  JsonArray ap_ip = ap.createNestedArray("ip");
  ap_ip.add(4);
  ap_ip.add(3);
  ap_ip.add(2);
  ap_ip.add(1);

  JsonObject wifi = root.createNestedObject(F("wifi"));
  wifi[F("sleep")] = !noWifiSleep;
  wifi[F("phy")] = force802_3g;
#ifdef ARDUINO_ARCH_ESP32
  wifi[F("txpwr")] = txPower;
#endif

#ifdef WLED_USE_ETHERNET
  JsonObject ethernet = root.createNestedObject("eth");
  ethernet["type"] = ethernetType;
  if (ethernetType != WLED_ETH_NONE && ethernetType < WLED_NUM_ETH_TYPES) {
    JsonArray pins = ethernet.createNestedArray("pin");
    for (unsigned p=0; p<WLED_ETH_RSVD_PINS_COUNT; p++) pins.add(esp32_nonconfigurable_ethernet_pins[p].pin);
    if (ethernetBoards[ethernetType].eth_power>=0)     pins.add(ethernetBoards[ethernetType].eth_power);
    if (ethernetBoards[ethernetType].eth_mdc>=0)       pins.add(ethernetBoards[ethernetType].eth_mdc);
    if (ethernetBoards[ethernetType].eth_mdio>=0)      pins.add(ethernetBoards[ethernetType].eth_mdio);
    switch (ethernetBoards[ethernetType].eth_clk_mode) {
      case ETH_CLOCK_GPIO0_IN:
      case ETH_CLOCK_GPIO0_OUT:
        pins.add(0);
        break;
      case ETH_CLOCK_GPIO16_OUT:
        pins.add(16);
        break;
      case ETH_CLOCK_GPIO17_OUT:
        pins.add(17);
        break;
    }
  }
#endif

  JsonObject hw = root.createNestedObject(F("hw"));

  JsonObject hw_led = hw.createNestedObject("led");
  hw_led[F("total")] = strip.getLengthTotal(); //provided for compatibility on downgrade and per-output ABL
  hw_led[F("maxpwr")] = strip.milliAmpsMax;
  hw_led["cct"] = strip.correctWB;
  hw_led[F("cr")] = strip.cctFromRgb;
  hw_led[F("ic")] = cctICused;
  hw_led[F("cb")] = Bus::getCCTBlend();
  hw_led["fps"] = strip.getTargetFps();
  //hw_led[F("rgbwm")] = Bus::getGlobalAWMode(); // global auto white mode override (deprecated and removed from configuration)
#if defined(ARDUINO_ARCH_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32C3)
  hw_led[F("prl")] = BusManager::hasParallelOutput();
#endif

#ifndef WLED_DISABLE_2D
  // 2D Matrix Settings
  if (strip.isMatrix) {
    JsonObject matrix = hw_led.createNestedObject(F("matrix"));
    matrix[F("mpc")] = strip.panel.size();
    JsonArray panels = matrix.createNestedArray(F("panels"));
    for (size_t i = 0; i < strip.panel.size(); i++) {
      JsonObject pnl = panels.createNestedObject();
      pnl["b"] = strip.panel[i].bottomStart;
      pnl["r"] = strip.panel[i].rightStart;
      pnl["v"] = strip.panel[i].vertical;
      pnl["s"] = strip.panel[i].serpentine;
      pnl["x"] = strip.panel[i].xOffset;
      pnl["y"] = strip.panel[i].yOffset;
      pnl["h"] = strip.panel[i].height;
      pnl["w"] = strip.panel[i].width;
    }
  }
#endif

  JsonArray hw_led_ins = hw_led.createNestedArray("ins");

  size_t s = 0;
  for (const auto &bus : BusManager::busses) {
    DEBUG_PRINTF_P(PSTR("Cfg: Saving bus #%u\n"), s++);
    if (!bus->isOk()) break;
    DEBUG_PRINTF_P(PSTR("  (%d-%d, type:%d, CO:%d, rev:%d, skip:%d, AW:%d kHz:%d, mA:%d/%d)\n"),
      (int)bus->getStart(), (int)(bus->getStart()+bus->getLength()),
      (int)(bus->getType() & 0x7F),
      (int)bus->getColorOrder(),
      (int)bus->isReversed(),
      (int)bus->skippedLeds(),
      (int)bus->getAutoWhiteMode(),
      (int)bus->getFrequency(),
      (int)bus->getLEDCurrent(), (int)bus->getMaxCurrent()
    );
    JsonObject ins = hw_led_ins.createNestedObject();
    ins["start"]   = bus->getStart();
    ins["len"]     = bus->getLength();
    JsonArray ins_pin = ins.createNestedArray("pin");
    uint8_t nPins  = bus->getPins();
    uint8_t pins[nPins]; bus->getPins(pins);
    for (int i = 0; i < nPins; i++) ins_pin.add(pins[i]); // may add more than OUTPUT_MAX_PINS but that's ok (ignored on load), needed for UM pin checking
    ins[F("order")]  = bus->getColorOrder();
    ins["rev"]       = bus->isReversed();
    ins[F("skip")]   = bus->skippedLeds();
    ins["type"]      = bus->getType() & 0x7F;
    ins["ref"]       = bus->isOffRefreshRequired();
    ins[F("rgbwm")]  = bus->getAutoWhiteMode();
    ins[F("bf")]     = bus->getBrightnessFactor();
    ins[F("freq")]   = bus->getFrequency();
    ins[F("maxpwr")] = bus->getMaxCurrent();
    ins[F("ledma")]  = bus->getLEDCurrent();
    ins[F("text")]   = bus->getCustomText();
  }

  JsonArray hw_com = hw.createNestedArray(F("com"));
  const ColorOrderMap& com = BusManager::getColorOrderMap();
  for (s = 0; s < com.count(); s++) {
    const ColorOrderMapEntry *entry = com.get(s);
    if (!entry || !entry->len) break;
    JsonObject co = hw_com.createNestedObject();
    co["start"] = entry->start;
    co["len"] = entry->len;
    co[F("order")] = entry->colorOrder;
  }

  // button(s)
  JsonObject hw_btn = hw.createNestedObject("btn");
  hw_btn["max"] = WLED_MAX_BUTTONS; // just information about max number of buttons (not actually used)
  hw_btn[F("pull")] = !disablePullUp;
  JsonArray hw_btn_ins = hw_btn.createNestedArray("ins");

  // configuration for all buttons
  for (const auto &button : buttons) {
    JsonObject hw_btn_ins_0 = hw_btn_ins.createNestedObject();
    hw_btn_ins_0["type"] = button.type;
    JsonArray hw_btn_ins_0_pin = hw_btn_ins_0.createNestedArray("pin");
    hw_btn_ins_0_pin.add(button.pin);
    JsonArray hw_btn_ins_0_macros = hw_btn_ins_0.createNestedArray("macros");
    hw_btn_ins_0_macros.add(button.macroButton);
    hw_btn_ins_0_macros.add(button.macroLongPress);
    hw_btn_ins_0_macros.add(button.macroDoublePress);
  }

  hw_btn[F("tt")] = touchThreshold;
  hw_btn["mqtt"] = buttonPublishMqtt;

  JsonObject hw_ir = hw.createNestedObject("ir");
#ifndef WLED_DISABLE_INFRARED
  hw_ir["pin"] = irPin;
  hw_ir["type"] = irEnabled;  // the byte 'irEnabled' does contain the IR-Remote Type ( 0=disabled )
#endif
  hw_ir["sel"] = irApplyToAllSelected;

  JsonObject hw_relay = hw.createNestedObject(F("relay"));
  hw_relay["pin"] = rlyPin;
  hw_relay["rev"] = !rlyMde;
  hw_relay[F("odrain")] = rlyOpenDrain;
  hw_relay[F("delay")] = rlyDelay;

  hw[F("baud")] = serialBaud;

  JsonObject hw_if = hw.createNestedObject("if");
  JsonArray hw_if_i2c = hw_if.createNestedArray(F("i2c-pin"));
  hw_if_i2c.add(i2c_sda);
  hw_if_i2c.add(i2c_scl);
  JsonArray hw_if_spi = hw_if.createNestedArray(F("spi-pin"));
  hw_if_spi.add(spi_mosi);
  hw_if_spi.add(spi_sclk);
  hw_if_spi.add(spi_miso);
  hw_if_spi.add(spi_ssel);
#ifndef ESP8266
  hw_if[F("spi-sd")] = sdCard;
#endif

#if defined(STATUSLED)
  //JsonObject hw_status = hw.createNestedObject("status");
  //hw_status["gpio"] = STATUSLED;  // do not use "pin" as it will prevent use of it in usermods or other HW
#endif

  JsonObject light = root.createNestedObject(F("light"));
  light[F("scale-bri")] = briMultiplier;
  light[F("pal-mode")] = paletteBlend;
  light[F("aseg")] = strip.autoSegments;

  JsonObject light_gc = light.createNestedObject("gc");
  light_gc["bri"] = gammaCorrectBri;
  light_gc["col"] = gammaCorrectCol;
  light_gc["val"] = gammaCorrectVal;

  JsonObject light_tr = light.createNestedObject("tr");
  light_tr["dur"] = transitionDelayDefault / 100;
  light_tr[F("rpc")] = randomPaletteChangeTime;
  light_tr[F("hrp")] = useHarmonicRandomPalette;

  JsonObject light_nl = light.createNestedObject("nl");
  light_nl["mode"] = nightlightMode;
  light_nl["dur"] = nightlightDelayMinsDefault;
  light_nl[F("tbri")] = nightlightTargetBri;
  light_nl["macro"] = macroNl;

  JsonObject def = root.createNestedObject("def");
  def["ps"] = bootPreset;
  def["on"] = turnOnAtBoot;
  def["bri"] = briS;

  JsonObject interfaces = root.createNestedObject("if");

  JsonObject if_sync = interfaces.createNestedObject("sync");
  if_sync[F("port0")] = udpPort;
  if_sync[F("port1")] = udpPort2;

#ifndef WLED_DISABLE_ESPNOW
  if_sync[F("espnow")] = useESPNowSync;
#endif

  JsonObject if_sync_recv = if_sync.createNestedObject(F("recv"));
  if_sync_recv["bri"] = receiveNotificationBrightness;
  if_sync_recv["col"] = receiveNotificationColor;
  if_sync_recv["fx"]  = receiveNotificationEffects;
  if_sync_recv["pal"] = receiveNotificationPalette;
  if_sync_recv["grp"] = receiveGroups;
  if_sync_recv["seg"] = receiveSegmentOptions;
  if_sync_recv["sb"]  = receiveSegmentBounds;

  JsonObject if_sync_send = if_sync.createNestedObject(F("send"));
  if_sync_send["en"] = sendNotifications;
  if_sync_send[F("dir")] = notifyDirect;
  if_sync_send["btn"] = notifyButton;
  if_sync_send["va"] = notifyAlexa;
  if_sync_send["hue"] = notifyHue;
  if_sync_send["mqtt"] = notifyMQTT;
  if_sync_send["grp"] = syncGroups;
  if_sync_send["ret"] = udpNumRetries;

  JsonObject if_nodes = interfaces.createNestedObject("nodes");
  if_nodes[F("list")] = nodeListEnabled;
  if_nodes[F("bcast")] = nodeBroadcastEnabled;

  JsonObject if_live = interfaces.createNestedObject("live");
  if_live["en"] = receiveDirect; // UDP/Hyperion realtime
  if_live[F("mso")] = useMainSegmentOnly;
  if_live[F("rlm")] = realtimeRespectLedMaps;
#ifndef WLED_USE_DDP_ONLY
  if_live["port"] = e131Port;
  if_live[F("mc")] = e131Multicast;
#endif

  JsonObject if_live_dmx = if_live.createNestedObject("dmx");
  if_live_dmx[F("seqskip")] = e131SkipOutOfSequence;
  if_live_dmx[F("addr")] = DMXAddress;
#ifndef WLED_USE_DDP_ONLY
  if_live_dmx[F("uni")] = e131Universe;
  if_live_dmx[F("e131prio")] = e131Priority;
  if_live_dmx[F("dss")] = DMXSegmentSpacing;
  if_live_dmx["mode"] = DMXMode;
#endif

  if_live[F("timeout")] = realtimeTimeoutMs / 100;
  if_live[F("maxbri")] = arlsForceMaxBri;
  if_live[F("no-gc")] = arlsDisableGammaCorrection;
  if_live[F("offset")] = arlsOffset;

#ifndef WLED_DISABLE_ALEXA
  JsonObject if_va = interfaces.createNestedObject("va");
  if_va[F("alexa")] = alexaEnabled;

  JsonArray if_va_macros = if_va.createNestedArray("macros");
  if_va_macros.add(macroAlexaOn);
  if_va_macros.add(macroAlexaOff);

  if_va["p"] = alexaNumPresets;
#endif

#ifndef WLED_DISABLE_MQTT
  JsonObject if_mqtt = interfaces.createNestedObject("mqtt");
  if_mqtt["en"] = mqttEnabled;
  if_mqtt[F("broker")] = mqttServer;
  if_mqtt["port"] = mqttPort;
  if_mqtt[F("user")] = mqttUser;
  if_mqtt[F("pskl")] = strlen(mqttPass);
  if_mqtt[F("cid")] = mqttClientID;
  if_mqtt[F("rtn")] = retainMqttMsg;

  JsonObject if_mqtt_topics = if_mqtt.createNestedObject(F("topics"));
  if_mqtt_topics[F("device")] = mqttDeviceTopic;
  if_mqtt_topics[F("group")] = mqttGroupTopic;
#endif

#ifndef WLED_DISABLE_HUESYNC
  JsonObject if_hue = interfaces.createNestedObject("hue");
  if_hue["en"] = huePollingEnabled;
  if_hue["id"] = huePollLightId;
  if_hue[F("iv")] = huePollIntervalMs / 100;

  JsonObject if_hue_recv = if_hue.createNestedObject(F("recv"));
  if_hue_recv["on"] = hueApplyOnOff;
  if_hue_recv["bri"] = hueApplyBri;
  if_hue_recv["col"] = hueApplyColor;

  JsonArray if_hue_ip = if_hue.createNestedArray("ip");
  for (unsigned i = 0; i < 4; i++) {
    if_hue_ip.add(hueIP[i]);
  }
#endif

  JsonObject if_ntp = interfaces.createNestedObject("ntp");
  if_ntp["en"] = ntpEnabled;
  if_ntp[F("host")] = ntpServerName;
  if_ntp[F("dhcp")] = ntpPreferDHCP;
  if_ntp[F("tz")] = currentTimezone;
  if_ntp[F("offset")] = utcOffsetSecs;
  if_ntp[F("ampm")] = useAMPM;
  if_ntp[F("ln")] = longitude;
  if_ntp[F("lt")] = latitude;

  JsonObject ol = root.createNestedObject("ol");
  ol[F("clock")] = overlayCurrent;
  ol[F("cntdwn")] = countdownMode;

  ol["min"] = overlayMin;
  ol[F("max")] = overlayMax;
  ol[F("o12pix")] = analogClock12pixel;
  ol[F("o5m")] = analogClock5MinuteMarks;
  ol[F("osec")] = analogClockSecondsTrail;
  ol[F("osb")] = analogClockSolidBlack;

  JsonObject timers_obj = root.createNestedObject(F("timers"));

  JsonObject cntdwn = timers_obj.createNestedObject(F("cntdwn"));
  JsonArray goal = cntdwn.createNestedArray(F("goal"));
  goal.add(countdownYear); goal.add(countdownMonth); goal.add(countdownDay);
  goal.add(countdownHour); goal.add(countdownMin); goal.add(countdownSec);
  cntdwn["macro"] = macroCountdown;

  JsonArray timers_ins = timers_obj.createNestedArray("ins");
  for (const Timer& t : timers) {
    if (t.preset == 0) continue;
    JsonObject ti = timers_ins.createNestedObject();
    ti["en"] = t.isEnabled() ? 1 : 0;
    ti[F("hour")] = t.hour;
    ti["min"] = t.minute;
    ti[F("macro")] = t.preset;
    ti["dow"] = t.weekdays >> 1;
    JsonObject start = ti.createNestedObject(F("start"));
    start[F("mon")] = t.monthStart;
    start[F("day")] = t.dayStart;
    JsonObject end = ti.createNestedObject("end");
    end[F("mon")] = t.monthEnd;
    end[F("day")] = t.dayEnd;
  }

  JsonObject ota = root.createNestedObject("ota");
  ota[F("lock")] = otaLock;
  ota[F("lock-wifi")] = wifiLock;
  ota[F("pskl")] = strlen(otaPass);
#ifdef WLED_ENABLE_AOTA
  ota[F("aota")] = aOtaEnabled;
#endif
  ota[F("same-subnet")] = otaSameSubnet;

#ifdef WLED_ENABLE_DMX
  JsonObject dmx = root.createNestedObject("dmx");
  dmx[F("chan")] = DMXChannels;
  dmx[F("gap")] = DMXGap;
  dmx["start"] = DMXStart;
  dmx[F("start-led")] = DMXStartLED;

  JsonArray dmx_fixmap = dmx.createNestedArray(F("fixmap"));
  for (unsigned i = 0; i < 15; i++) {
    dmx_fixmap.add(DMXFixtureMap[i]);
  }

  dmx[F("e131proxy")] = e131ProxyUniverse;
#endif

  JsonObject usermods_settings = root.createNestedObject("um");
  UsermodManager::addToConfig(usermods_settings);

  File f = WLED_FS.open(FPSTR(s_cfg_json), "w");
  if (f) {
    WriteBufferingStream bufferedFile(f, 256);
    serializeJson(root, bufferedFile);
    bufferedFile.flush();
    f.close();
  }
  releaseJSONBufferLock();

  doSerializeConfig = false;
}


static const char s_wsec_json[] PROGMEM = "/wsec.json";

//settings in /wsec.json, not accessible via webserver, for passwords and tokens
bool deserializeConfigSec() {
  DEBUG_PRINTLN(F("Reading settings from /wsec.json..."));

  if (!requestJSONBufferLock(3)) return false;

  bool success = readJSONFromFile(s_wsec_json, pDoc);
  if (!success || pDoc->overflowed()) { // reject if overflowed (noMemory)
    releaseJSONBufferLock();
    return false;
  }

  JsonObject root = pDoc->as<JsonObject>();

  size_t n = 0;
  JsonArray nw_ins = root["nw"]["ins"];
  if (!nw_ins.isNull()) {
    if (nw_ins.size() > 1 && nw_ins.size() > multiWiFi.size()) multiWiFi.resize(nw_ins.size()); // resize constructs objects while resizing
    for (JsonObject wifi : nw_ins) {
      char pw[65] = "";
      getStringFromJson(pw, wifi["psk"], sizeof(pw));
      strlcpy(multiWiFi[n].clientPass, pw, sizeof(multiWiFi[0].clientPass));
      if (++n >= WLED_MAX_WIFI_COUNT) break;
    }
  }

  JsonObject ap = root["ap"];
  getStringFromJson(apPass, ap["psk"] , sizeof(apPass));

  [[maybe_unused]] JsonObject interfaces = root["if"];

#ifndef WLED_DISABLE_MQTT
  JsonObject if_mqtt = interfaces["mqtt"];
  getStringFromJson(mqttPass, if_mqtt["psk"], sizeof(mqttPass));
#endif

#ifndef WLED_DISABLE_HUESYNC
  getStringFromJson(hueApiKey, interfaces["hue"][F("key")], sizeof(hueApiKey));
#endif

  getStringFromJson(settingsPIN, root["pin"], sizeof(settingsPIN));
  correctPIN = !strlen(settingsPIN);

  JsonObject ota = root["ota"];
  getStringFromJson(otaPass, ota[F("pwd")], sizeof(otaPass));
  CJSON(otaLock, ota[F("lock")]);
  CJSON(wifiLock, ota[F("lock-wifi")]);
#ifdef WLED_ENABLE_AOTA
  CJSON(aOtaEnabled, ota[F("aota")]);
#endif

  releaseJSONBufferLock();
  return true;
}

void serializeConfigSec() {
  DEBUG_PRINTLN(F("Writing settings to /wsec.json..."));

  if (!requestJSONBufferLock(4)) return;

  JsonObject root = pDoc->to<JsonObject>();

  JsonObject nw = root.createNestedObject("nw");

  JsonArray nw_ins = nw.createNestedArray("ins");
  for (size_t i = 0; i < multiWiFi.size(); i++) {
    JsonObject wifi = nw_ins.createNestedObject();
    wifi[F("psk")] = multiWiFi[i].clientPass;
  }

  JsonObject ap = root.createNestedObject("ap");
  ap["psk"] = apPass;

  [[maybe_unused]] JsonObject interfaces = root.createNestedObject("if");
#ifndef WLED_DISABLE_MQTT
  JsonObject if_mqtt = interfaces.createNestedObject("mqtt");
  if_mqtt["psk"] = mqttPass;
#endif
#ifndef WLED_DISABLE_HUESYNC
  JsonObject if_hue = interfaces.createNestedObject("hue");
  if_hue[F("key")] = hueApiKey;
#endif

  root["pin"] = settingsPIN;

  JsonObject ota = root.createNestedObject("ota");
  ota[F("pwd")] = otaPass;
  ota[F("lock")] = otaLock;
  ota[F("lock-wifi")] = wifiLock;
#ifdef WLED_ENABLE_AOTA
  ota[F("aota")] = aOtaEnabled;
#endif

  File f = WLED_FS.open(FPSTR(s_wsec_json), "w");
  if (f) {
    WriteBufferingStream bufferedFile(f, 256);
    serializeJson(root, bufferedFile);
    bufferedFile.flush();
    f.close();
  }
  releaseJSONBufferLock();
}
