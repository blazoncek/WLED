#include "wled.h"

#include <Arduino.h>
#include <atomic>
#include <memory>
#include <lwip/dns.h>
#include <lwip/err.h>
#ifdef ARDUINO_ARCH_ESP32
  #include <mdns.h>
#endif

/*
  AsyncDNS - wrapper class for asynchronous DNS lookups using lwIP
  by @dedehai, C++ improvements & hardening by @willmmiles
  mDNS lookups by @blazoncek
*/
class AsyncDNS {

  // C++14 shim
  #if __cplusplus < 201402L
  // Really simple C++11 shim for non-array case; implementation from cppreference.com
  template<class T, class... Args>
  static std::unique_ptr<T>
  make_unique(Args&&... args) {
    return std::unique_ptr<T>(new T(std::forward<Args>(args)...));
  }
  #endif

  public:
    // note: passing the IP as a pointer to query() is not implemented because it is not thread-safe without mutexes
    //       with the IDF V4 bug external error handling is required anyway or dns can just stay stuck
    enum class result { Idle, Busy, Success, Error };

    // non-blocking query function to start DNS lookup
    static std::shared_ptr<AsyncDNS> query(const char* hostname, std::shared_ptr<AsyncDNS> current = {});

    ~AsyncDNS() {
      #ifdef ARDUINO_ARCH_ESP32
      // Delete only after the search has finished.
      if (_search) mdns_query_async_delete(_search);
      _search = nullptr;
      #endif
      //DEBUG_PRINTLN(F("DNS Shared pointer deleted."));
    }

    // get the IP once Success is returned
    const IPAddress getIP() const;
    const result status();
    inline void  resetErrorCount() { _errorcount = 0; }
    inline const uint16_t getErrorCount() const { return _errorcount; }

  private:
    ip_addr_t _raw_addr;
    std::atomic<result> _status;
    mutable uint16_t _errorcount;
    #ifdef ARDUINO_ARCH_ESP32
    mutable mdns_search_once_t* _search = nullptr;
    #endif

    AsyncDNS() : _status(result::Idle), _errorcount(0) {}; // may not be explicitly instantiated - use query()

    // callback for dns_gethostbyname(), called when lookup is complete or timed out
    static void _dns_callback(const char *name, const ip_addr_t *ipaddr, void *arg);
};

// non-blocking query function to start DNS lookup
std::shared_ptr<AsyncDNS> AsyncDNS::query(const char* hostname, std::shared_ptr<AsyncDNS> current) {
  if (!current || (current->_status == result::Busy)) {
    current.reset(new AsyncDNS());
  }

  #ifdef ARDUINO_ARCH_ESP32
  if (!strchr(hostname, '.')) {
    // tis is a mDNS query if name does not contain . (.local must be stripped prior to lookup)
    // WARNING: Requires mdns_init() to be called prior (caller should init mDNS).
    mdns_search_once_t* search = mdns_query_async_new(hostname, nullptr, nullptr, MDNS_TYPE_A, 2500, 1, nullptr); // 2.5s timeout
    if (!search) {
      current->_status = result::Error;
      current->_errorcount++;
    } else {
      // if current search is not null clean it
      if (current->_search) mdns_query_async_delete(current->_search);
      current->_status = result::Busy;
      current->_search = search;
    }
  } else
  #endif
  {
    #if __cplusplus >= 201402L
    using std::make_unique;
    #endif
    // create a pointer copy of "current" (increase its reference count) on heap to be passed to C callback
    // if attaching callback is unsuccessful, we do not .release() unique_ptr (it is disposed at end of scope which reduces reference count)
    std::unique_ptr<std::shared_ptr<AsyncDNS>> callback_state = make_unique<std::shared_ptr<AsyncDNS>>(current);
    if (!callback_state) return {};

    err_t err = dns_gethostbyname(hostname, &current->_raw_addr, _dns_callback, callback_state.get()); // pass "current" to callback via unique_ptr
    if (err == ERR_OK) {
      current->_status = result::Success; // result already in cache
    } else if (err == ERR_INPROGRESS) {
      current->_status = result::Busy;
      callback_state.release(); // shared_ptr "current" belongs to the callback now
    } else {
      current->_status = result::Error;
      current->_errorcount++;
    }
  }
  return current;
}

const AsyncDNS::result AsyncDNS::status() {
  #ifdef ARDUINO_ARCH_ESP32
  if (_search) {
    // mDNS search is still active
    mdns_result_t* results = nullptr;
    uint8_t num_results = 0;
  
    bool completed = mdns_query_async_get_results(_search, 0, &results, &num_results);
    bool found = false;
  
    if (completed) {
      //DEBUG_PRINTLN(F("DNS search completed"));
      for (mdns_result_t* r = results; r != nullptr && !found; r = r->next) {
        for (mdns_ip_addr_t* a = r->addr; a != nullptr; a = a->next) {
          if (a->addr.type == IPADDR_TYPE_V4) {
            _raw_addr.type = a->addr.type;
            _raw_addr.u_addr.ip4.addr = a->addr.u_addr.ip4.addr;
            found = true;
            break;
          }
        }
      }
    }
    if (results) mdns_query_results_free(results);
    // once the search is completed (either received response or timed-out) when you
    // get results the search is cleared and subsequent mdns_query_async_get_result() will
    // only provide empty IP address (did not research why is that so)
    if (completed) {
      // Delete only after the search has finished.
      mdns_query_async_delete(_search);
      _search = nullptr;
    }
  
    // Publish the result.
    if (!completed) _status = result::Busy;
    else if (found) _status = result::Success;
    else {
      _errorcount++;
      _status = result::Error;
    }
  }
  #endif
  return _status;
}

// get the IP once Success is returned
const IPAddress AsyncDNS::getIP() const {
  IPAddress ip(0,0,0,0);
  if (_status == result::Success) {
    #ifdef ARDUINO_ARCH_ESP32
    ip = _raw_addr.u_addr.ip4.addr;
    #else
    ip = _raw_addr.addr;
    #endif
  }
  return ip;
}

// callback for dns_gethostbyname(), called when lookup is complete or timed out
void AsyncDNS::_dns_callback(const char *name, const ip_addr_t *ipaddr, void *arg) {
  std::shared_ptr<AsyncDNS>* instance_ptr = reinterpret_cast<std::shared_ptr<AsyncDNS>*>(arg);
  AsyncDNS& instance = **instance_ptr;
  if (ipaddr) {
    instance._raw_addr = *ipaddr;
    instance._status = result::Success;
  } else {
    instance._status = result::Error; // note: if query timed out (~5s), DNS lookup is broken until WiFi connection is reset (IDF V4 bug)
    instance._errorcount++;
  }
  delete instance_ptr;  // shared_pointer (reduce reference count)
}


#if defined(ARDUINO_ARCH_ESP32) && defined(WLED_USE_ETHERNET)
// The following six pins are neither configurable nor
// can they be re-assigned through IOMUX / GPIO matrix.
// See https://docs.espressif.com/projects/esp-idf/en/latest/esp32/hw-reference/esp32/get-started-ethernet-kit-v1.1.html#ip101gri-phy-interface
const managed_pin_type esp32_nonconfigurable_ethernet_pins[WLED_ETH_RSVD_PINS_COUNT] = {
    { 21, true  }, // RMII EMAC TX EN  == When high, clocks the data on TXD0 and TXD1 to transmitter
    { 19, true  }, // RMII EMAC TXD0   == First bit of transmitted data
    { 22, true  }, // RMII EMAC TXD1   == Second bit of transmitted data
    { 25, false }, // RMII EMAC RXD0   == First bit of received data
    { 26, false }, // RMII EMAC RXD1   == Second bit of received data
    { 27, true  }, // RMII EMAC CRS_DV == Carrier Sense and RX Data Valid
};

// supported types: ETH_PHY_LAN8720, ETH_PHY_TLK110, ETH_PHY_RTL8201, ETH_PHY_DP83848, ETH_PHY_DM9051, ETH_PHY_KSZ8041, ETH_PHY_KSZ8081, ETH_PHY_JL1101
const ethernet_settings ethernetBoards[] = {
  // None
  {
  },

  // WT32-EHT01
  // Please note, from my testing only these pins work for LED outputs:
  //   IO2, IO4, IO12, IO14, IO15
  // These pins do not appear to work from my testing:
  //   IO35, IO36, IO39
  {
    1,                    // eth_address,
    16,                   // eth_power,
    23,                   // eth_mdc,
    18,                   // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO0_IN    // eth_clk_mode
  },

  // ESP32-POE
  {
     0,                   // eth_address,
    12,                   // eth_power,
    23,                   // eth_mdc,
    18,                   // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO17_OUT  // eth_clk_mode
  },

   // WESP32 rev 6 and earlier
  {
    0,			              // eth_address,
    -1,			              // eth_power,
    16,			              // eth_mdc,
    17,			              // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO0_IN	  // eth_clk_mode
  },

  // QuinLed-ESP32-Ethernet
  {
    0,			              // eth_address,
    5,			              // eth_power,
    23,			              // eth_mdc,
    18,			              // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO17_OUT	// eth_clk_mode
  },

  // TwilightLord-ESP32 Ethernet Shield
  {
    0,			              // eth_address,
    5,			              // eth_power,
    23,			              // eth_mdc,
    18,			              // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO17_OUT	// eth_clk_mode
  },

  // ESP3DEUXQuattro
  {
    1,                    // eth_address,
    -1,                   // eth_power,
    23,                   // eth_mdc,
    18,                   // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO17_OUT  // eth_clk_mode
  },

  // ESP32-ETHERNET-KIT-VE
  {
    0,                    // eth_address,
    5,                    // eth_power,
    23,                   // eth_mdc,
    18,                   // eth_mdio,
    ETH_PHY_IP101,        // eth_type,
    ETH_CLOCK_GPIO0_IN    // eth_clk_mode
  },

  // QuinLed-Dig-Octa Brainboard-32-8L and LilyGO-T-ETH-POE
  {
    0,			              // eth_address,
    -1,			              // eth_power,
    23,			              // eth_mdc,
    18,			              // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO17_OUT	// eth_clk_mode
  },

  // ABC! WLED Controller V43 + Ethernet Shield & compatible
  {
    1,                    // eth_address,
    5,                    // eth_power,
    23,                   // eth_mdc,
    33,                   // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO17_OUT	// eth_clk_mode
  },

  // Serg74-ESP32 Ethernet Shield
  {
    1,                    // eth_address,
    5,                    // eth_power,
    23,                   // eth_mdc,
    18,                   // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO17_OUT  // eth_clk_mode
  },

  // ESP32-POE-WROVER
  {
    0,                    // eth_address,
    12,                   // eth_power,
    23,                   // eth_mdc,
    18,                   // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO0_OUT   // eth_clk_mode
  },

  // LILYGO T-POE Pro
  // https://github.com/Xinyuan-LilyGO/LilyGO-T-ETH-Series/blob/master/schematic/T-POE-PRO.pdf
  {
    0,			              // eth_address,
    5,			              // eth_power,
    23,			              // eth_mdc,
    18,			              // eth_mdio,
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO0_OUT	// eth_clk_mode
  },

 // Gledopto Series With Ethernet
 {
    1,                    // eth_address, 
    5,                    // eth_power, 
    23,                   // eth_mdc, 
    33,                   // eth_mdio, 
    ETH_PHY_LAN8720,      // eth_type,
    ETH_CLOCK_GPIO0_IN	 // eth_clk_mode
  },
 
 // WLED_ETH_QUINLED_V4 (14) - QuinLED Dig-Uno/Quad v4
  {
    0,                   // eth_address
    -1,                  // eth_power
    7,                   // eth_mdc
    8,                   // eth_mdio
    ETH_PHY_LAN8720,     // eth_type
    ETH_CLOCK_GPIO0_IN   // eth_clk_mode
  },
 
 // WLED_ETH_QUINLED_OCTA_V4 (15) - QuinLED Dig-Octa 32-8L v4
  {
    0,                   // eth_address
    -1,                  // eth_power
    23,                  // eth_mdc
    18,                  // eth_mdio
    ETH_PHY_LAN8720,     // eth_type
    ETH_CLOCK_GPIO0_IN   // eth_clk_mode
  },

 // WLED_ETH_DOMRAEM_ETHV1 (16) - Domraem ETHV1
  {
    0,                   // eth_address
    5,                  // eth_power
    23,                  // eth_mdc
    33,                  // eth_mdio
    ETH_PHY_LAN8720,     // eth_type
    ETH_CLOCK_GPIO0_IN   // eth_clk_mode
  },

 // WLED_ETH_WESP32_RTL8201 (16) - WESP32 rev 7 and later
  {
    0,                   // eth_address
    -1,                  // eth_power
    16,                  // eth_mdc
    17,                  // eth_mdio
    ETH_PHY_RTL8201,     // eth_type
    ETH_CLOCK_GPIO0_IN   // eth_clk_mode
  }
};

bool initEthernet()
{
  static bool successfullyConfiguredEthernet = false;

  if (successfullyConfiguredEthernet) {
    // DEBUG_PRINTLN(F("initE: ETH already successfully configured, ignoring"));
    return false;
  }
  if (ethernetType == WLED_ETH_NONE) {
    return false;
  }
  if (ethernetType >= WLED_NUM_ETH_TYPES) {
    DEBUG_PRINTF_P(PSTR("initE: Ignoring attempt for invalid ethernetType (%d)\n"), (int)ethernetType);
    return false;
  }

  DEBUG_PRINTF_P(PSTR("initE: Attempting ETH config: %d\n"), (int)ethernetType);

  // Ethernet initialization should only succeed once -- else reboot required
  ethernet_settings es = ethernetBoards[ethernetType];
  managed_pin_type pinsToAllocate[10] = {
    // first six pins are non-configurable
    esp32_nonconfigurable_ethernet_pins[0],
    esp32_nonconfigurable_ethernet_pins[1],
    esp32_nonconfigurable_ethernet_pins[2],
    esp32_nonconfigurable_ethernet_pins[3],
    esp32_nonconfigurable_ethernet_pins[4],
    esp32_nonconfigurable_ethernet_pins[5],
    { (int8_t)es.eth_mdc,   true },  // [6] = MDC  is output and mandatory
    { (int8_t)es.eth_mdio,  true },  // [7] = MDIO is bidirectional and mandatory
    { (int8_t)es.eth_power, true },  // [8] = optional pin, not all boards use
    { ((int8_t)0xFE),       false }, // [9] = replaced with eth_clk_mode, mandatory
  };
  // update the clock pin....
  if (es.eth_clk_mode == ETH_CLOCK_GPIO0_IN) {
    pinsToAllocate[9].pin = 0;
    pinsToAllocate[9].isOutput = false;
  } else if (es.eth_clk_mode == ETH_CLOCK_GPIO0_OUT) {
    pinsToAllocate[9].pin = 0;
    pinsToAllocate[9].isOutput = true;
  } else if (es.eth_clk_mode == ETH_CLOCK_GPIO16_OUT) {
    pinsToAllocate[9].pin = 16;
    pinsToAllocate[9].isOutput = true;
  } else if (es.eth_clk_mode == ETH_CLOCK_GPIO17_OUT) {
    pinsToAllocate[9].pin = 17;
    pinsToAllocate[9].isOutput = true;
  } else {
    DEBUG_PRINTF_P(PSTR("initE: Failing due to invalid eth_clk_mode (%d)\n"), es.eth_clk_mode);
    return false;
  }

  constexpr size_t numPins = sizeof(pinsToAllocate)/sizeof(pinsToAllocate[0]);

  if (!PinManager::allocateMultiplePins(pinsToAllocate, numPins, PinOwner::Ethernet)) {
    DEBUG_PRINTLN(F("initE: Failed to allocate ethernet pins"));
    return false;
  }

  /*
  For LAN8720 the most correct way is to perform clean reset each time before init
  applying LOW to power or nRST pin for at least 100 us (please refer to datasheet, page 59)
  ESP_IDF > V4 implements it (150 us, lan87xx_reset_hw(esp_eth_phy_t *phy) function in
  /components/esp_eth/src/esp_eth_phy_lan87xx.c, line 280)
  but ESP_IDF < V4 does not. Lets do it:
  [not always needed, might be relevant in some EMI situations at startup and for hot resets]
  */
  #if ESP_IDF_VERSION_MAJOR==3
  if(es.eth_power>0 && es.eth_type==ETH_PHY_LAN8720) {
    pinMode(es.eth_power, OUTPUT);
    digitalWrite(es.eth_power, 0);
    delayMicroseconds(150);
    digitalWrite(es.eth_power, 1);
    delayMicroseconds(10);
  }
  #endif

  if (!ETH.begin(
                (uint8_t) es.eth_address,
                (int)     es.eth_power,
                (int)     es.eth_mdc,
                (int)     es.eth_mdio,
                (eth_phy_type_t)   es.eth_type,
                (eth_clock_mode_t) es.eth_clk_mode
                )) {
    DEBUG_PRINTLN(F("initE: ETH.begin() failed"));
    // de-allocate allocated pins
    PinManager::deallocateMultiplePins(pinsToAllocate, numPins, PinOwner::Ethernet);
    return false;
  }

  ETH.setHostname(hostName);
  if (multiWiFi[0].staticIP != (uint32_t)0x00000000 && multiWiFi[0].staticGW != (uint32_t)0x00000000) {
    ETH.config(multiWiFi[0].staticIP, multiWiFi[0].staticGW, multiWiFi[0].staticSN, dnsAddress);
  } else {
    ETH.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
  }

  successfullyConfiguredEthernet = true;
  DEBUG_PRINTLN(F("initE: *** Ethernet successfully configured! ***"));
  return true;
}
#endif

size_t sendUDPPacket(WiFiUDP& udp, IPAddress server, uint16_t port, const uint8_t* packet, size_t size) {
  if (WLED_CONNECTED && udp.beginPacket(server, port)) {
    size_t written = udp.write(packet, size);
    if (udp.endPacket())
      return written;
  }
  return 0;
}

//by https://github.com/tzapu/WiFiManager/blob/master/WiFiManager.cpp
int getSignalQuality(int rssi)
{
    int quality = 0;

    if (rssi <= -100)
    {
        quality = 0;
    }
    else if (rssi >= -50)
    {
        quality = 100;
    }
    else
    {
        quality = 2 * (rssi + 100);
    }
    return quality;
}


IPAddress resolveHostname(const char *hostname, bool blocking) {
  static std::shared_ptr<AsyncDNS> DNSlookup;
  IPAddress clnt{0,0,0,0};

  if (!hostname || *hostname == '\0') {
    DEBUG_PRINTLN(F("DNS Host name empty!"));
    return clnt;
  }
  if (clnt.fromString(hostname)) {
    DEBUG_PRINT(F("DNS Host as IP ")); DEBUG_PRINTLN(hostname);
    return clnt;
  }
  if (!WLED_CONNECTED) {
    DEBUG_PRINTLN(F("DNS Not connected!"));
    return clnt;
  }

  static const String *prevHostname = nullptr;
  if (prevHostname && prevHostname->length() != strlen(hostname) && !strcmp(prevHostname->c_str(), hostname)) return clnt; // prevent new query while previous query is still running

  String mDNSname = hostname;
  mDNSname.toLowerCase(); // make sure we have a lowercase hostname

  #ifdef ARDUINO_ARCH_ESP32
  int pos = mDNSname.indexOf(F(".local"));
  if (mDNSenabled && pos > 0) mDNSname.remove(pos); // remove .local domain if present (and anything following it)
  #endif

  // blocking/non-async query for times when we do not loop
  if (blocking) {
    int timeout = 3000; // 3 seconds timeout
    DNSlookup = AsyncDNS::query(mDNSname.c_str(), DNSlookup); // start async DNS query
    while (DNSlookup->status() == AsyncDNS::result::Busy && timeout-- > 0) {
      delay(1);
    }
    if (DNSlookup->status() == AsyncDNS::result::Success) {
      clnt = DNSlookup->getIP(); // update client IP
    }
    DNSlookup.reset(); // release object
    return clnt;
  }

  AsyncDNS::result res = DNSlookup ? DNSlookup->status() : AsyncDNS::result::Idle;
  switch (res) {
    case AsyncDNS::result::Idle:
      DEBUG_PRINTF_P(PSTR("DNS query for: %s\n"), mDNSname.c_str());
      DEBUG_PRINTF_P(PSTR(" started at %lums\n"), millis());
      DNSlookup = AsyncDNS::query(mDNSname.c_str(), DNSlookup); // start dnslookup asynchronously
      if (prevHostname) delete prevHostname;  // should not happen but just in case
      prevHostname = new String(hostname);
      break;

    case AsyncDNS::result::Busy:
      //DEBUG_PRINTLN(F("DNS busy."));
      break; // still in progress

    case AsyncDNS::result::Success:
      DEBUG_PRINTF_P(PSTR("DNS resolved to: %s\n"), DNSlookup->getIP().toString().c_str());
      DEBUG_PRINTF_P(PSTR(" finished at %lums\n"), millis());
      clnt = DNSlookup->getIP();
      DNSlookup.reset(); // release shared pointer
      if (prevHostname) {
        delete prevHostname;
        prevHostname = nullptr; // allow next name resolution
      }
      break;

    case AsyncDNS::result::Error:
      DEBUG_PRINTLN(F("DNS query failed"));
      if (DNSlookup->getErrorCount() > 6) {
        // after 6 failed attempts (30min), reset network connection as dns is probably stuck (TODO: IDF bug, should be fixed in V5)
        if (offMode) forceReconnect = true; // do not disturb while LEDs are running
        DNSlookup.reset(); // release shared pointer
        if (prevHostname) {
          delete prevHostname;
          prevHostname = nullptr; // allow next name resolution
        }
      } else {
        // Retry
        DNSlookup = AsyncDNS::query(mDNSname.c_str(), DNSlookup);
      }
      break;
  }

  return clnt;
}

// fill MAC address string with 6 bytes from mac array
void fillMAC2Str(char *str, const uint8_t *mac) {
  sprintf_P(str, PSTR("%02x%02x%02x%02x%02x%02x"), MAC2STR(mac));
  byte nul = 0;
  for (int i = 0; i < 6; i++) nul |= *mac++;  // do we have 0
  if (!nul) str[0] = '\0';                    // empty string
}

// fill MAC address array with 6 bytes from string
void fillStr2MAC(uint8_t *mac, const char *str) {
  for (int i = 0; i < 6; i++) *mac++ = 0;     // clear
  if (!str) return;                           // null string
  uint64_t MAC = strtoull(str, nullptr, 16);
  for (int i = 0; i < 6; i++) { *--mac = MAC & 0xFF; MAC >>= 8; }
}

#ifdef ARDUINO_ARCH_ESP32
// Shim class to allow access to protected members of WiFiScanClass so we can extend the timeout
namespace {
  struct WifiScanAccessor : public WiFiScanClass {
      static uint32_t& scanStarted() { return WiFiScanClass::_scanStarted; }
      static uint32_t& scanTimeout() { return WiFiScanClass::_scanTimeout; }
      static uint16_t& scanCount()  { return WiFiScanClass::_scanCount; };
  };
}
#endif

#ifndef WLED_DISABLE_ESPNOW
void initESPNow(bool resetAP) {
  if (enableESPNow) {
    stopESPNow(); // stop ESP-NOW if it was running

    if (resetAP) {
      DEBUG_PRINTLN(F("ESP-NOW init hidden AP."));
      WiFi.disconnect(true);                            // stop STA mode (stop connecting to WiFi)
      delay(5);
      if (!WiFi.softAP(apSSID, apPass, apChannel, true)) DEBUG_PRINTLN(F("WARNING! softAP failed.")); // hide AP (do not bother with initialising interfaces)
      delay(5);
    }

    int wifiMode = WiFi.getMode();
    #ifdef WLED_DEBUG
    const char *wifiModeStr;
    switch (wifiMode) {
      case WIFI_MODE_APSTA :
        wifiModeStr = "APSTA";
        break;
      case WIFI_MODE_AP :
        wifiModeStr = "AP";
        break;
      case WIFI_MODE_STA :
        wifiModeStr = "STA";
        break;
      default :
        wifiModeStr = "???";
        break;
    }
    #endif
    if (wifiMode == WIFI_MODE_NULL) return; // we need radio active

    // we have opened AP (on desired channel) so we need to initialise ESP-NOW on the same channel
    // it is going to be used as for sending AND receiving (assuming slave device has no WiFi configured)
    // if slave has WiFi configured it needs to set TEMPORARY AP to be able to search for master
    quickEspNow.onDataSent(espNowSentCB);     // see udp.cpp
    quickEspNow.onDataRcvd(espNowReceiveCB);  // see udp.cpp
    DEBUG_PRINTF_P(PSTR("ESP-NOW initing in %s mode.\n"), wifiModeStr);
    #ifdef ARDUINO_ARCH_ESP32
    quickEspNow.setWiFiBandwidth(WIFI_IF_AP, WIFI_BW_HT20); // Only needed for ESP32 in case you need coexistence with ESP8266 in the same network
    #endif //ESP32
    bool espNowOK;
    if (wifiMode & WIFI_MODE_STA) espNowOK = quickEspNow.begin(255, WIFI_IF_STA, false);       // we are in STA/APSTA mode (asynchronous)
    else                          espNowOK = quickEspNow.begin(apChannel, WIFI_IF_AP, false);  // Same channel must be used for both AP and ESP-NOW
    statusESPNow = espNowOK ? ESP_NOW_STATE_ON : ESP_NOW_STATE_ERROR;
    channelESPNow = apChannel;
    DEBUG_PRINTF_P(PSTR("ESP-NOW %s inited in %s mode (channel: %d/%d).\n"), espNowOK ? "" : "NOT", wifiModeStr, WiFi.channel(), (int)apChannel);
  }
}

void stopESPNow() {
  if (statusESPNow == ESP_NOW_STATE_ON) {
    quickEspNow.stop();
    statusESPNow = ESP_NOW_STATE_UNINIT;
    DEBUG_PRINTLN(F("ESP-NOW stopped."));
  }
}

void sendESPNowHeartBeat() {
  if (WiFi.getMode() == WIFI_MODE_NULL || statusESPNow != ESP_NOW_STATE_ON) return; // no WiFi or not trying to connect, do not send heartbeat
  const unsigned long now = millis();
  // send ESP-NOW beacon every 2s if we are in sync mode (AKA master device) regardless of STA or AP mode
  // beacon will contain current/intended channel and local time (for loose synchronisation purposes)
  if (enableESPNow && useESPNowSync && sendNotificationsRT && now > scanESPNow) {
    EspNowBeacon buffer = {{'W','L','E','D'}, 0, (uint8_t)WiFi.channel(), toki.second(), {0}};
    quickEspNow.send(ESPNOW_BROADCAST_ADDRESS, reinterpret_cast<uint8_t*>(&buffer), sizeof(buffer));
    scanESPNow = now + 2000; // we will use scanESPNow as a timer for heartbeat (will also help when disconnect happens)
    DEBUG_PRINTF_P(PSTR("ESP-NOW beacon on channel %d.\n"), WiFi.channel());
  }
}
#endif


// performs asynchronous scan for available networks (which may take couple of seconds to finish)
// returns configured WiFi ID with the strongest signal (or default if no configured networks available)
int findWiFi(bool doScan) {
  if (multiWiFi.size() <= 1) {
    DEBUG_PRINTF_P(PSTR("WiFi: Defaulf SSID (%s) used.\n"), multiWiFi[0].clientSSID);
    return 0;
  }

  int status = WiFi.scanComplete(); // complete scan may take as much as several seconds (usually <6s with not very crowded air)

  if (doScan || status == WIFI_SCAN_FAILED) {
    DEBUG_PRINTF_P(PSTR("WiFi: Scan started. @ %lus\n"), millis()/1000);
    WiFi.disconnect(); // make sure we're not trying to reconnect to a network while scanning
    status = WiFi.scanNetworks(true);  // start scanning in asynchronous mode (will delete old scan)
#ifdef ARDUINO_ARCH_ESP32    
    // the Arduino core can be overly aggressive with its scan timeout if we're busy with the CPU.  Be more generous.
    if (status == WIFI_SCAN_RUNNING) {
      WifiScanAccessor::scanTimeout() += 5000;
    }
#endif
  }
  
  if (status >= 0) {   // status contains number of found networks (including duplicate SSIDs with different BSSID)
    DEBUG_PRINTF_P(PSTR("WiFi: Found %d SSIDs. @ %lus\n"), status, millis()/1000);
    int rssi = -9999;
    int selected = selectedWiFi;
    for (int o = 0; o < status; o++) {
      DEBUG_PRINTF_P(PSTR(" SSID: %s (BSSID: %s) RSSI: %ddB\n"), WiFi.SSID(o).c_str(), WiFi.BSSIDstr(o).c_str(), WiFi.RSSI(o));
      for (unsigned n = 0; n < multiWiFi.size(); n++) {
        if (!strcmp(WiFi.SSID(o).c_str(), multiWiFi[n].clientSSID)) {
          bool foundBSSID = memcmp(multiWiFi[n].bssid, WiFi.BSSID(o), 6) == 0;
          // find the WiFi with the strongest signal (but keep priority of entry if signal difference is not big)
          // essentially give a bonus to higher priority wifis
          if (foundBSSID || ((WiFi.RSSI(o) + ((int)n < selected ? 10 : 0)) > rssi)) {
            rssi = foundBSSID ? 0 : WiFi.RSSI(o); // RSSI is only ever negative
            selected = n;
          }
          break;
        }
      }
    }
    DEBUG_PRINTF_P(PSTR("WiFi: Selected SSID: %s RSSI: %ddB\n"), multiWiFi[selected].clientSSID, rssi);
    return selected+1;
  }
  //DEBUG_PRINTF_P(PSTR("WiFi scan running: %d. @ %lus\n"), status, millis()/1000);
  return status; // scan is still running or there was an error
}


bool isWiFiConfigured() {
  return multiWiFi.size() > 1 || (strlen(multiWiFi[0].clientSSID) >= 1 && strcmp_P(multiWiFi[0].clientSSID, PSTR(DEFAULT_CLIENT_SSID)) != 0);
}

#if defined(ESP8266)
  #define ARDUINO_EVENT_WIFI_AP_STADISCONNECTED WIFI_EVENT_SOFTAPMODE_STADISCONNECTED
  #define ARDUINO_EVENT_WIFI_AP_STACONNECTED    WIFI_EVENT_SOFTAPMODE_STACONNECTED
  #define ARDUINO_EVENT_WIFI_STA_GOT_IP         WIFI_EVENT_STAMODE_GOT_IP
  #define ARDUINO_EVENT_WIFI_STA_CONNECTED      WIFI_EVENT_STAMODE_CONNECTED
  #define ARDUINO_EVENT_WIFI_STA_DISCONNECTED   WIFI_EVENT_STAMODE_DISCONNECTED
  #define ARDUINO_EVENT_WIFI_AP_PROBEREQRECVED  WIFI_EVENT_SOFTAPMODE_PROBEREQRECVED
#elif defined(ARDUINO_ARCH_ESP32) && !defined(ESP_ARDUINO_VERSION_MAJOR) //ESP_IDF_VERSION_MAJOR==3
  // not strictly IDF v3 but Arduino core related
  #define ARDUINO_EVENT_WIFI_AP_STADISCONNECTED SYSTEM_EVENT_AP_STADISCONNECTED
  #define ARDUINO_EVENT_WIFI_AP_STACONNECTED    SYSTEM_EVENT_AP_STACONNECTED
  #define ARDUINO_EVENT_WIFI_STA_LOST_IP        SYSTEM_EVENT_STA_LOST_IP
  #define ARDUINO_EVENT_WIFI_STA_GOT_IP         SYSTEM_EVENT_STA_GOT_IP
  #define ARDUINO_EVENT_WIFI_STA_CONNECTED      SYSTEM_EVENT_STA_CONNECTED
  #define ARDUINO_EVENT_WIFI_STA_DISCONNECTED   SYSTEM_EVENT_STA_DISCONNECTED
  #define ARDUINO_EVENT_WIFI_AP_START           SYSTEM_EVENT_AP_START
  #define ARDUINO_EVENT_WIFI_AP_STOP            SYSTEM_EVENT_AP_STOP
  #define ARDUINO_EVENT_WIFI_AP_PROBEREQRECVED  SYSTEM_EVENT_AP_PROBEREQRECVED
  #define ARDUINO_EVENT_WIFI_SCAN_DONE          SYSTEM_EVENT_SCAN_DONE
  #define ARDUINO_EVENT_ETH_START               SYSTEM_EVENT_ETH_START
  #define ARDUINO_EVENT_ETH_CONNECTED           SYSTEM_EVENT_ETH_CONNECTED
  #define ARDUINO_EVENT_ETH_DISCONNECTED        SYSTEM_EVENT_ETH_DISCONNECTED
  #define ARDUINO_EVENT_ETH_GOT_IP              SYSTEM_EVENT_ETH_GOT_IP
#endif

//handle Ethernet connection event
// WARNING: Events may be triggered *after* WLED's loop() has already processed handleConnection()
// so acting on events may lead to race condition with loop()'s handleConnection()
// the best way to solve this is to employ semaphores that will trigger actions from within loop()
void WiFiEvent(WiFiEvent_t event)
{
  switch (event) {
    case ARDUINO_EVENT_WIFI_AP_STADISCONNECTED:
      // AP client disconnected
      //#ifdef ESP8266
      //int apClients = wifi_softap_get_station_num();
      //#else
      //wifi_sta_list_t stationList;
      //esp_wifi_ap_get_sta_list(&stationList);
      //int apClients = stationList.num;
      //#endif
      if (apClients > 0) apClients--;
      if (apClients == 0 && isWiFiConfigured()) forceReconnect = true; // no clients reconnect WiFi if awailable
      DEBUG_PRINTF_P(PSTR("WiFi-E: AP Client Disconnected (%d) @ %lus.\n"), (int)apClients, millis()/1000);
      break;
    case ARDUINO_EVENT_WIFI_AP_STACONNECTED:
      // AP client connected
      //#ifdef ESP8266
      //int apClients = wifi_softap_get_station_num();
      //#else
      //wifi_sta_list_t stationList;
      //esp_wifi_ap_get_sta_list(&stationList);
      //int apClients = stationList.num;
      //#endif
      apClients++;
      DEBUG_PRINTF_P(PSTR("WiFi-E: AP Client Connected (%d) @ %lus.\n"), (int)apClients, millis()/1000);
      break;
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      wasConnected = true;
      DEBUG_PRINT(F("WiFi-E: IP address: ")); DEBUG_PRINT(Network.localIP());
      DEBUG_PRINT(F(" @ ")); DEBUG_PRINT(millis()/1000); DEBUG_PRINTLN('s');
      break;
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      // followed by IDLE and SCAN_DONE
      DEBUG_PRINTF_P(PSTR("WiFi-E: Connected! @ %lus\n"), millis()/1000);
      #ifdef ARDUINO_ARCH_ESP32
      esp_wifi_set_storage(WIFI_STORAGE_RAM); // disable further updates of NVM credentials to prevent wear on flash (same as WiFi.persistent(false) but updates immediately, arduino wifi deficiency workaround)
      WiFi.persistent(false);                 // we also need to update WiFi's internal status
      #endif
      #ifdef WLED_DEBUG
      WiFi.printDiag(DEBUGOUT);
      #endif
      #ifndef WLED_DISABLE_ESPNOW
      heartbeatESPNow = 0;
      scanESPNow = millis() + 30000;    // postpone heartbeat generation for a few seconds (may be overriden in WLED::connected())
      #endif
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      // may be called *after* loop() has called handleConnection() with WiFi disconnected!
      DEBUG_PRINTF_P(PSTR("WiFi-E: Disconnected! @ %lus\n"), millis()/1000);
      /*
      if (interfacesInited) {
        interfacesInited = false;
        if (multiWiFi.size() > 1 && WiFi.scanComplete() >= 0)
          findWiFi(true);               // reinit WiFi scan (this may add ~6s connection delay but will select best SSID)
        forceReconnect = true;          // force reconnect
        #ifndef WLED_DISABLE_ESPNOW
        heartbeatESPNow = 0;
        scanESPNow = millis() + 30000;  // postpone scan for master for 30s after disconnect (give auto reconnect enough time to reconnect)
        #endif
      }
      */
      break;
  #ifdef ARDUINO_ARCH_ESP32
    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      // lost IP event happens when AP is established (and STA was previously connected)
      DEBUG_PRINTF_P(PSTR("WiFi-E: Lost IP. @ %lus\n"), millis()/1000);
      #ifndef WLED_DISABLE_ESPNOW
      // force ESP-NOW scan
      scanESPNow = millis() + 5000;    // postpone heartbeat generation for a few seconds (may be overriden in WLED::connected())
      #endif
      break;
    #ifdef WLED_USE_ETHERNET
    case ARDUINO_EVENT_ETH_GOT_IP:
      DEBUG_PRINTF_P(PSTR("ETH-E: Got IP: %s. @ %lus\n"), Network.localIP().toString().c_str(), millis()/1000);
      wasConnected = true;
      // ESP-NOW requires active radio (STA or AP) to function (see wled#4703)
      // if we want to disable radio entirely, we need to stop ESP-NOW
      // this prevents Ethernet device to be ESP-NOW broadcaster or receiver
      // if we want Ethernet device to be ESP-NOW master/broadcaster/receiver,
      // we need to open hidden AP after Ethernet is active
      // (done in WLED::connected())
      if (apActive) WLED::instance().stopAP(true);  // stop AP & ESP-NOW
      #ifndef WLED_DISABLE_ESPNOW
      else stopESPNow();                // we are going to stop radio so stop ESP-NOW
      #endif
      WiFi.disconnect(true);            // disable SSID scanning/connecting
      WiFi.softAPdisconnect(true);      // disengage AP mode
      staActive = false;                // disable STA mode
      apActive = false;                 // no regular AP available
      WiFi.mode(WIFI_MODE_NULL);        // disable radio entirely (should be done above, but just-in-case)
      delay(5);
      break;
    case ARDUINO_EVENT_ETH_DISCONNECTED:
      DEBUG_PRINTF_P(PSTR("ETH-E: Disconnected. @ %lus\n"), millis()/1000);
      // This doesn't really affect ethernet per se,
      // as it's only configured once.  Rather, it
      // may be necessary to reconnect the WiFi when
      // ethernet disconnects, as a way to provide
      // alternative access to the device.
      #ifndef WLED_DISABLE_ESPNOW
      stopESPNow();                   // we are going to (re)start radio so stop ESP-NOW
      #endif
      interfacesInited = false;
      if (isWiFiConfigured()) {
        WiFi.softAPdisconnect(true);  // disengage eventual hidden AP mode
        WiFi.enableSTA(true);         // start connecting to last connected SSID
        findWiFi(true);               // reinit WiFi scan
        staActive = true;
        forceReconnect = true;
      } else {
        showWelcomePage = true;
        WLED::instance().initAP();    // open AP so we can control/configure WLED
      }
      break;
    #endif
  #endif
#ifdef WLED_DEBUG
  #ifdef ARDUINO_ARCH_ESP32
    case ARDUINO_EVENT_WIFI_SCAN_DONE:
      // also triggered when connected to selected SSID
      DEBUG_PRINTF_P(PSTR("WiFi-E: SSID scan completed. @ %lus\n"), millis()/1000);
      break;
    case ARDUINO_EVENT_WIFI_STA_START:
      DEBUG_PRINTF_P(PSTR("WiFi-E: STA Started. @ %lus\n"), millis()/1000);
      break;
    case ARDUINO_EVENT_WIFI_STA_STOP:
      DEBUG_PRINTF_P(PSTR("WiFi-E: STA Stopped. @ %lus\n"), millis()/1000);
      break;
    case ARDUINO_EVENT_WIFI_AP_START:
      DEBUG_PRINTF_P(PSTR("WiFi-E: AP Started. @ %lus\n"), millis()/1000);
      break;
    case ARDUINO_EVENT_WIFI_AP_STOP:
      DEBUG_PRINTF_P(PSTR("WiFi-E: AP Stopped. @ %lus\n"), millis()/1000);
      break;
    #ifdef WLED_USE_ETHERNET
    case ARDUINO_EVENT_ETH_START:
      DEBUG_PRINTF_P(PSTR("ETH-E: Started. @ %lus\n"), millis()/1000);
      break;
    case ARDUINO_EVENT_ETH_CONNECTED:
      DEBUG_PRINTF_P(PSTR("ETH-E: Connected. @ %lus\n"), millis()/1000);
      break;
    #endif
  #endif
    case ARDUINO_EVENT_WIFI_AP_PROBEREQRECVED: break;
    default:
      DEBUG_PRINTF_P(PSTR("WiFi-E: Unhandled event %d @ %lus\n"), (int)event, millis()/1000);
      break;
#endif
  }
}

