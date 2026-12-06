#define WLED_DEFINE_GLOBAL_VARS //only in one source file, wled.cpp!
#include "wled.h"
#ifdef WLED_ENABLE_AOTA
  #define NO_OTA_PORT
  #include <ArduinoOTA.h>
#endif

#if defined(ARDUINO_ARCH_ESP32) && defined(WLED_DISABLE_BROWNOUT_DET)
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#endif

extern "C" void usePWMFixedNMI();

/*
 * Main WLED class implementation. Mostly initialization and connection logic
 */

WLED::WLED()
{
}

// turns all LEDs off and restarts ESP
void WLED::reset(bool factory)
{
  briT = 0;
  BusManager::clear();
  BusManager::show();
  #ifdef WLED_ENABLE_AOTA
  if (aOtaEnabled) ArduinoOTA.end();
  #endif
  if (mDNSenabled) MDNS.end();
  #ifdef ARDUINO_ARCH_ESP32
  if (sdCard) SD.end();
  #endif
  #ifdef WLED_ENABLE_WEBSOCKETS
  ws.closeAll(1012);
  #endif

  unsigned long dly = millis() + 450;
  while (millis() < dly) yield();   // enough time to send response to client

  if (factory) {
    DEBUG_PRINTLN(F("Factory reset."));
    WLED_FS.format();               // erase file system
    WiFi.disconnect(true, true);    // erase stored WiFi credentials
    #ifdef ARDUINO_ARCH_ESP32
    WiFi.eraseAP();
    #endif
  }

  DEBUG_PRINTLN(F("WLED RESET"));
  ESP.restart();
}

void WLED::loop()
{
  static uint32_t      lastHeap = UINT32_MAX;
  static unsigned long heapTime = 0;
#if defined(WLED_DEBUG) && defined(WLED_DEBUG_STATS)
  static unsigned long lastRun = 0;
  unsigned long        loopMillis = millis();
  size_t               loopDelay = loopMillis - lastRun;
  if (lastRun == 0) loopDelay=0; // startup - don't have valid data from last run.
  if (loopDelay > 4) DEBUG_PRINTF_P(PSTR("Loop delayed more than %ums.\n"), loopDelay);
  static unsigned long maxLoopMillis = 0;
  static size_t        avgLoopMillis = 0;
  static unsigned long maxUsermodMillis = 0;
  static size_t        avgUsermodMillis = 0;
  static unsigned long maxStripMillis = 0;
  static size_t        avgStripMillis = 0;
  unsigned long        stripMillis;
#endif

  handleTime();
  #ifndef WLED_DISABLE_INFRARED
  handleIR();        // 2nd call to function needed for ESP32 to return valid results -- should be good for ESP8266, too
  #endif
  handleConnection();
  #ifdef WLED_ENABLE_ADALIGHT
  handleSerial();
  #endif
  handleImprovWifiScan();
  handleNotifications(); // handles UDP packets
  #ifdef WLED_ENABLE_DMX
  handleDMX();
  #endif

  #ifdef WLED_DEBUG
  unsigned long usermodMillis = millis();
  #endif
  UsermodManager::loop();
  #if defined(WLED_DEBUG) && defined(WLED_DEBUG_STATS)
  usermodMillis = millis() - usermodMillis;
  avgUsermodMillis += usermodMillis;
  if (usermodMillis > maxUsermodMillis) maxUsermodMillis = usermodMillis;
  #endif

  yield();
  handleButton();
  #ifdef WLED_DEBUG
  unsigned long irMillis = millis();
  #endif
  #ifndef WLED_DISABLE_INFRARED
  handleIR();
  #endif
  #ifdef WLED_DEBUG
  unsigned long remoteMillis = millis();
  irMillis = remoteMillis - irMillis;
  #endif
  #ifndef WLED_DISABLE_ESPNOW
  handleRemote();
  #endif
  #ifdef WLED_DEBUG
  remoteMillis = millis() - remoteMillis;
  #endif
  #ifndef WLED_DISABLE_ALEXA
  handleAlexa();
  #endif

  //handle still pending interface update
  updateInterfaces(interfaceUpdateCallMode);

  if (!presetNeedsSaving()) {
    handlePlaylist();
    yield();
  }
  handlePresets();
  yield();

  #if defined(WLED_DEBUG) && defined(WLED_DEBUG_STATS)
  stripMillis = millis();
  #endif
  if (!realtimeMode || realtimeOverride || useMainSegmentOnly)  // block stuff if WARLS/Adalight is enabled
  {
    if (apActive) dnsServer.processNextRequest();
    #ifdef WLED_ENABLE_AOTA
    if (Network.isConnected() && aOtaEnabled && !otaLock && correctPIN) ArduinoOTA.handle();
    #endif
    handleBrightness(); // WARLS/Adalight/realtime handles its own brightness (does not use transtion/fade)
    handleNightlight();
    yield();

    #ifndef WLED_DISABLE_HUESYNC
    handleHue();
    yield();
    #endif

    if (!offMode || strip.isOffRefreshRequired() || strip.needsUpdate())
      strip.service();
    else {
      strip.calcMilliAmpsAvg(); // calculate average milliAmps (fade out when not displaying effects)
      #ifdef ESP8266
      if (!noWifiSleep) delay(1); //required to make sure ESP enters modem sleep (see #1184)
      #endif
    }
  }
  #if defined(WLED_DEBUG) && defined(WLED_DEBUG_STATS)
  stripMillis = millis() - stripMillis;
  avgStripMillis += stripMillis;
  if (stripMillis > maxStripMillis) maxStripMillis = stripMillis;
  #endif

  yield();
#ifdef ESP8266
  if (mDNSenabled) MDNS.update();
#endif

  //millis() rolls over every 50 days
  if (lastMqttReconnectAttempt > millis()) {
    rolloverMillis++;
    lastMqttReconnectAttempt = 0UL;
    ntpNextSyncTime = 0UL;  // force new NTP query
    strip.restartRuntime();
  }
  if (millis() - lastMqttReconnectAttempt > 30000 || lastMqttReconnectAttempt == 0) { // lastMqttReconnectAttempt==0 forces immediate broadcast
    lastMqttReconnectAttempt = millis();
    #ifndef WLED_DISABLE_MQTT
    initMqtt();
    #endif
    yield();
    // refresh WLED nodes list
    refreshNodeList();
    if (nodeBroadcastEnabled) sendSysInfoUDP();
    yield();
  }

  // 15min PIN time-out
  if (strlen(settingsPIN)>0 && correctPIN && millis() - lastEditTime > PIN_TIMEOUT) {
    correctPIN = false;
    createEditHandler(false);
  }

  // reconnect WiFi to clear stale allocations if heap gets too low
  if (millis() - heapTime > 15000) {
    uint32_t heap = getFreeHeapSize();
    if (heap < MIN_HEAP_SIZE) {
      if (lastHeap < MIN_HEAP_SIZE) {
        DEBUG_PRINTF_P(PSTR("Heap too low! %u\n"), heap);
        forceReconnect = true;
        strip.resetSegments(); // remove all but one segments from memory
      } else {
        DEBUG_PRINTLN(F("Heap low, purging segments."));
        strip.purgeSegments();
      }
      #ifndef WLED_DISABLE_ESPNOW
      DEBUG_PRINTLN(F("ESP-NOW stopping on low memory."));
      stopESPNow(); // stop ESP-NOW if it was running
      #endif
    }
    lastHeap = heap;
    heapTime = millis();
  }

  // LED settings need to be saved, re-init busses
  if (doInit) {
    bool aligned = strip.checkSegmentAlignment(); //see if old segments match old bus(ses)
    if (doInit & INIT_BUS) {
      DEBUG_PRINTLN(F("Re-init busses."));
      strip.finalizeInit(); // will create buses and also load default ledmap if present (fixing 2D if needed)
      doSerializeConfig = true;
    }
    if (doInit & INIT_2D) {
      // 2D needs to be reinitilaised if configuration was changed
      DEBUG_PRINTLN(F("Re-init 2D."));
      unsigned oldLen = strip.getLengthTotal();
      strip.deserializeMap(); // (re)load default ledmap (will also setUpMatrix() if ledmap does not exist)
      if (oldLen != strip.getLengthTotal()) strip.reallocatePixelBuffer();  // fix for wled#5669
    }
    if (doInit & (INIT_BUS | INIT_2D)) {
      //doInit &= ~(INIT_BUS | INIT_2D);
      if (aligned) strip.makeAutoSegments();
      else strip.fixInvalidSegments();
    }
    if (doInit & INIT_UDP) {
      DEBUG_PRINTLN(F("Re-init UDP."));
      //doInit &= ~INIT_UDP;
      udpConnected = notifierUdp.begin(udpPort);      // no need to do stop(); can do begin() multiple times
      udp2Connected = notifier2Udp.begin(udpPort2);   // no need to do stop(); can do begin() multiple times
      #ifndef WLED_USE_DDP_ONLY
      e131.end();  // call end to clean possible bind to IP address
      e131.begin(e131Multicast, e131Port, e131Universe, E131_MAX_UNIVERSE_COUNT);
      #endif
    }
    doInit = 0;
  }
  // new ledmap was requested via JSON
  if (loadLedmap >= 0) {
    if (currentLedmap != loadLedmap) {
      unsigned oldLen = strip.getLengthTotal();
      strip.deserializeMap(loadLedmap);
      strip.fixInvalidSegments(); // if 1D or 2D ledmap changed strip dimensions we need to fix segments (switching form 2D to 1D or reloading of default 2D ledmap)
      if (oldLen != strip.getLengthTotal()) strip.reallocatePixelBuffer(); // fix for wled#5669
    }
    loadLedmap = -1;
  }
  yield();
  if (doSerializeConfig) serializeConfig();

  yield();
  handleWs();
#if defined(STATUSLED)
  handleStatusLED();
#endif

  toki.resetTick();

#if WLED_WATCHDOG_TIMEOUT > 0
  // we finished our mainloop, reset the watchdog timer
  static unsigned long lastWDTFeed = 0;
  if (!strip.isUpdating() || millis() - lastWDTFeed > (WLED_WATCHDOG_TIMEOUT*500)) {
  #ifdef ARDUINO_ARCH_ESP32
    esp_task_wdt_reset();
  #else
    ESP.wdtFeed();
  #endif
    lastWDTFeed = millis();
  }
#endif

  if (doReboot && (!doInit || !doSerializeConfig)) // if busses have to be inited & saved, wait until next iteration
    reset();

// DEBUG serial logging (every 30s)
#if defined(WLED_DEBUG) && defined(WLED_DEBUG_STATS)
  unsigned long now = millis();
  loopMillis = now - loopMillis;
  if (loopMillis - stripMillis - usermodMillis > 30) {
    DEBUG_PRINTLN(F("---- loop() stalled ----"));
    DEBUG_PRINTF_P(PSTR("Loop took %lums.\n"),     loopMillis);
    DEBUG_PRINTF_P(PSTR("IR took %lums.\n"),       irMillis);
    DEBUG_PRINTF_P(PSTR("Remote took %lums.\n"),   remoteMillis);
    DEBUG_PRINTF_P(PSTR("Usermods took %lums.\n"), usermodMillis);
    DEBUG_PRINTF_P(PSTR("Strip took %lums.\n"),    stripMillis);
  }
  avgLoopMillis += loopMillis;
  if (loopMillis > maxLoopMillis) maxLoopMillis = loopMillis;
  if (WiFi.status() != lastWifiState) wifiStateChangedTime = now;
  lastWifiState = WiFi.status();
  // WL_IDLE_STATUS      = 0
  // WL_NO_SSID_AVAIL    = 1
  // WL_SCAN_COMPLETED   = 2
  // WL_CONNECTED        = 3
  // WL_CONNECT_FAILED   = 4
  // WL_CONNECTION_LOST  = 5
  // WL_DISCONNECTED     = 6
  if (now - debugTime > 29999) {
    DEBUG_PRINTLN(F("---DEBUG INFO---"));
    DEBUG_PRINTF_P(PSTR("Runtime: %lus\n"),  now/1000);
    DEBUG_PRINTF_P(PSTR("Unix time: %u,%03u\n"), toki.getTime().sec, toki.getTime().ms);
  #if defined(ARDUINO_ARCH_ESP32) && ESP_IDF_VERSION_MAJOR >= 4
    // Internal DRAM (standard 8-bit accessible heap)
    DEBUG_PRINTF_P(PSTR("DRAM 8-bit:   Total: %7u | Free: %7u | Largest: %7u (bytes)\n")
    , heap_caps_get_total_size(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL)
    , heap_caps_get_free_size(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL)
    , heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL)
    );
    #if defined(CONFIG_IDF_TARGET_ESP32)
    // 32-bit DRAM (not byte accessible, only available on ESP32)
    DEBUG_PRINTF_P(PSTR("DRAM 32-bit:  Total: %7u | Free: %7u | Largest: %7u (bytes)\n")
    , heap_caps_get_total_size(MALLOC_CAP_32BIT)
    , heap_caps_get_free_size(MALLOC_CAP_32BIT)
    , heap_caps_get_largest_free_block(MALLOC_CAP_32BIT)
    );
    #endif
    #ifdef BOARD_HAS_PSRAM
    DEBUG_PRINTF_P(PSTR("PSRAM:        Total: %7u | Free: %7u | Largest: %7u (bytes)\n")
    , heap_caps_get_total_size(MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM)
    , heap_caps_get_free_size(MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM)
    , heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM)
    );
    #endif
    #ifdef WLED_HAVE_RTC_MEMORY_HEAP
    // Fast RTC Memory (not available on ESP32)
    DEBUG_PRINTF_P(PSTR("RTC RAM:      Total: %7u | Free: %7u | Largest: %7u (bytes)\n")
    , heap_caps_get_total_size(MALLOC_CAP_RTCRAM)
    , heap_caps_get_free_size(MALLOC_CAP_RTCRAM)
    , heap_caps_get_largest_free_block(MALLOC_CAP_RTCRAM)
    );
    #endif
    DEBUG_PRINTF_P(PSTR("DMA RAM:      Total: %7u | Free: %7u | Largest: %7u (bytes)\n")
    , heap_caps_get_total_size(MALLOC_CAP_DMA)
    , heap_caps_get_free_size(MALLOC_CAP_DMA)
    , heap_caps_get_largest_free_block(MALLOC_CAP_DMA)
    );
  #else
    DEBUG_PRINTF_P(PSTR("Free heap/continuous: %u/%u\n"), getFreeHeapSize(), getContinuousFreeHeap());
  #endif
    #if defined(ARDUINO_ARCH_ESP32)
    DEBUG_PRINTF_P(PSTR("TX power: %d/%d\n"), WiFi.getTxPower(), txPower);
    #endif
    DEBUG_PRINTF_P(PSTR("WiFi: state:%d clnt: %d conn:%d, ch:%d, BSSID:%s, mode:%d, scan:%d @ %lus -> %lus\n"),
      lastWifiState,
      (int)apClients,
      (int)Network.isConnected(),
      WiFi.channel(),
      WiFi.BSSIDstr().c_str(),
      (int)WiFi.getMode(),
      (int)WiFi.scanComplete(),
      lastReconnectAttempt/1000, wifiStateChangedTime/1000);
    #ifndef WLED_DISABLE_ESPNOW
    DEBUG_PRINTF_P(PSTR("ESP-NOW state: %u\n"),        statusESPNow);
    #endif
    DEBUG_PRINTF_P(PSTR("NTP sync in %d:%02d:%02d\n"), ((ntpNextSyncTime-millis())/3600000)%24, ((ntpNextSyncTime-millis())/60000)%60, ((ntpNextSyncTime-millis())/1000)%60);
    DEBUG_PRINTF_P(PSTR("Client IP: %u.%u.%u.%u\n"),   Network.localIP()[0], Network.localIP()[1], Network.localIP()[2], Network.localIP()[3]);
    if (loops > 0) { // avoid division by zero
      DEBUG_PRINTF_P(PSTR("Loops/sec: %u\n"),          loops / 30);
      DEBUG_PRINTF_P(PSTR(" Loop time[ms]: %u/%lu\n"), avgLoopMillis/loops,    maxLoopMillis);
      DEBUG_PRINTF_P(PSTR(" UM time[ms]: %u/%lu\n"),   avgUsermodMillis/loops, maxUsermodMillis);
      DEBUG_PRINTF_P(PSTR(" Strip time[ms]:%u/%lu\n"), avgStripMillis/loops,   maxStripMillis);
    }
    #ifdef WLED_DEBUG_FX
    strip.printSize();
    #endif
    loops = 0;
    maxLoopMillis = 0;
    maxUsermodMillis = 0;
    maxStripMillis = 0;
    avgLoopMillis = 0;
    avgUsermodMillis = 0;
    avgStripMillis = 0;
    debugTime = now;
  }
  loops++;
  lastRun = now;
#endif        // WLED_DEBUG
}

#if WLED_WATCHDOG_TIMEOUT > 0
void WLED::enableWatchdog() {
  #ifdef ARDUINO_ARCH_ESP32
  esp_err_t watchdog = esp_task_wdt_init(WLED_WATCHDOG_TIMEOUT, true);
  DEBUG_PRINT(F("Watchdog enabled: "));
  if (watchdog == ESP_OK) {
    DEBUG_PRINTLN(F("OK"));
  } else {
    DEBUG_PRINTLN(watchdog);
    return;
  }
  esp_task_wdt_add(NULL);
  #else
  ESP.wdtEnable(WLED_WATCHDOG_TIMEOUT * 1000);
  #endif
}

void WLED::disableWatchdog() {
  DEBUG_PRINTLN(F("Watchdog: disabled"));
  #ifdef ARDUINO_ARCH_ESP32
  esp_task_wdt_delete(NULL);
  #else
  ESP.wdtDisable();
  #endif
}
#endif

void WLED::setup()
{
#if defined(ARDUINO_ARCH_ESP32) && defined(WLED_DISABLE_BROWNOUT_DET)
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0); //disable brownout detection
#endif

#ifdef ARDUINO_ARCH_ESP32
  //pinMode(hardwareRX, INPUT_PULLDOWN); delay(1);        // suppress noise in case RX pin is floating (at low noise energy) - see issue #3128
  gpio_pulldown_en((gpio_num_t)hardwareRX); delay(1);   // pinMode() manipulates ESP's GPIO muxer; suppress noise in case RX pin is floating (at low noise energy) - see issue #3128
#endif
#ifdef WLED_BOOTUPDELAY
  delay(WLED_BOOTUPDELAY); // delay to let voltage stabilize, helps with boot issues on some setups
#endif
  Serial.begin(115200);
#if !ARDUINO_USB_CDC_ON_BOOT
  Serial.setTimeout(50);  // this causes troubles on new MCUs that have a "virtual" USB Serial (HWCDC)
#endif
#if (defined(WLED_DEBUG) || defined(WLED_DEBUG_FX) || defined(WLED_DEBUG_FS) || defined(WLED_DEBUG_BUS) || defined(WLED_DEBUG_PINMANAGER) || defined(WLED_DEBUG_USERMODS)) && defined(ARDUINO_ARCH_ESP32) && (defined(CONFIG_IDF_TARGET_ESP32S2) || defined(CONFIG_IDF_TARGET_ESP32C3) || ARDUINO_USB_CDC_ON_BOOT)
  delay(2500);  // allow CDC USB serial to initialise
#endif
#if !(defined(WLED_DEBUG) || defined(WLED_DEBUG_FX) || defined(WLED_DEBUG_FS) || defined(WLED_DEBUG_BUS) || defined(WLED_DEBUG_PINMANAGER) || defined(WLED_DEBUG_USERMODS)) && defined(ARDUINO_ARCH_ESP32) && !defined(WLED_DEBUG_HOST) && ARDUINO_USB_CDC_ON_BOOT
  Serial.setDebugOutput(false); // switch off kernel messages when using USBCDC
#endif
  DEBUG_PRINTLN();
  DEBUG_PRINTF_P(PSTR("---WLED %s %u INIT---\n"), versionString, build);
  DEBUG_PRINTLN();
#ifdef ARDUINO_ARCH_ESP32
  DEBUG_PRINTF_P(PSTR("esp32 %s\n"), ESP.getSdkVersion());
  #if defined(ESP_ARDUINO_VERSION)
    DEBUG_PRINTF_P(PSTR("arduino-esp32 v%d.%d.%d\n"), int(ESP_ARDUINO_VERSION_MAJOR), int(ESP_ARDUINO_VERSION_MINOR), int(ESP_ARDUINO_VERSION_PATCH));  // available since v2.0.0
  #else
    DEBUG_PRINTLN(F("arduino-esp32 v1.0.x\n"));  // we can't say in more detail.
  #endif

  DEBUG_PRINTF_P(PSTR("CPU:   %s rev.%d, %d core(s), %d MHz.\n"), ESP.getChipModel(), (int)ESP.getChipRevision(), ESP.getChipCores(), ESP.getCpuFreqMHz());
  DEBUG_PRINTF_P(PSTR("FLASH: %d MB, Mode %d "), (ESP.getFlashChipSize()/1024)/1024, (int)ESP.getFlashChipMode());
  #ifdef WLED_DEBUG
  switch (ESP.getFlashChipMode()) {
    // missing: Octal modes
    case FM_QIO:  DEBUG_PRINT(F("(QIO)")); break;
    case FM_QOUT: DEBUG_PRINT(F("(QOUT)"));break;
    case FM_DIO:  DEBUG_PRINT(F("(DIO)")); break;
    case FM_DOUT: DEBUG_PRINT(F("(DOUT)"));break;
    #if defined(CONFIG_IDF_TARGET_ESP32S3) && CONFIG_ESPTOOLPY_FLASHMODE_OPI
    case FM_FAST_READ: DEBUG_PRINT(F("(OPI)")); break;
    #else
    case FM_FAST_READ: DEBUG_PRINT(F("(fast_read)")); break;
    #endif
    case FM_SLOW_READ: DEBUG_PRINT(F("(slow_read)")); break;
    default: break;
  }
  #endif
  DEBUG_PRINTF_P(PSTR(", speed %u MHz.\n"), ESP.getFlashChipSpeed()/1000000);

#else
  DEBUG_PRINTF_P(PSTR("esp8266 @ %u MHz.\nCore: %s\n"), ESP.getCpuFreqMHz(), ESP.getCoreVersion());
  DEBUG_PRINTF_P(PSTR("FLASH: %u MB\n"), (ESP.getFlashChipSize()/1024)/1024);
#endif
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

#ifdef BOARD_HAS_PSRAM
  pDoc = new PSRAMDynamicJsonDocument((psramFound() ? 2 : 1)*JSON_BUFFER_SIZE);
  DEBUG_PRINTF_P(PSTR("JSON buffer allocated: %u\n"), (psramFound() ? 2 : 1)*JSON_BUFFER_SIZE);
  // if the above fails requestJsonBufferLock() will always return false preventing crashes
  DEBUG_PRINTF_P(PSTR("PSRAM: %dkB/%dkB\n"), ESP.getFreePsram()/1024, ESP.getPsramSize()/1024);
#endif

#ifdef ESP8266
  usePWMFixedNMI(); // link the NMI fix
#endif

#if (defined(WLED_DEBUG) || defined(WLED_DEBUG_FX) || defined(WLED_DEBUG_FS) || defined(WLED_DEBUG_BUS) || defined(WLED_DEBUG_PINMANAGER) || defined(WLED_DEBUG_USERMODS)) && !defined(WLED_DEBUG_HOST)
  PinManager::allocatePin(hardwareTX, true, PinOwner::DebugOut); // TX (GPIO1 on ESP32) reserved for debug output
#endif
#ifdef WLED_ENABLE_DMX //reserve GPIO2 as hardcoded DMX pin
  PinManager::allocatePin(2, true, PinOwner::DMX);
#endif

  // to monitor network events (including Ethernet) we must add event callback prior to any initialization
  // Ethernet is initialized in deserializeConfig()
  WiFi.onEvent(WiFiEvent);

  DEBUG_PRINTLN(F("Registering usermods ..."));
  registerUsermods();

  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

  initFS();
  initPresetsFile();
  updateFSInfo();

  // generate module IDs must be done before AP setup
  uint8_t mac[6];
  WiFi.macAddress(mac);
  fillMAC2Str(escapedMac, mac);

  // generate host name if no compile time default is set
  if (strcmp(hostName, DEFAULT_MDNS_NAME) == 0) sprintf_P(hostName, PSTR("wled-%.*s"), 6, escapedMac + 6);
  WLED_SET_AP_SSID(); // otherwise it is empty on first boot until config is saved

  DEBUG_PRINTLN(F("Reading config"));
  bool needsCfgSave = deserializeConfigFromFS();
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());
  //for (int i=0; i<multiWiFi.size(); i++) DEBUG_PRINTF_P(PSTR("WiFi: configured SSID: %s/%s\n"), multiWiFi[i].clientSSID, multiWiFi[i].clientPass);

#if defined(STATUSLED) && STATUSLED>=0
  if (!PinManager::isPinAllocated(STATUSLED)) {
    // NOTE: Special case: The status LED should *NOT* be allocated.
    //       See comments in handleStatusLed().
    pinMode(STATUSLED, OUTPUT);
  }
#endif

  DEBUG_PRINTLN(F("Initializing strip"));
  beginStrip();
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

  DEBUG_PRINTLN(F("Usermods setup"));
  UsermodManager::setup();
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

  DEBUG_PRINTLN(F("Loading custom palettes"));
  loadCustomPalettes(); // (re)load all custom palettes
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

  if (needsCfgSave) serializeConfig(); // need to wait for strip to be initialised #4752
  if (bootPreset > 0) handlePresets(); // handle boot preset applied in beginStrip(); see wled#5573 for reasons

  DEBUG_PRINTLN(F("Starting WiFi"));
  // configurable WiFi options are set in cfg.cpp
  //WiFi.enableLongRange(true);
#if defined(ARDUINO_ARCH_ESP32) && ESP_IDF_VERSION_MAJOR >= 4
  WiFi.persistent(true);          // storing credentials in NVM fixes boot-up pause as connection is much faster, is disabled after first connection
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
#elif defined(ARDUINO_ARCH_ESP32)
  WiFi.persistent(true);          // storing credentials in NVM fixes boot-up pause as connection is much faster, is disabled after first connection
#else
  WiFi.persistent(false);         // on ESP8266 using NVM for wifi config has no benefit of faster connection
#endif
  WiFi.setAutoReconnect(true);    // use automatic reconnect functionality

  if (isWiFiConfigured()) {
    showWelcomePage = false;
    WiFi.enableSTA(true);         // enable SSID scanning/try to connect to saved SSID
    findWiFi(true);               // start scanning for available WiFi-s
    staActive = true;
  } else {
    // WiFi is not configured so we should open AP immediately
    #ifdef WLED_USE_ETHERNET
    if (ethernetType == WLED_ETH_NONE) initAP();  // (but only if not using ethernet)
    #else
    DEBUG_PRINTLN(F("WiFi: Not configured, opening AP!"));
    initAP();
    #endif
  }
  #ifdef ARDUINO_ARCH_ESP32
  WiFi.setTxPower(wifi_power_t(txPower)); // must set when WiFi is already started
  #endif

  // all GPIOs are allocated at this point
  serialCanRX = !PinManager::isPinAllocated(hardwareRX); // Serial RX pin (GPIO 3 on ESP32 and ESP8266)
  serialCanTX = !PinManager::isPinAllocated(hardwareTX) || PinManager::getPinOwner(hardwareTX) == PinOwner::DebugOut; // Serial TX pin (GPIO 1 on ESP32 and ESP8266)

  #ifdef WLED_ENABLE_ADALIGHT
  //Serial RX (Adalight, Improv, Serial JSON) only possible if GPIO3 unused
  //Serial TX (Debug, Improv, Serial JSON) only possible if GPIO1 unused
  if (serialCanRX && serialCanTX) {
    Serial.println(F("Ada"));
  }
  #endif
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

#ifdef WLED_ENABLE_AOTA
  if (aOtaEnabled) {
    ArduinoOTA.onStart([]() {
      #ifdef ESP8266
      wifi_set_sleep_type(NONE_SLEEP_T);
      #endif
      #if WLED_WATCHDOG_TIMEOUT > 0
      WLED::instance().disableWatchdog();
      #endif
      DEBUG_PRINTLN(F("Start ArduinoOTA"));
    });
    ArduinoOTA.onError([](ota_error_t error) {
      #if WLED_WATCHDOG_TIMEOUT > 0
      // reenable watchdog on failed update
      WLED::instance().enableWatchdog();
      #endif
    });
    ArduinoOTA.setHostname(hostName);
    DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());
  }
#endif
#ifdef WLED_ENABLE_DMX
  initDMX();
#endif

  if (serialCanRX && Serial.available() > 0 && Serial.peek() == 'I') handleImprovPacket();

  // HTTP server page init
  DEBUG_PRINTLN(F("initServer"));
  initServer();
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

#ifndef WLED_DISABLE_INFRARED
  // init IR
  DEBUG_PRINTLN(F("initIR"));
  initIR();
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());
#endif

  // Seed PRNG functions with an esp random value, which already works properly at this point.
  PRNG::setSeed(hw_random16());

  #if WLED_WATCHDOG_TIMEOUT > 0
  enableWatchdog();
  #endif

  #if defined(ARDUINO_ARCH_ESP32) && defined(WLED_DISABLE_BROWNOUT_DET)
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 1); //enable brownout detector
  #endif

  DEBUG_PRINTLN(F("setup() done!"));
  DEBUG_PRINTLN();
}

void WLED::beginStrip()
{
#if defined(WLED_ENABLE_HUB75MATRIX) && (defined(CONFIG_IDF_TARGET_ESP32) || defined(CONFIG_IDF_TARGET_ESP32S2) || defined(CONFIG_IDF_TARGET_ESP32S3))
  // experimental: load custom HUB75 pins from file
  // move to a better location later (see also bus manager BusHub75Matrix class)
  {
    // use block to release stack once done processing Hub75 pins
    StaticJsonDocument<256> doc; // enough for 14 pins
    if (readJSONFromFile(PSTR("/hub75pins.json"), &doc)) {
      //serializeJsonPretty(doc, DEBUGOUT);
      JsonArray pins = doc.as<JsonArray>();
      if (!pins.isNull() && pins.size() == 14) {
        uint8_t *pinMem = BusHub75Matrix::getCustomPinsArray();
        for (size_t i = 0; i < pins.size(); i++) pinMem[i] = pins[i].as<int>() < 0 ? 255 : min(pins[i].as<int>(), WLED_NUM_PINS-1);
        DEBUG_PRINTLN(F("Custom Hub75 pins loaded."));
      }
    }
  }
#endif

  // for the lack of better place enumerate ledmaps here (we also do it after uploading in wled_server.cpp)
  enumerateLedmaps();

  // Initialize NeoPixel Strip and button
  strip.setTransition(0); // temporarily prevent transitions to reduce segment copies
  strip.finalizeInit(); // busses created during deserializeConfig() if config existed
  strip.makeAutoSegments();
  strip.setBrightness(0);
  doInit &= ~(INIT_BUS | INIT_2D);

  if (turnOnAtBoot) {
    bri = briS > 0 ? briS : 128;  // briS set in cfg.cpp (from cfg.json); but if user set boot brightness to 0 and enabled "Turn on at boot", override with default
    // set all segments WLED orange (no transition)
    for (unsigned i = 0; i < strip.getSegmentsNum(); i++) {
      Segment &seg = strip.getSegment(i);
      if (seg.isActive()) seg.colors[0] = DEFAULT_COLOR | (seg.hasWhite() ? 0 : 0xFF000000);
    }
    colPri = DEFAULT_COLOR;  // needed for colorUpdated() set as RGBW
  } else {
    briLast = briS; bri = 0;
    // needed to clear all outputs (On/Off in particular)
    strip.fill(BLACK);
    BusManager::clear();// fill all pixels with black
    BusManager::show(); // force output update
  }
  offMode = !bri;
  toggleRelay(!offMode);

  colorUpdated(CALL_MODE_INIT); // will not send notification (but will apply global segment values to all segments)
  if (bootPreset > 0) {
    applyPreset(bootPreset, CALL_MODE_INIT);
  }

  strip.setTransition(transitionDelayDefault);  // restore transitions
  strip.resetTimebase(); // effect timing starts from beginning (offsets millis() so that strip.now will become 0)
  strip.setShowCallback(handleOverlayDraw);     // enables Clock and usermod overlays
}

// stop AP (optionally also stop ESP-NOW)
void WLED::stopAP(bool stop) {
  DEBUG_PRINTF_P(PSTR("WiFi: Stopping AP. @ %lus\n"), millis()/1000);
  #ifndef WLED_DISABLE_ESPNOW
  // we need to stop ESP-NOW as we are stopping AP radio
  if (stop) stopESPNow();
  #endif
  dnsServer.stop();
  WiFi.softAPdisconnect(stop);  // disengage AP mode on stop
  delay(5);                     // wait for hardware to be ready
  apActive = false;
}

static void _initServers() {
  #ifdef WLED_ENABLE_WEBSOCKETS
  ws.onEvent(wsEvent);
  DEBUG_PRINTLN(F("WS event handler attached"));
  #endif

  server.end();  // call end to clean possible bind to IP address
  server.begin();
  DEBUG_PRINTLN(F("AWS started"));
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

  udpConnected = notifierUdp.begin(udpPort);      // no need to do stop(); can do begin() multiple times
  udp2Connected = notifier2Udp.begin(udpPort2);   // no need to do stop(); can do begin() multiple times
  // unchangeable ports
  udpRgbConnected = rgbUdp.begin(udpRgbPort);     // no need to do stop(); can do begin() multiple times
  ntpConnected = ntpUdp.begin(ntpLocalPort);      // no need to do stop(); can do begin() multiple times

  #ifndef WLED_USE_DDP_ONLY
  e131.end();  // call end to clean possible bind to IP address
  e131.begin(e131Multicast, e131Port, e131Universe, E131_MAX_UNIVERSE_COUNT);
  #endif
  ddp.end();  // call end to clean possible bind to IP address
  ddp.begin(false, DDP_DEFAULT_PORT);
  DEBUG_PRINTLN(F("UDP listeners started."));
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());
}

static void _stopServers() {
  // stop all UDP handlers (to prevent use on WiFi diconnect)
  udpConnected = false;
  udp2Connected = false;
  udpRgbConnected = false;
  ntpConnected = false;
  notifierUdp.stop();
  notifier2Udp.stop();
  rgbUdp.stop();
  ntpUdp.stop();
  #ifndef WLED_USE_DDP_ONLY
  e131.end();   // call end to clean possible bind to IP address
  #endif
  ddp.end();    // call end to clean possible bind to IP address
  interfacesInited = false;
  DEBUG_PRINTLN(F("UDP listeners stopped."));
}

void WLED::initAP(bool resetAP)
{
  if (apBehavior == AP_BEHAVIOR_BUTTON_ONLY && !resetAP)
    return;

  if (apActive) stopAP(true);

  if (resetAP) {
    WLED_SET_AP_SSID();
    strcpy_P(apPass, PSTR(WLED_AP_PASS));
  }
  DEBUG_PRINTF_P(PSTR("WiFi: Opening access point %s @ %lus\n"), apSSID, millis()/1000);
  WiFi.softAPConfig(IPAddress(4, 3, 2, 1), IPAddress(4, 3, 2, 1), IPAddress(255, 255, 255, 0)); // will also engage WIFI_MODE_AP
  bool success = WiFi.softAP(apSSID, apPass, apChannel, apHide); // WiFi mode can be either WIFI_MODE_AP or WIFI_MODE_APSTA(==WIFI_MODE_STA | WIFI_MODE_AP)
  delay(5);                 // wait for hardware to be ready

  if (success) {// start captive portal if AP active
    DEBUG_PRINTF_P(PSTR("WiFi: Init AP interfaces @ %lus\n"), millis()/1000);
    _initServers();

    dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
    dnsServer.start(53, "*", WiFi.softAPIP());
    DEBUG_PRINTLN(F("DNS server started"));
    DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

    #ifndef WLED_DISABLE_ESPNOW
    initESPNow();
    #endif
  }
  apActive = success;
  DEBUG_PRINTF_P(PSTR("WiFi: AP (%s) %s opened.\n"), apSSID, success ? "" : "NOT");
}

// initConnection() (re)starts connection to configured WiFi/SSIDs
// once the connection is established connected() is called
void WLED::initConnection(bool force)
{
  DEBUG_PRINTF_P(PSTR("initConnection() called @ %lus.\n"), millis()/1000);

#ifdef ARDUINO_ARCH_ESP32
  // Stop mDNS before the netif is destroyed below (WIFI_MODE_NULL). Otherwise mDNS can
  // use a stale netif and crash (#5945). initInterfaces() restarts it after reconnecting.
  #ifdef WLED_ENABLE_AOTA
  if (aOtaEnabled) {
    DEBUG_PRINTLN(F("Stopping arduinoOTA before Wi-Fi disconnect()."));
    ArduinoOTA.end();
  }
  #endif
  if (mDNSenabled) {
    DEBUG_PRINTLN(F("Stopping mDNS before Wi-Fi disconnect()."));
    MDNS.end();
  }
#endif

  WiFi.disconnect(); // close old connections (but do not turn off radio)
  delay(5);          // wait for hardware to be ready

  const bool newConnection = lastReconnectAttempt > 0;
  lastReconnectAttempt = millis();

  if (!isWiFiConfigured()) return;

  if (WiFi.SSID() == "") force = true;

  if (force) {
    unsigned i = 0;
    while (i < sizeof(multiWiFi[selectedWiFi].bssid)) if (multiWiFi[selectedWiFi].bssid[i++]) break;
    const uint8_t *bssid = newConnection && i < sizeof(multiWiFi[selectedWiFi].bssid) ? multiWiFi[selectedWiFi].bssid : nullptr;

    char macStr[16];
    if (bssid) fillMAC2Str(macStr, bssid);
    else strcpy_P(macStr, PSTR("*"));
    DEBUG_PRINTF_P(PSTR("WiFi: Connecting to %s... [%s] @ %lus\n"), multiWiFi[selectedWiFi].clientSSID, macStr, millis()/1000);

    // determine if using DHCP or static IP address, will also engage STA mode if not already
    if (multiWiFi[selectedWiFi].staticIP != IPAddress() && multiWiFi[selectedWiFi].staticGW != IPAddress()) {
      WiFi.config(multiWiFi[selectedWiFi].staticIP, multiWiFi[selectedWiFi].staticGW, multiWiFi[selectedWiFi].staticSN, dnsAddress);
    } else {
      WiFi.config(IPAddress(), IPAddress(), IPAddress()); // empty IP address == 0.0.0.0
    }

    // WiFi mode can be either WIFI_MODE_STA or WIFI_MODE_APSTA(==WIFI_MODE_STA | WIFI_MODE_AP)
    WiFi.begin(multiWiFi[selectedWiFi].clientSSID, multiWiFi[selectedWiFi].clientPass, 0, bssid); // no harm if called multiple times
    delay(5);            // wait for hardware to be ready
    // once WiFi is configured and begin() called, ESP will keep connecting to the specified SSID in the background
    // until connection is established or new configuration is submitted or disconnect() is called
    #ifndef WLED_DISABLE_ESPNOW
    scanESPNow = millis() + 30000;
    #endif
  } else {
    WiFi.enableSTA(true);
    WiFi.reconnect();
    delay(5);            // wait for hardware to be ready
    #ifdef WLED_DEBUG
    WiFi.printDiag(DEBUGOUT);
    #endif
  }
  staActive = true;
}

// connected() is called when WiFi connection is established
void WLED::connected()
{
#ifndef WLED_DISABLE_ESPNOW
  DEBUG_PRINTLN(F("ESP-NOW stopping on connect."));
  stopESPNow(); // stop ESP-NOW if it was running
#endif

#ifndef WLED_DISABLE_ALEXA
  // init Alexa hue emulation
  if (alexaEnabled)
    alexaInit();
#endif

#ifdef WLED_ENABLE_AOTA
  if (aOtaEnabled) ArduinoOTA.begin();
  DEBUG_PRINTLN(F("ArduinoOTA started"));
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());
#endif

  DEBUG_PRINTLN(F("Init STA interfaces"));
  // Set up mDNS responder:
  if (mDNSenabled) {
    // "end" must be called before "begin" is called a 2nd time
    // see https://github.com/esp8266/Arduino/issues/7213
    MDNS.end();
    MDNS.begin(hostName);

    DEBUG_PRINTLN(F("mDNS started"));
    MDNS.addService("http", "tcp", 80);
    MDNS.addService("wled", "tcp", 80);
    MDNS.addServiceTxt("wled", "tcp", "mac", (const char*)escapedMac);
    DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());
  }
  _initServers();

#ifndef WLED_DISABLE_HUESYNC
  IPAddress ipAddress = Network.localIP();
  if (hueIP[0] == 0) {
    hueIP[0] = ipAddress[0];
    hueIP[1] = ipAddress[1];
    hueIP[2] = ipAddress[2];
  }
  reconnectHue();
#endif
  lastMqttReconnectAttempt = 0; // force immediate update (MQTT & node broadcast)

#ifndef WLED_DISABLE_ESPNOW
  initESPNow(!WiFi.isConnected()); // if we are connected using Ethernet init ESP-NOW with hidden AP
#endif

  interfacesInited = true;
  DEBUG_PRINTLN(F("Done connected"));
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

  UsermodManager::connected();
  DEBUG_PRINTLN(F("Done usermod connected"));
  DEBUG_PRINTF_P(PSTR("heap %u\n"), getFreeHeapSize());

  wasConnected = true;
  showWelcomePage = false;
}

void WLED::handleConnection()
{
  const unsigned long now = millis();
  // if we are connected and interfaces are initialised do nothing
  if (Network.isConnected() && !forceReconnect) {
    if (!interfacesInited) {
      // newly connected
      if (improvActive) {
        if (improvError == 3) sendImprovStateResponse(0x00, true);
        sendImprovStateResponse(0x04);
        if (improvActive > 1) sendImprovIPRPCResult(ImprovRPCType::Command_Wifi);
      }
      // shut down AP
      if (apBehavior != AP_BEHAVIOR_ALWAYS && apActive) {
        stopAP(true);
        DEBUG_PRINTF_P(PSTR("WiFi: AP disabled (connected). @ %lus\n"), now/1000);
      }
      connected();  // will init ESP-NOW if WiFi is still active
    }
#ifndef WLED_DISABLE_ESPNOW
    sendESPNowHeartBeat();
#endif
    return;
  } else if ((interfacesInited && !apActive) || forceReconnect) {
    _stopServers();
  }

  // at this point we are not connected to WiFi or Ethernet or we are forced to reconnect
  // we will try to connect periodically if WiFi is configured and we will also
  // scan for ESP-NOW master if it is configured and we are in WIFI_MODE_AP mode
  // if WIFI_MODE_STA or WIFI_MODE_APSTA is active we will not atempt any ESP-NOW activity
  // there is one oddity: when disconnect happens the event handler may be called *after* loop()
  // processes handleConnection() and as such "now > lastReconnectAttempt + 12000" will be true
  // we must not immediatelly engage ESP-NOW scan but wait for reconnect to happen (now > scanEspNow)

/*
Reconnecting MQTT
WS client disconnected.
WiFi: Last reconnect (6s) too old, entering ESP-NOW scan. @ 49855s.
ESP-NOW init hidden AP.
WiFi-E: Disconnected! @ 49855s
WiFi: Scan started. @ 49855s
WiFi-E: Unmanaged event 3 @ 49855s [STA stop]
WiFi-E: Unmanaged event 3 @ 49855s
WiFi-E: Unmanaged event 0 @ 49856s [WiFi ready]
WiFi-E: AP Stopped
WiFi-E: AP Started
WiFi-E: AP Started
ESP-NOW initing in AP mode.
WiFi-E: AP Stopped
ESP-NOW  inited in AP mode (channel: 1/1).
WiFi-E: AP Started
...
WiFi: Scan started. @ 49861s
WiFi: Scan started. @ 49861s
WiFi-E: Unmanaged event 2 @ 49861s [STA start]
WiFi-E: SSID scan completed.
WiFi: Found 1 SSIDs. @ 49866s
 SSID: kristan (BSSID: 00:1F:XX:XX:XX:0F) RSSI: -86dB
WiFi: Selected SSID: XXXXXXXX RSSI: -86dB
WiFi: Initial connect or forced reconnect. @ 49866s
initConnection() called @ 49866s.
WiFi: Connecting to XXXXXXXX... @ 49866s
WiFi-E: Connected! @ 49871s
WiFi: Last reconnect (49866s) too old, entering ESP-NOW scan. @ 49878s. [????? wrong]
ESP-NOW init hidden AP.
WiFi-E: Unmanaged event 3 @ 49878s [STA stop]
WiFi-E: Unmanaged event 3 @ 49878s
ESP-NOW initing in AP mode.
ESP-NOW  inited in AP mode (channel: 6/1).
*/

  const bool wifiConfigured = isWiFiConfigured();
  const int  wifiState = WiFi.status();
  // WL_IDLE_STATUS      = 0
  // WL_NO_SSID_AVAIL    = 1
  // WL_SCAN_COMPLETED   = 2
  // WL_CONNECTED        = 3
  // WL_CONNECT_FAILED   = 4
  // WL_CONNECTION_LOST  = 5
  // WL_DISCONNECTED     = 6
  // WL_NO_SHIELD        = 255

  if (wifiConfigured && !staActive && wifiState == WL_DISCONNECTED) {
#ifndef WLED_DISABLE_ESPNOW
    sendESPNowHeartBeat();  // send heartbeat to ESP-NOW master if we have WiFi configured but STA is not active
#endif
    return; // do not attempt to connect if WiFi is not enabled
  }

#ifndef WLED_DISABLE_ESPNOW
  // WL_NO_SHIELD means WiFi is turned off while WL_IDLE_STATUS means we are not trying to connect to SSID (but we may be in AP mode)
  // so need to occasionally check if we can reconnect to restart WiFi
  // this still fails with wifiState==0 and getMode()==1; static IP assigned and Lost IP event triggered every ~3 min
  if ((wifiState == WL_NO_SHIELD && !apActive) || (wifiState == WL_IDLE_STATUS && lastReconnectAttempt > 0 && !apClients && !apActive)) {
    // if we haven't heard master & 5 minutes have passes since last reconect
    if (now > WLED_AP_TIMEOUT/2 + heartbeatESPNow && now > WLED_AP_TIMEOUT + lastReconnectAttempt) { // 2.5/5min timeout
      DEBUG_PRINTF_P(PSTR("WiFi: Not initialised %d (%d) @ %lus\n"), (int)wifiState, (int)WiFi.getMode(), now/1000);
      if (wifiConfigured) {
        WiFi.mode(WIFI_MODE_STA);
        delay(15);
        if (multiWiFi.size() > 1 || WiFi.scanComplete() == -2) findWiFi(true);
        //lastReconnectAttempt = now + 6000;
      } else if (wifiState == WL_NO_SHIELD) {
        // restart WiF in hidden AP mode
        WiFi.mode(WIFI_MODE_AP);
        WiFi.softAP(apSSID, apPass, apChannel, true);
        delay(5);              // wait for hardware to be ready
      }
      return;
    }
  }
#endif

  // handling new or forced connection
  if (wifiConfigured && (forceReconnect || lastReconnectAttempt == 0)) {
    // this is first attempt at connecting to SSID or we were forced to reconnect
    int found = findWiFi(); // find strongest WiFi
    if (found == WIFI_SCAN_FAILED && multiWiFi.size() > 1) {
      // fallback if scan returned error
      DEBUG_PRINTF_P(PSTR("WiFi: Initial connect or forced reconnect. @ %lus\n"), now/1000);
      DEBUG_PRINTF_P(PSTR("WiFi: Restarting scan. @ %lus\n"), now/1000);
      findWiFi(true);
      selectedWiFi = 0;
    } else if (found > 0 || multiWiFi.size() == 1) {
      DEBUG_PRINTF_P(PSTR("WiFi: Initial connect or forced reconnect. @ %lus\n"), now/1000);
      selectedWiFi = found>0 ? found-1 : 0; // if configured WiFi was not found use 1st
      initConnection(true); // start connecting to preferred/configured WiFi
      forceReconnect = false;
      interfacesInited = false;
#ifndef WLED_DISABLE_ESPNOW
      // if we are slave in ESP-NOW sync we need to postpone active scan for master until temporary AP is closed
      // otherwise just delay it until we connect to WiFi (will be overriden on connect)
      scanESPNow = now + 30000; // postpone ESP-NOW scanning/broadcasting
#endif
    }
    return;
  }

  // ignore connection handling if WiFi is configured and scan still running
  // or within first 2s if WiFi is not configured or AP is always active
  if ((wifiConfigured && multiWiFi.size() > 1 && WiFi.scanComplete() < 0 && (WiFi.getMode() & WIFI_MODE_STA))
    || (now < 2000 && (!wifiConfigured || apBehavior == AP_BEHAVIOR_ALWAYS))) {
    return;
  }

  // send improv failed 6 seconds after second init attempt (24 sec. after provisioning)
  if (improvActive > 2 && now > lastReconnectAttempt + 6000) {
    sendImprovStateResponse(0x03, true);
    improvActive = 2;
  }

  const bool isSTAmode = WiFi.getMode() & WIFI_MODE_STA;

  if (!apActive) {
    // WiFi is not configured and soft AP is not yet open
    if (apBehavior == AP_BEHAVIOR_ALWAYS || (now > lastReconnectAttempt + 12000 && (!wasConnected || apBehavior == AP_BEHAVIOR_NO_CONN))) {
      // open AP if requested to be permanently open or this is 12s after boot connect attempt or any disconnect (_NO_CONN)
      // i.e. initial connect was unsuccessful (12s is enough to connect to SSID if it exists)
      // !wasConnected means this is after boot and we haven't yet successfully connected to SSID
      DEBUG_PRINTF_P(PSTR("WiFi: Opening AP in STA mode (%d) @ %lus.\n"), (int)(apBehavior == AP_BEHAVIOR_ALWAYS), now/1000);
      if (isWiFiConfigured()) WiFi.enableSTA(true); // most likely already set (but force it anyway)
      initAP();
      staActive = true;
      return;
    }
    if (wifiConfigured && isSTAmode && wifiState == WL_NO_SSID_AVAIL && now - lastReconnectAttempt > 600000) {
      // last wifi scan was unssucessful and wifi is unavailable for 10 minutes, try to reconnect
      findWiFi(true);
      forceReconnect = true;
      return;
    }
  } else {
    //#ifdef ESP8266
    //int apClients = wifi_softap_get_station_num();
    //#else
    //wifi_sta_list_t stationList;
    //esp_wifi_ap_get_sta_list(&stationList);
    //int apClients = stationList.num;
    //#endif
    // disconnect TEMPORARY AP after 5min if no clients are connected
    // if client was connected longer than 10min after boot do not disconnect AP mode
    if (wifiConfigured && apBehavior == AP_BEHAVIOR_TEMPORARY && apClients == 0 && now > WLED_AP_TIMEOUT && now < 2*WLED_AP_TIMEOUT) {
#ifndef WLED_DISABLE_ESPNOW
      if (enableESPNow && useESPNowSync && !sendNotificationsRT) {
        DEBUG_PRINTF_P(PSTR("WiFi: Temporary AP hidden for ESP-NOW @ %lus.\n"), now/1000);
        initESPNow(true);         // enter hidden AP mode (fixed channel)
        scanESPNow = now + 6000;  // "immediately" start scanning for master
      } else
#endif
      {
        DEBUG_PRINTF_P(PSTR("WiFi: Temporary AP disabled @ %lus.\n"), now/1000);
        stopAP(true);             // stop ESP-NOW in AP mode as well
        initConnection();         // will also start ESP-NOW when connected (if enabled)
      }
      wasConnected = true;        // hack to prevent reopeneing AP
      return;
    }
  }

#ifndef WLED_DISABLE_ESPNOW
  const bool isAPmode  = WiFi.getMode() & WIFI_MODE_AP;
  const bool isESPNowMasterDefined = !masterRemotes.empty();

  // if we are syncing via ESP-NOW and master has not been heard in a while we shoud retry WiFi
  if (useESPNowSync && !sendNotificationsRT && now > lastReconnectAttempt + 300000 && heartbeatESPNow > 0 && now > heartbeatESPNow + 120000) {
    DEBUG_PRINTF_P(PSTR("WiFi: ESP-NOW HB Timeout conn: %lus, HB: %lus @ %lus.\n"), lastReconnectAttempt/1000, heartbeatESPNow/1000, now/1000);
    if (!isSTAmode) {
      quickEspNow.stop();
      WiFi.softAPdisconnect(true);
      delay(5);              // wait for hardware to be ready
      WiFi.enableSTA(true);
      staActive = true;
    }
    findWiFi(true);
    forceReconnect = true;
    return;
  }

  // we need to send heartbeat if we are in AP/APSTA mode
  if (isAPmode) sendESPNowHeartBeat();
#endif

  // WiFi is configured (with multiple networks); try to reconnect if not connected after 18s (or 300s if clients are connected to AP)
  // this will cycle through all configured SSIDs (findWiFi() will select strongest)
  // ESP usually connects to WiFi within 10s but we should give it a bit of time before attempting another network
  // when a disconnect happens (see onEvent()) the WiFi scan is reinitiated and forced reconnect scheduled
  // if we are ESP-NOW sync slave, connectiong to WiFi must not happen automatically as it will disrupt ESP-NOW channel
  // but we need a way to occasionally reconnect.
  if (isSTAmode && wifiConfigured && (now > lastReconnectAttempt + (apActive ? WLED_AP_TIMEOUT : 18000) && apClients == 0)) {
    // this code is executed if ESP was unsuccessful in connecting to selected SSID or disconnect happened.
    // it is repeated every 12s to select different SSID from the list if connects are not successful.
    if (improvActive == 2) improvActive = 3;
#ifndef WLED_DISABLE_ESPNOW
    // we are slave in ESP-NOW sync and we were not able to connect to best SSID (initial connect/forced reconnect)
    // in such case we will not attempt to traverse all configured SSIDs (as findWiFi() does that) but switch to AP mode
    // immediately so ESP-NOW heartbeat scan can commence
    if (enableESPNow && useESPNowSync && !sendNotificationsRT && now > scanESPNow && findWiFi() == 0) {
      DEBUG_PRINTF_P(PSTR("WiFi: Last reconnect (%lus) too old, entering ESP-NOW scan. @ %lus.\n"), lastReconnectAttempt/1000, now/1000);
      initESPNow(true);
      scanESPNow = now + 6000;
      lastReconnectAttempt = now;
      return;
    }
#endif
    DEBUG_PRINTF_P(PSTR("WiFi: Last reconnect (%lus) too old @ %lus.\n"), lastReconnectAttempt/1000, now/1000);
    int8_t oldWiFi = selectedWiFi;
    if (++selectedWiFi >= (int)multiWiFi.size()) selectedWiFi = 0; // we couldn't connect, try with another network from the list
    initConnection(oldWiFi != selectedWiFi);                  // start connecting to selected SSID
    if (multiWiFi.size() == 1 || (selectedWiFi > 0 && selectedWiFi == findWiFi()-1)) lastReconnectAttempt += 120000; // if we selected best SSID then postpone connecting for 2 min (wrapped around/single)
    return;
  }

#ifndef WLED_DISABLE_ESPNOW
  // ESP-NOW sync is only relevant if device is not connected to WiFi and it may have AP active or not.
  // if AP is active we will try to find our master by switching AP channels (master is detected in ESP-NOW receive callback)
  // for this to work we must not be in STA mode as otherwise WiFi driver will switch channels on its own while searching for configured SSID
  //
  // so we may have a conflict if we do not want AP (AP_BEHAVIOR_TEMPORARY) and connect to SSID but we also don't want to miss master's heartbeat
  // by unintentionally switching channels
  //
  // the solution is to try to find master while we are in temporary AP mode by switching channels after having enough time to find master on each channel
  // the situation is even more complicated if device initially connected to SSID but subesquently lost connection,
  // in such case AP will not be engaged and we have no clue where master is so we need to disconnect() from SSID do a search
  // for master and if search is unsuccessful reconnect(). the additional complication arises when multiple SSIDs are configured.
  // when they are, we need to findWiFi() every now and then
  //
  // possible situations:
  // - wifi not configured but ESP-NOW syncing enabled
  //   - must be in (temporary?) AP mode (and when timer expires remain in hidden AP mode)
  // - wifi is configured with single SSID
  //   - unconnected at boot
  //     - start temporary AP and listen for master (switching channels every few s)
  //     - if master is found postpone retrying WiFi connection for at least 2 minutes (after last heartbeat)
  //     - if master is not found while in AP mode stop participating in ESP-NOW sync and retry connecting to WiFi
  //   - connected at boot
  //     - when disconnect happens temporarily enter AP mode and stop STA mode
  //     - start searching for master (about 1 minute for 13 channeld) and wait 1 minute between searches
  //     - while waiting for new search try to reconnect
  // - wifi configured with multiple SSIDs
  //   - similar situation as single SSID but additionally perform findWiFi(true) to try to find best SSID
  //
  if (enableESPNow && useESPNowSync && !sendNotificationsRT && isESPNowMasterDefined && apBehavior == AP_BEHAVIOR_TEMPORARY) {
    // WiFi is configured but we are not connected (AP may be open or not). if ESP-NOW is not active,
    // activate it in AP mode and stop connecting to WiFi (lastReconnectAttempt will retry connecting after a while, see above)
    if (now > scanESPNow && (!isAPmode || statusESPNow != ESP_NOW_STATE_ON)) {
      initESPNow(true);
      scanESPNow = now + 6000;  // prevent immediate change of channel
      heartbeatESPNow = 0;
      return;
    }
    if (statusESPNow == ESP_NOW_STATE_ON && isAPmode && !isSTAmode) {
      if (now > scanESPNow) { // are we due for next scan? (will be postponed on each heartbeat)
        // change channel every 4s and wait 60s after roll-over
        // this will take about 52s to scan all channels
        scanESPNow = now + 4000;
        if (++channelESPNow > 13) {
          channelESPNow = 1;
          scanESPNow += 56000;
        }
        if (!quickEspNow.setChannel(channelESPNow)) DEBUG_PRINTLN(F("ESP-NOW Unable to set channel."));
        else {
          DEBUG_PRINTF_P(PSTR("ESP-NOW channel %d set (wifi: %d).\n"), (int)channelESPNow, WiFi.channel());
          // update AP channel to match ESP-NOW channel
          #ifdef ESP8266
          struct softap_config conf;
          wifi_softap_get_config(&conf);
          conf.channel = channelESPNow;
          wifi_softap_set_config_current(&conf);
          #else
          wifi_config_t conf;
          esp_wifi_get_config(WIFI_IF_AP, &conf);
          conf.ap.channel = channelESPNow;
          esp_wifi_set_config(WIFI_IF_AP, &conf);
          #endif
        }
      } else if (WiFi.channel() != channelESPNow) quickEspNow.setChannel(channelESPNow); // sometimes channel will chnage, force it back
    }
  }
#endif
}

// If status LED pin is allocated for other uses, does nothing
// else blink according to the patterns specified
#if defined(STATUSLED)
  // AI: AI generated code
  #ifndef WLED_DISABLE_OTA
    #ifdef ESP8266
      #include <Updater.h>
    #else
      #include <Update.h>
    #endif
  #endif

/*
 * Status LED pattern player
 *
 * One bit = approximately 1/16 second.
 * 16 bits = approximately 1 second.
 * 32 bits = approximately 2 seconds.
 *
 * Bit 31 is played first, bit 0 last.
 *
 * The exact timing is not critical; the visual pattern is.
 *
 * Network connected + MQTT:                  1100 1100 1111 1111 1111 1111 1111 1111
 * Network connected, MQTT disconnected:      1100 1111 1111 1111 1111 1111 1111 1111
 * AP active:                                 1111 1111 0000 0000 1111 1111 0000 0000
 * AP active and client connected:            1111 0000 1111 0000 1111 0000 1111 0000
 * Network configured and no AP (connecting): 1111 0000 0000 0000 0000 0000 0000 0000
 * Firmware update:                           1100 1100 1100 1100 1100 1100 1100 1100
 */
#define STATUSLED_SLOT_MS 62UL

#define STATUSLED_PATTERN_MQTT 0xCCFFFFFFUL
#define STATUSLED_PATTERN_NET  0xCFFFFFFFUL
#define STATUSLED_PATTERN_AP   0xFF00FF00UL
#define STATUSLED_PATTERN_CLNT 0xF0F0F0F0UL
#define STATUSLED_PATTERN_NONE 0xF0000000UL
#define STATUSLED_PATTERN_OTA  0xCCCCCCCCUL

void WLED::handleStatusLED()
{
  static unsigned long ledStatusLastMillis = 0;
  static uint32_t ledStatusPattern = 0;
  static uint8_t ledStatusBit = 0;
  static bool ledStatusState = false;

  uint32_t pattern;
  uint32_t color = 0;

#if STATUSLED >= 0
  // If the STATUSLED pin is being used by something else,
  // don't interfere with it.
  if (PinManager::isPinAllocated(STATUSLED)) {
    return;
  }
#endif

  // Determine the current status.
#ifndef WLED_DISABLE_OTA
  if (Update.isRunning()) {
    pattern = STATUSLED_PATTERN_OTA;
    color = RGBW32(255, 255, 0, 0);
  } else
#endif
#ifndef WLED_DISABLE_MQTT
  if (Network.isConnected() && WLED_MQTT_CONNECTED) {
    pattern = STATUSLED_PATTERN_MQTT;
    color = RGBW32(255, 255, 0, 0);
  } else
#endif
  if (Network.isConnected()) {
    pattern = STATUSLED_PATTERN_NET;
    color = RGBW32(0, 255, 0, 0);
  } else if (apActive && apClients) {
    pattern = STATUSLED_PATTERN_CLNT;
    color = RGBW32(0, 255, 255, 0);
  } else if (apActive && !apClients) {
    pattern = STATUSLED_PATTERN_AP;
    color = RGBW32(0, 0, 255, 0);
  } else {
    pattern = STATUSLED_PATTERN_NONE;
    color = RGBW32(255, 0, 0, 0);
  }

  // If the status changed, restart the pattern.
  if (pattern != ledStatusPattern) {
    ledStatusPattern = pattern;
    // Start at bit 31.
    ledStatusBit = 31;
    // Start timing from now.
    ledStatusLastMillis = millis();
    // Apply the first bit immediately.
    ledStatusState = (ledStatusPattern & 0x80000000UL) != 0;
#if STATUSLED >= 0
  #ifdef STATUSLEDINVERTED
    digitalWrite(STATUSLED, !ledStatusState);
  #else
    digitalWrite(STATUSLED, ledStatusState);
  #endif
#else
    BusManager::setStatusPixel(ledStatusState ? color : 0);
#endif
    return;
  }

  /*
   * Advance the pattern according to elapsed time.
   *
   * IMPORTANT:
   *
   * handleStatusLED() does NOT need to be called exactly every
   * STATUSLED_SLOT_MS.
   *
   * For example, if calls happen at:
   *
   *   24 ms
   *   51 ms
   *   78 ms
   *   109 ms
   *   ...
   *
   * the pattern is still (approximately) synchronized to the 62 ms time slots.
   *
   * We accumulate STATUSLED_SLOT_MS instead of assigning
   * millis() to ledStatusLastMillis so that loop jitter doesn't
   * accumulate over time.
   */
  const unsigned long now = millis();

  if (now - ledStatusLastMillis >= STATUSLED_SLOT_MS) {
    // Normally this loop executes once but
    // also handles a longer execution delay gracefully.
    do {
      ledStatusLastMillis += STATUSLED_SLOT_MS;
      // Move to the next bit.
      if (ledStatusBit == 0) {
        ledStatusBit = 31;
      } else {
        ledStatusBit--;
      }
      // Get the state represented by the current bit.
      ledStatusState = (ledStatusPattern & (1UL << ledStatusBit)) != 0;
    } while (now - ledStatusLastMillis >= STATUSLED_SLOT_MS);
  }

  // Apply the current state.
#if STATUSLED >= 0
  #ifdef STATUSLEDINVERTED
  digitalWrite(STATUSLED, !ledStatusState);
  #else
  digitalWrite(STATUSLED, ledStatusState);
  #endif
#else
  BusManager::setStatusPixel(ledStatusState ? color : 0);
#endif
}
#endif
// AI: end AI generated code
