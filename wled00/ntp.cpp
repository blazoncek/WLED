#include "src/dependencies/timezone/Timezone.h"
#include "wled.h"

#ifdef ESP8266
  #include <sntp.h>
#else
  #include <esp_sntp.h>
#endif

// forward declarations
static void sendNTPPacket();
static bool checkNTPResponse();

// WARNING: may cause errors in sunset calculations on ESP8266, see #3400
// building with `-D WLED_USE_REAL_MATH` will prevent those errors at the expense of flash and RAM

/*
 * Acquires time from NTP server
 */

static unsigned long ntpPacketSentTime = 0UL;
static byte lastTimerMinute = 0;

//#define WLED_DEBUG_NTP
#define NTP_SYNC_INTERVAL 42000UL //Get fresh NTP time about twice per day

static Timezone* tz;

#define TZ_INIT 255
static byte tzCurrent = TZ_INIT; //uninitialized

// workaround to put all strings into PROGMEM
static const char _utc[]    PROGMEM = "UTC";
static const char _gmt[]    PROGMEM = "GMT/BST";
static const char _cet[]    PROGMEM = "CET/CEST";
static const char _eet[]    PROGMEM = "EET/EEST";
static const char _us_est[] PROGMEM = "US-EST/EDT";
static const char _us_cst[] PROGMEM = "US-CST/CDT";
static const char _us_mst[] PROGMEM = "US-MST/MDT";
static const char _us_az[]  PROGMEM = "US-AZ";
static const char _us_pst[] PROGMEM = "US-PST/PDT";
static const char _cst[]    PROGMEM = "CST (AWST, PHST)";
static const char _jst[]    PROGMEM = "JST (KST)";
static const char _aest[]   PROGMEM = "AEST/AEDT";
static const char _nzst[]   PROGMEM = "NZST/NZDT";
static const char _nkst[]   PROGMEM = "North Korea";
static const char _ist[]    PROGMEM = "IST (India)";
static const char _ca_sk[]  PROGMEM = "CA-Saskatchewan";
static const char _acst[]   PROGMEM = "ACST";
static const char _acst2[]  PROGMEM = "ACST/ACDT";
static const char _hst[]    PROGMEM = "HST (Hawaii)";
static const char _novt[]   PROGMEM = "NOVT (Novosibirsk)";
static const char _akst[]   PROGMEM = "AKST/AKDT (Anchorage)";
static const char _mxcst[]  PROGMEM = "MX-CST";
static const char _pkt[]    PROGMEM = "PKT (Pakistan)";
static const char _brt[]    PROGMEM = "BRT (Brasília)";
static const char _awst[]   PROGMEM = "AWST (Perth)";

using tz_data = std::tuple<const char*, const TimeChangeRule, const TimeChangeRule>;
static const tz_data TZ_TABLE[] PROGMEM = {
  tz_data{
    _utc,
    {Last, Sun, Mar, 1, 0}, // UTC
    {Last, Sun, Mar, 1, 0}  // Same
  },
  tz_data{
    _gmt,
    {Last, Sun, Mar, 1, 60},      //British Summer Time
    {Last, Sun, Oct, 2, 0}       //Standard Time
  },
  tz_data{
    _cet,
    {Last, Sun, Mar, 2, 120},     //Central European Summer Time
    {Last, Sun, Oct, 3, 60}      //Central European Standard Time
  },
  tz_data{
    _eet,
    {Last, Sun, Mar, 3, 180},     //East European Summer Time
    {Last, Sun, Oct, 4, 120}     //East European Standard Time
  },
  tz_data{
    _us_est,
    {Second, Sun, Mar, 2, -240},  //EDT = UTC - 4 hours
    {First,  Sun, Nov, 2, -300}  //EST = UTC - 5 hours
  },
  tz_data{
    _us_cst,
    {Second, Sun, Mar, 2, -300},  //CDT = UTC - 5 hours
    {First,  Sun, Nov, 2, -360}  //CST = UTC - 6 hours
  },
  tz_data{
    _us_mst,
    {Second, Sun, Mar, 2, -360},  //MDT = UTC - 6 hours
    {First,  Sun, Nov, 2, -420}  //MST = UTC - 7 hours
  },
  tz_data{
    _us_az,
    {First,  Sun, Nov, 2, -420},  //MST = UTC - 7 hours
    {First,  Sun, Nov, 2, -420}  //MST = UTC - 7 hours
  },
  tz_data{
    _us_pst,
    {Second, Sun, Mar, 2, -420},  //PDT = UTC - 7 hours
    {First,  Sun, Nov, 2, -480}  //PST = UTC - 8 hours
  },
  tz_data{
    _cst,
    {Last, Sun, Mar, 1, 480},     //CST = UTC + 8 hours
    {Last, Sun, Mar, 1, 480}
  },
  tz_data{
    _jst,
    {Last, Sun, Mar, 1, 540},     //JST = UTC + 9 hours
    {Last, Sun, Mar, 1, 540}
  },
  tz_data{
    _aest,
    {First,  Sun, Oct, 2, 660},   //AEDT = UTC + 11 hours
    {First,  Sun, Apr, 3, 600}   //AEST = UTC + 10 hours
  },
  tz_data{
    _nzst,
    {Last,   Sun, Sep, 2, 780},   //NZDT = UTC + 13 hours
    {First,  Sun, Apr, 3, 720}   //NZST = UTC + 12 hours
  },
  tz_data{
    _nkst,
    {Last, Sun, Mar, 1, 510},     //Pyongyang Time = UTC + 8.5 hours
    {Last, Sun, Mar, 1, 510}
  },
  tz_data{
    _ist,
    {Last, Sun, Mar, 1, 330},     //India Standard Time = UTC + 5.5 hours
    {Last, Sun, Mar, 1, 330}
  },
  tz_data{
    _ca_sk,
    {First,  Sun, Nov, 2, -360},  //CST = UTC - 6 hours
    {First,  Sun, Nov, 2, -360}
  },
  tz_data{
    _acst,
    {First, Sun, Apr, 3, 570},   //ACST = UTC + 9.5 hours
    {First, Sun, Apr, 3, 570}
  },
  tz_data{
    _acst2,
    {First, Sun, Oct, 2, 630},   //ACDT = UTC + 10.5 hours
    {First, Sun, Apr, 3, 570}   //ACST = UTC + 9.5 hours
  },
  tz_data{
    _hst,
    {Last, Sun, Mar, 1, -600},   //HST =  UTC - 10 hours
    {Last, Sun, Mar, 1, -600}
  },
  tz_data{
    _novt,
    {Last, Sun, Mar, 1, 420},     //CST = UTC + 7 hours
    {Last, Sun, Mar, 1, 420}
  },
  tz_data{
    _akst,
    {Second, Sun, Mar, 2, -480},  //AKDT = UTC - 8 hours
    {First, Sun, Nov, 2, -540}   //AKST = UTC - 9 hours
  },
  tz_data{
    _mxcst,
    {First, Sun, Apr, 2, -360},  //CST = UTC - 6 hours
    {First, Sun, Apr, 2, -360}
  },
  tz_data{
    _pkt,
    {Last, Sun, Mar, 1, 300},     //Pakistan Standard Time = UTC + 5 hours
    {Last, Sun, Mar, 1, 300}
  },
  tz_data{
    _brt,
    {Last, Sun, Mar, 1, -180},    //Brasília Standard Time = UTC - 3 hours
    {Last, Sun, Mar, 1, -180}
  },
  tz_data{
    _awst,
    {Last, Sun, Mar, 1, 480},     //AWST = UTC + 8 hours
    {Last, Sun, Mar, 1, 480}      //AWST = UTC + 8 hours (no DST)
  }
};

#ifndef WLED_NO_CUSTOM_TIMEZONE
/*
bool posixTimezone(TimeChangeRule &dst, TimeChangeRule &std) {
  // example: "Europe/Ljubljana":"CET-1CEST,M3.5.0,M10.5.0/3"
}
*/

static const char __weeks[] PROGMEM = "LasFirSecThiFou";
static char _week[4];

static const char* weekShortStr(uint8_t dow) {
   if (dow > 4) {
    DEBUG_PRINTF_P(PSTR("TZ Error: JSON week parsing. (%d)"), (int)dow);
    dow = 0;
   }
   uint8_t index = dow*3;
   for (int i=0; i < 3; i++) _week[i] = pgm_read_byte(&(__weeks[index + i]));  
   _week[3] = 0; 
   return _week;
}

bool jsonTimezone(TimeChangeRule &dst, TimeChangeRule &std) {
  // example: {"dst":{"w":0,"dow":1,"m":3,"h":1,"off":60},"std":{"w":0,"dow":1,"m":10,"h":1,"off":0}}
  // example: {"dst":{"w":"Last","dow":"Sun","m":"Mar","h":1,"off":60},"std":{"w":"Last","dow":"Sun","m":"Oct","h":1,"off":0}}
  bool success = false;
  DEBUG_PRINTLN(F("Reading timezone form JSON file"));
  StaticJsonDocument<384> doc;
  StaticJsonDocument<64> filter;
  filter["dst"] = true;
  filter["std"] = true;
  if (readJSONFromFile(PSTR("/timezone.json"), &doc, &filter)) {
    JsonObject o = doc.as<JsonObject>();
    if (!(o["dst"].isNull() || o["std"].isNull())) {
      // fill default values from UTC in case of missing data
      memcpy_P(&dst, &std::get<1>(TZ_TABLE[0]), sizeof(TimeChangeRule));
      memcpy_P(&std, &std::get<2>(TZ_TABLE[0]), sizeof(TimeChangeRule));

      if (!o["dst"]["w"].isNull() && o["dst"]["w"].is<const char*>())
        for (int i=0; i<5; i++) {
          if (strncmp(weekShortStr(i), o["dst"]["w"].as<const char*>(), 3) == 0) {
            dst.week = i;
            break;
          }
        }
      else dst.week = max(min(o["dst"]["w"] | 0, 4), 0);
      if (!o["dst"]["dow"].isNull() && o["dst"]["dow"].is<const char*>())
        for (int i=0; i<7; i++) {
          if (strncmp(dayShortStr(i+1), o["dst"]["dow"].as<const char*>(), 3) == 0) {
            dst.dow = i+1;
            break;
          }
        }
      else dst.dow = max(min(o["dst"]["dow"] | 1, 7), 1);
      if (!o["dst"]["m"].isNull() && o["dst"]["m"].is<const char*>())
        for (int i=0; i<12; i++) {
          if (strncmp(monthShortStr(i+1), o["dst"]["m"].as<const char*>(), 3) == 0) {
            dst.month = i+1;
            break;
          }
        }
      else dst.month = max(min(o["dst"]["m"] | 3, 12), 1);
      dst.hour   = max(min(o["dst"]["h"]   | 1, 23), 0);
      dst.offset = max(min(o["dst"]["off"] | 0, 1440), -1440);

      if (!o["std"]["w"].isNull() && o["std"]["w"].is<const char*>())
        for (int i=0; i<5; i++) {
          if (strncmp(weekShortStr(i), o["std"]["w"].as<const char*>(), 3) == 0) {
            std.week = i;
            break;
          }
        }
      else std.week = max(min(o["std"]["w"] | 0, 4), 0);
      if (!o["std"]["dow"].isNull() && o["std"]["dow"].is<const char*>())
        for (int i=0; i<7; i++) {
          if (strncmp(dayShortStr(i+1), o["std"]["dow"].as<const char*>(), 3) == 0) {
            std.dow = i+1;
            break;
          }
        }
      else std.dow = max(min(o["std"]["dow"] | 1, 7), 1);
      if (!o["std"]["m"].isNull() && o["std"]["m"].is<const char*>())
        for (int i=0; i<12; i++) {
          if (strncmp(monthShortStr(i+1), o["std"]["m"].as<const char*>(), 3) == 0) {
            std.month = i+1;
            break;
          }
        }
      else std.month = max(min(o["std"]["m"] | 3, 12), 1);
      std.hour   = max(min(o["std"]["h"]   | 1, 23), 0);
      std.offset = max(min(o["std"]["off"] | 0, 1440), -1440);

      success = true;
      DEBUG_PRINTLN(F("... was successful."));
    }
  }
  return success;
}
#endif

void updateTimezone() {
  bool customTZ = false;
  delete tz;
  TimeChangeRule tcrDaylight, tcrStandard;
  auto tz_table_entry = currentTimezone;
  if (tz_table_entry >= countof(TZ_TABLE)) {
    tz_table_entry = 0;
    #ifndef WLED_NO_CUSTOM_TIMEZONE
    customTZ = jsonTimezone(tcrDaylight, tcrStandard);
    #endif
  }
  tzCurrent = currentTimezone;
  if (!customTZ) {
    memcpy_P(&tcrDaylight, &std::get<1>(TZ_TABLE[tz_table_entry]), sizeof(tcrDaylight));
    memcpy_P(&tcrStandard, &std::get<2>(TZ_TABLE[tz_table_entry]), sizeof(tcrStandard));
  }
  tz = new Timezone(tcrDaylight, tcrStandard);
}

String getTZNamesJSONString() {
  String names = "[";
  names.reserve(512); // prevent heap fragmentation by allocating needed space upfront
  for (size_t i = 0; i < countof(TZ_TABLE); i++) {
    // the following is shorter code than sprintf()
    names += '"';
    names += FPSTR(std::get<0>(TZ_TABLE[i]));
    names += '"';
    names += ',';
  }
  #ifndef WLED_NO_CUSTOM_TIMEZONE
  names += F("\"Custom (JSON)\"]");
  #else
  names.setCharAt(names.length()-1, ']'); // replace last comma with bracket
  #endif
  return names;
}

void handleTime() {
  handleNetworkTime();

  toki.millisecond();
  toki.setTick();

  if (toki.isTick()) //true only in the first loop after a new second started
  {
    #ifdef WLED_DEBUG_NTP
    Serial.print(F("TICK! "));
    toki.printTime(toki.getTime());
    #endif
    updateLocalTime();
    // check timers every minute
    if (lastTimerMinute != minute(localTime)) checkTimers();
    checkCountdown();
  }
}

void handleNetworkTime()
{
  unsigned long now = millis();
  // is it time to send NTP request?
  if (ntpEnabled && ntpConnected && now > ntpNextSyncTime && WLED_CONNECTED) {
    // did millis() overflow yet?
    if (ntpNextSyncTime && ntpNextSyncTime < (1000*NTP_SYNC_INTERVAL) && millis() > (1000*NTP_SYNC_INTERVAL)) return;

    // retry every 10s
    if (now - ntpPacketSentTime > 10000) {
      #ifdef ARDUINO_ARCH_ESP32   // I had problems using udp.flush() on 8266
      do { ntpUdp.flush(); } while (ntpUdp.parsePacket() > 0); // discard any existing packets
      #endif
      sendNTPPacket(); // does not update ntpPacketSentTime until DNS is resolved and packet sent
    }

    if (checkNTPResponse()) {
      // we've got response and set time, update next request
      ntpNextSyncTime = now + (1000*NTP_SYNC_INTERVAL);
      // did we overflow? it doesn't matter, millis() will overflow as well soon, check done above
    }
  }
}

static void sendNTPPacket()
{
  // NTP time is requested twice a day so no need to cache IP address
  IPAddress ntpServerIP{0,0,0,0};

  // Read the NTP server IP populated by DHCP (index 0)
#ifdef ESP8266
  const ip_addr_t* ntpAddr = sntp_getserver(0);
  if (ntpPreferDHCP && ntpAddr != nullptr && !ip_addr_isany(ntpAddr)) {
    ntpServerIP = IPAddress(ip4_addr_get_u32(ip_2_ip4(ntpAddr)));
    DEBUG_PRINT(F("DHCP NTP Server received: "));
    DEBUG_PRINTLN(ntpServerIP);
  } else {
    DEBUG_PRINTLN(F("No NTP server received from DHCP."));
    ntpServerIP = resolveHostname(ntpServerName, false); // non-blocking query
  }
#else
  const ip_addr_t* ntpAddr = esp_sntp_getserver(0);
  if (ntpPreferDHCP && ntpAddr != nullptr && !ip_addr_isany(ntpAddr)) {
    ntpServerIP = IPAddress(ntpAddr->u_addr.ip4.addr);
    DEBUG_PRINT(F("DHCP NTP Server received: "));
    DEBUG_PRINTLN(ntpServerIP);
  } else {
    DEBUG_PRINTLN(F("No NTP server received from DHCP."));
    ntpServerIP = resolveHostname(ntpServerName, false); // non-blocking query
  }
#endif

  if (!ntpServerIP.isV4() || ntpServerIP == (uint32_t)0) return; // unresolved address/nothing to do

  DEBUG_PRINT(F("send NTP to ")); DEBUG_PRINTLN(ntpServerIP);
  byte pbuf[NTP_PACKET_SIZE];
  memset(pbuf, 0, NTP_PACKET_SIZE);

  pbuf[ 0] = 0b11100011;  // LI, Version, Mode
  pbuf[ 1] = 0;           // Stratum, or type of clock
  pbuf[ 2] = 6;           // Polling Interval
  pbuf[ 3] = 0xEC;        // Peer Clock Precision
  // 8 bytes of zero for Root Delay & Root Dispersion
  pbuf[12] = 49;
  pbuf[13] = 0x4E;
  pbuf[14] = 49;
  pbuf[15] = 52;

  sendUDPPacket(ntpUdp, ntpServerIP, 123, pbuf, NTP_PACKET_SIZE); //NTP requests are to port 123

  ntpPacketSentTime = millis();
}

static bool isValidNtpResponse(const byte * ntpPacket) {
  // Perform a few validity checks on the packet
  //   based on https://github.com/taranais/NTPClient/blob/master/NTPClient.cpp
  if((ntpPacket[0] & 0b11000000) == 0b11000000) return false; //reject LI=UNSYNC
  // if((ntpPacket[0] & 0b00111000) >> 3 < 0b100) return false; //reject Version < 4
  if((ntpPacket[0] & 0b00000111) != 0b100)      return false; //reject Mode != Server
  if((ntpPacket[1] < 1) || (ntpPacket[1] > 15)) return false; //reject invalid Stratum
  if( ntpPacket[16] == 0 && ntpPacket[17] == 0 &&
      ntpPacket[18] == 0 && ntpPacket[19] == 0 &&
      ntpPacket[20] == 0 && ntpPacket[21] == 0 &&
      ntpPacket[22] == 0 && ntpPacket[23] == 0)               //reject ReferenceTimestamp == 0
    return false;

  return true;
}

static bool checkNTPResponse()
{
  int cb = ntpUdp.parsePacket();
  if (cb < NTP_MIN_PACKET_SIZE) {
    #ifdef ARDUINO_ARCH_ESP32   // I had problems using udp.flush() on 8266
    if (cb > 0) ntpUdp.flush();  // this avoids memory leaks on esp32
    #endif
    return false;
  }

  uint32_t ntpPacketReceivedTime = millis();
  DEBUG_PRINTF_P(PSTR("NTP recv, l=%d\n"), cb);
  byte pbuf[NTP_PACKET_SIZE];
  ntpUdp.read(pbuf, NTP_PACKET_SIZE); // read the packet into the buffer
  if (cb > NTP_PACKET_SIZE) ntpUdp.flush(); // discard any excess
  if (!isValidNtpResponse(pbuf)) return false;  // verify we have a valid response to client

  Toki::Time arrived  = toki.fromNTP(pbuf + 32);
  Toki::Time departed = toki.fromNTP(pbuf + 40);
  if (departed.sec == 0) return false;
  //basic half roundtrip estimation
  uint32_t serverDelay = toki.msDifference(arrived, departed);
  uint32_t offset = (ntpPacketReceivedTime - ntpPacketSentTime - serverDelay) >> 1;
  #ifdef WLED_DEBUG_NTP
  //the time the packet departed the NTP server
  toki.printTime(departed);
  #endif

  toki.adjust(departed, offset);
  toki.setTime(departed, TOKI_TS_NTP);

  #ifdef WLED_DEBUG_NTP
  Serial.print("Arrived: ");
  toki.printTime(arrived);
  Serial.print("Time: ");
  toki.printTime(departed);
  Serial.print("Roundtrip: ");
  Serial.println(ntpPacketReceivedTime - ntpPacketSentTime);
  Serial.print("Offset: ");
  Serial.println(offset);
  Serial.print("Serverdelay: ");
  Serial.println(serverDelay);
  #endif

  if (countdownTime - toki.second() > 0) countdownOverTriggered = false;
  // if time changed re-calculate sunrise/sunset
  updateLocalTime();
  calculateSunriseAndSunset();
  return true;
}

time_t getLocalTimeFromUTC(time_t utcTime) {
  if (currentTimezone != tzCurrent) updateTimezone();
  return tz->toLocal(utcTime);
}

void updateLocalTime()
{
  localTime = getLocalTimeFromUTC(toki.second() + utcOffsetSecs);
}

void getTimeString(char* out)
{
  updateLocalTime();
  byte hr = hour(localTime);
  if (useAMPM)
  {
    if (hr > 11) hr -= 12;
    if (hr == 0) hr  = 12;
  }
  sprintf_P(out,PSTR("%i-%i-%i, %02d:%02d:%02d"),year(localTime), month(localTime), day(localTime), hr, minute(localTime), second(localTime));
  if (useAMPM)
  {
    strcat_P(out,PSTR(" "));
    strcat(out,(hour(localTime) > 11)? "PM":"AM");
  }
}

void setCountdown()
{
  if (currentTimezone != tzCurrent) updateTimezone();
  countdownTime = tz->toUTC(getUnixTime(countdownHour, countdownMin, countdownSec, countdownDay, countdownMonth, countdownYear));
  if (toki.second() < countdownTime) countdownOverTriggered = false;  // the condition is invalid at boot time as NTP is not used yet
  DEBUG_PRINTF_P(PSTR("Countdown time set to %lu seconds\n"), countdownOverTriggered ? 0UL : countdownTime);
}

//returns true if countdown just over
bool checkCountdown()
{
  if (!countdownMode || countdownOverTriggered) return false;
  if (toki.second() > countdownTime && !countdownOverTriggered) {
    long diff = countdownTime - toki.second();
    if (macroCountdown != 0 && diff > -1000 && diff <= 0) applyPreset(macroCountdown); // only apply preset if within 1s of set countdown target
    countdownOverTriggered = true;
    return true;
  }
  return false;
}

byte weekdayMondayFirst()
{
  byte wd = weekday(localTime) -1;
  if (wd == 0) wd = 7;
  return wd;
}

bool isTodayInDateRange(byte monthStart, byte dayStart, byte monthEnd, byte dayEnd)
{
	if (monthStart == 0 || dayStart == 0) return true;
	if (monthEnd == 0) monthEnd = monthStart;
	if (dayEnd == 0) dayEnd = 31;
	byte d = day(localTime);
	byte m = month(localTime);

	if (monthStart < monthEnd) {
		if (m > monthStart && m < monthEnd) return true;
		if (m == monthStart) return (d >= dayStart);
		if (m == monthEnd) return (d <= dayEnd);
		return false;
	}
	if (monthEnd < monthStart) { //range spans change of year
		if (m > monthStart || m < monthEnd) return true;
		if (m == monthStart) return (d >= dayStart);
		if (m == monthEnd) return (d <= dayEnd);
		return false;
	}

	//start month and end month are the same
	if (dayEnd < dayStart) return (m != monthStart || (d <= dayEnd || d >= dayStart)); //all year, except the designated days in this month
	return (m == monthStart && d >= dayStart && d <= dayEnd); //just the designated days this month
}

static time_t getTimeFromHHMM(int8_t hh, int8_t mm) {
  if (hh < 0 && mm < 0) return (time_t)0;
  struct tm tim;
  tim.tm_year = year(localTime) - 1900;
  tim.tm_mon = month(localTime) - 1;
  tim.tm_mday = day(localTime);
  tim.tm_hour = hh;
  tim.tm_min = mm;
  tim.tm_sec = 0;
  tim.tm_isdst = -1;
  return mktime(&tim);
}

void checkTimers() {
  lastTimerMinute = minute(localTime);  // update timer check flag

  // recalculate sunrise/sunset every midnight (may cause issues on DST change dates as the hour changes)
  if (!hour(localTime) && minute(localTime)==1) calculateSunriseAndSunset();

  DEBUG_PRINTF_P(PSTR("Local time: %02d:%02d\n"), hour(localTime), minute(localTime));
  for (const Timer& t : timers) {
    if (!t.isEnabled()) continue; // is a timer enabled?
    if (!((t.weekdays >> weekdayMondayFirst()) & 0x01)) continue; // is timer's weekday today?
    if (!isTodayInDateRange(t.monthStart, t.dayStart, t.monthEnd, t.dayEnd)) continue;  // is timer's window active

    time_t tt = 0;
    if (t.isSunrise()) {
      if (!getSunrise()) continue;
      tt = getSunrise() + t.minute * 60;
    } else if (t.isSunset()) {
      if (!getSunset()) continue;
      tt = getSunset() + t.minute * 60;
    } else {
      tt = getTimeFromHHMM(t.hour, t.minute);
    }
    if ((hour(tt) == hour(localTime) && minute(tt) == minute(localTime)) || (t.hour == 24 && t.minute == minute(localTime))) {
      applyPreset(t.preset);
      #ifdef WLED_DEBUG
      if (t.isSunrise()) DEBUG_PRINTF_P(PSTR("Sunrise preset %d (offset %d)\n"), t.preset, t.minute);
      else if (t.isSunset()) DEBUG_PRINTF_P(PSTR("Sunset preset %d (offset %d)\n"), t.preset, t.minute);
      else DEBUG_PRINTF_P(PSTR("Timer preset %d\n"), t.preset);
      #endif
    }
  }
}

#define ZENITH -0.83f
// get sunrise (or sunset) time (in minutes) for a given day at a given geo location. Returns >= INT16_MAX in case of "no sunset"
static int getSunriseUTC(int year, int month, int day, float lat, float lon, bool sunset=false) {
  //1. first calculate the day of the year
  float N1 = 275 * month / 9;
  float N2 = (month + 9) / 12;
  float N3 = (1.0f + floor_t((year - 4 * floor_t(year / 4) + 2.0f) / 3.0f));
  float N = N1 - (N2 * N3) + day - 30.0f;

  //2. convert the longitude to hour value and calculate an approximate time
  float lngHour = lon / 15.0f;
  float t = N + (((sunset ? 18 : 6) - lngHour) / 24);

  //3. calculate the Sun's mean anomaly
  float M = (0.9856f * t) - 3.289f;

  //4. calculate the Sun's true longitude
  float L = fmod_t(M + (1.916f * sin_t(DEG_TO_RAD*M)) + (0.02f * sin_t(2*DEG_TO_RAD*M)) + 282.634f, 360.0f);

  //5a. calculate the Sun's right ascension
  float RA = fmod_t(RAD_TO_DEG*atan_t(0.91764f * tan_t(DEG_TO_RAD*L)), 360.0f);

  //5b. right ascension value needs to be in the same quadrant as L
  float Lquadrant  = floor_t( L/90) * 90;
  float RAquadrant = floor_t(RA/90) * 90;
  RA = RA + (Lquadrant - RAquadrant);

  //5c. right ascension value needs to be converted into hours
  RA /= 15.0f;

  //6. calculate the Sun's declination
  float sinDec = 0.39782f * sin_t(DEG_TO_RAD*L);
  float cosDec = cos_t(asin_t(sinDec));

  //7a. calculate the Sun's local hour angle
  float cosH = (sin_t(DEG_TO_RAD*ZENITH) - (sinDec * sin_t(DEG_TO_RAD*lat))) / (cosDec * cos_t(DEG_TO_RAD*lat));
  if ((cosH > 1.0f) && !sunset) return INT16_MAX;  // the sun never rises on this location (on the specified date)
  if ((cosH < -1.0f) && sunset) return INT16_MAX;  // the sun never sets on this location (on the specified date)

  //7b. finish calculating H and convert into hours
  float H = sunset ? RAD_TO_DEG*acos_t(cosH) : 360 - RAD_TO_DEG*acos_t(cosH);
  H /= 15.0f;

  //8. calculate local mean time of rising/setting
  float T = H + RA - (0.06571f * t) - 6.622f;

  //9. adjust back to UTC
  float UT = fmod_t(T - lngHour, 24.0f);

  // return in minutes from midnight
	return UT*60;
}

// these are in UTC
static int8_t sunriseHour = -1;
static int8_t sunriseMinute = -1;
static int8_t sunsetHour = -1;
static int8_t sunsetMinute = -1;

#define SUNSET_MAX (24*60) // 1day = max expected absolute value for sun offset in minutes
// calculate sunrise and sunset (if longitude and latitude are set)
void calculateSunriseAndSunset() {
  if ((int)(longitude*10.0f) || (int)(latitude*10.0f)) {
    // Due to limited accuracy, its possible to get a bad sunrise/sunset displayed as "00:00" (see issue #3601)
    // So in case of invalid result, we try to use the sunset/sunrise of previous day. Max 3 days back, this worked well in all cases I tried.
    // When latitude = 66,6 (N or S), the functions sometimes returns 2147483647, so this "unexpected large" is another condition for retry
    int minUTC = 0;
    int retryCount = 0;
    do {
      time_t theDay = localTime - retryCount * 86400; // one day back = 86400 seconds
      minUTC = getSunriseUTC(year(theDay), month(theDay), day(theDay), latitude, longitude, false);
      retryCount ++;
    } while ((abs(minUTC) > SUNSET_MAX)  && (retryCount <= 3));
    DEBUG_PRINTF_P(PSTR("* sunrise (minutes from UTC) = %d\n"), minUTC);

    if (abs(minUTC) <= SUNSET_MAX) {
      // there is a sunrise
      if (minUTC < 0) minUTC += 24*60; // add a day if negative
      sunriseHour = minUTC / 60;
      sunriseMinute = minUTC % 60;
      DEBUG_PRINTF_P(PSTR("Sunrise: %02d:%02d\n"), hour(getSunrise()), minute(getSunrise()));
    } else {
      sunriseHour = -1;
      sunriseMinute = -1;
    }

    retryCount = 0;
    do {
      time_t theDay = localTime - retryCount * 86400; // one day back = 86400 seconds
      minUTC = getSunriseUTC(year(theDay), month(theDay), day(theDay), latitude, longitude, true);
      retryCount ++;
    } while ((abs(minUTC) > SUNSET_MAX)  && (retryCount <= 3));
    DEBUG_PRINTF_P(PSTR("* sunset  (minutes from UTC) = %d\n"), minUTC);

    if (abs(minUTC) <= SUNSET_MAX) {
      // there is a sunset
      if (minUTC < 0) minUTC += 24*60; // add a day if negative
      sunsetHour = minUTC / 60;
      sunsetMinute = minUTC % 60;
      DEBUG_PRINTF_P(PSTR("Sunset: %02d:%02d\n"), hour(getSunset()), minute(getSunset()));
    } else {
      sunsetHour = -1;
      sunsetMinute = -1;
    }
  }
}

time_t getSunrise() {
  return tz->toLocal(getTimeFromHHMM(sunriseHour, sunriseMinute));
}

time_t getSunset() {
  return tz->toLocal(getTimeFromHHMM(sunsetHour, sunsetMinute));
}

//time from JSON and HTTP API
void setTimeFromAPI(uint32_t timein) {
  if (timein == 0 || timein == UINT32_MAX) return;
  uint32_t prev = toki.second();
  //only apply if more accurate or there is a significant difference to the "more accurate" time source
  uint32_t diff = (timein > prev) ? timein - prev : prev - timein;
  if (toki.getTimeSource() > TOKI_TS_JSON && diff < 60U) return;

  toki.setTime(timein, TOKI_NO_MS_ACCURACY, TOKI_TS_JSON);
  if (diff >= 60U) {
    updateLocalTime();
    calculateSunriseAndSunset();
  }
  if (presetsModifiedTime == 0) presetsModifiedTime = timein;
}

void addTimer(uint8_t preset, uint8_t hour, int8_t minute, uint8_t weekdays,
              uint8_t monthStart, uint8_t monthEnd, uint8_t dayStart, uint8_t dayEnd) {
  if (timers.size() >= WLED_MAX_TIMERS) {
    DEBUG_PRINTLN(F("Timer: Maximum number of timers reached"));
    return;
  }
  if (hour == TH_SUNRISE || hour == TH_SUNSET) {
    if (minute < -120 || minute > 120) {
      DEBUG_PRINTLN(F("Timer: Clamping sunrise/sunset offset to [-120,120]"));
      minute = constrain(minute, -120, 120);
    }
  } else {
    if (hour > 24) {
      DEBUG_PRINTLN(F("Timer: Invalid hour value"));
      return;
    }
    if (minute < 0 || minute > 59) {
      DEBUG_PRINTLN(F("Timer: Invalid minute value"));
      return;
    }
  }
  if (monthStart > 12 || monthEnd > 12) {
    DEBUG_PRINTLN(F("Timer: Invalid month range"));
    return;
  }
  int maxSDay = 31;
  int maxEDay = 31;
  switch (monthStart) {
    case  2: maxSDay = 29; break;
    case  4:
    case  6:
    case  9:
    case 11: maxSDay = 30; break;
  }
  switch (monthEnd) {
    case  2: maxEDay = 29; break;
    case  4:
    case  6:
    case  9:
    case 11: maxEDay = 30; break;
  }
  if (dayStart > maxSDay || dayEnd > maxEDay) {
    DEBUG_PRINTLN(F("Timer: Invalid day range"));
    return;
  }
  timers.emplace_back(preset, hour, minute, weekdays, monthStart, monthEnd, dayStart, dayEnd);
  DEBUG_PRINTF("Timer added: preset=%d, hour=%d, minute=%d, count=%d\n", preset, hour, minute, timers.size());
}

void clearTimers() {
  timers.clear();
  timers.shrink_to_fit();
  DEBUG_PRINTLN(F("All timers cleared"));
}
