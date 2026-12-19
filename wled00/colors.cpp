#include "wled.h"
#include <StreamUtils.h>

/*
 * Color conversion & utility methods
 */

constexpr uint32_t TWO_CHANNEL_MASK = 0x00FF00FF;     // mask for R and B channels or W and G if negated (poorman's SIMD; https://github.com/wled/WLED/pull/4568#discussion_r1986587221)

//#pragma GCC optimize ("-O2")

CRGBA& CRGBA::nscale8(uint8_t scale) {
  const uint8_t aO = a; // save alpha
  fast_color_scale(color32, scale);
  a = aO;        // restore alpha
  return *this;
}

CRGBA& CRGBA::desaturate(uint8_t amount) {
  const unsigned v = getPureValue();
  if (amount == 255) {
    r = g = b = v;
  } else if (amount > 0) {
    r = (r * (255-amount) + v * amount) >> 8;
    g = (g * (255-amount) + v * amount) >> 8;
    b = (b * (255-amount) + v * amount) >> 8;
  }
  return *this;
}

// nadd() and +=() are not suitable for CRGBA used as CGRBW!
// if color (either *this or c) is CRGBW use add_white()/color_add() instead
CRGBA& __attribute__((optimize("O2"))) CRGBA::nadd(const CRGBA &c, bool preserveCR) {
  uint32_t c2 = c.color32 & 0x00FFFFFF;             // ignore alpha/white of color2
  if (c.a < 255) fast_color_scale(c2, c.a);         // scale color2 by its alpha
  uint32_t c1 = color32 & 0x00FFFFFF;               // ignore alpha/white of color1
  if (a < 255) fast_color_scale(c1, a);             // scale color1 by its alpha
  uint32_t rb = ( c1     & TWO_CHANNEL_MASK) + ( c2     & TWO_CHANNEL_MASK); // mask and add two colors at once
  uint32_t wg = ((c1>>8) & TWO_CHANNEL_MASK) + ((c2>>8) & TWO_CHANNEL_MASK);
  if (preserveCR) {
    if (((rb | wg) & 0x01000100) != 0) {            // detect overflow by checking 9th bit
      auto max = [](uint32_t a, uint32_t b){ return a > b ? a : b; };
      uint32_t maxC = max(rb >> 16, rb & 0xFFFF);   // maxC cannot be greater than 0x1FE (0xFF+0xFF)
      maxC = max(maxC, wg & 0xFFFF);
      maxC = (255U << 8) / maxC;                    // 0x80 - 0xFF (0x1FE - 0x100)
      rb = ((rb * maxC) >> 8) &  TWO_CHANNEL_MASK;  // mask out unused lower bits
      wg =  (wg * maxC)       & ~TWO_CHANNEL_MASK;  // mask out unused lower bits
    } else wg <<= 8;
  } else {
    // saturate overflows
    // branchless per-channel saturation to 255 (extract 9th bit, subtract 1 if it is set(==255), mask with 0xFF)
    rb |= ((rb & 0x01000100) - ((rb & 0x01000100) >> 8)) & TWO_CHANNEL_MASK;
    // alpha remains unchanged (alpha of c2 is applied via scaling above and removed from c)
    wg |= ((wg & 0x00000100) - ((wg & 0x00000100) >> 8)) & TWO_CHANNEL_MASK;
    wg <<= 8;
  }
  wg |= min(a + c.a, 255) << 24;                    // use combined alpha/white
  color32 = rb | wg;
  return *this;
}

/*
 * color blend function, based on FastLED blend function
 * the calculation for each color is: result = (A*(amountOfA) + A + B*(amountOfB) + B) / 256 with amountOfA = 255 - amountOfB
 */
uint32_t __attribute__((optimize("O2"))) color_blend(uint32_t color1, uint32_t color2, uint8_t blend) {
  // min / max blend checking is omitted: calls with 0 or 255 are rare, checking lowers overall performance
  const uint32_t rb1 =  color1       & TWO_CHANNEL_MASK;  // extract R & B channels from color1
  const uint32_t wg1 = (color1 >> 8) & TWO_CHANNEL_MASK;  // extract W & G channels from color1 (shifted for multiplication later)
  const uint32_t rb2 =  color2       & TWO_CHANNEL_MASK;  // extract R & B channels from color2
  const uint32_t wg2 = (color2 >> 8) & TWO_CHANNEL_MASK;  // extract W & G channels from color2 (shifted for multiplication later)
  const uint32_t rb3 = ((((rb1 << 8) | rb2) + (rb2 * blend) - (rb1 * blend)) >> 8) &  TWO_CHANNEL_MASK; // blend red and blue
  const uint32_t wg3 = ((((wg1 << 8) | wg2) + (wg2 * blend) - (wg1 * blend)))      & ~TWO_CHANNEL_MASK; // negated mask for white and green
  return rb3 | wg3;
}

/*
 * color add function that preserves ratio
 * original idea: https://github.com/wled/WLED/pull/2465 by https://github.com/Proto-molecule
 * speed optimisations by @dedehai
 */
uint32_t __attribute__((optimize("O2"))) color_add(uint32_t c1, uint32_t c2, bool preserveCR) {
  if (preserveCR) { fast_color_add(c1, c2); return c1; }
  if (c1 == BLACK) return c2;
  if (c2 == BLACK) return c1;
  uint32_t rb = ( c1     & TWO_CHANNEL_MASK) + ( c2     & TWO_CHANNEL_MASK); // mask and add two colors at once
  uint32_t wg = ((c1>>8) & TWO_CHANNEL_MASK) + ((c2>>8) & TWO_CHANNEL_MASK);
  // saturate overflows
  // branchless per-channel saturation to 255 (extract 9th bit, subtract 1 if it is set (256-(256>>8)==255 || 0-0=0), mask with 0xFF)
  rb |= ((rb & 0x01000100) - ((rb & 0x01000100) >> 8)) & TWO_CHANNEL_MASK;
  wg |= ((wg & 0x01000100) - ((wg & 0x01000100) >> 8)) & TWO_CHANNEL_MASK;
  return rb | (wg<<8);
}

// fast color scale function (scales c1 as c1 * scale / 256)
void __attribute__((optimize("O2"))) fast_color_scale(uint32_t &c1, uint8_t scale) {
  const uint32_t s = scale + 1;
  const uint32_t rb = ((( c1     & TWO_CHANNEL_MASK) * s) >> 8) &  TWO_CHANNEL_MASK;
  const uint32_t wg =  (((c1>>8) & TWO_CHANNEL_MASK) * s)       & ~TWO_CHANNEL_MASK;
  c1 = rb | wg;
}

// fast color add function that preserves ratio
void __attribute__((optimize("O2"))) fast_color_add(uint32_t &c1, uint32_t c2, uint8_t scale) {
  if (c2 == BLACK) return;                              // adding black does nothing
  if (scale < 255) fast_color_scale(c2, scale);         // scale added color
  if (c1 == BLACK) { c1 = c2; return; }                 // source is black, just assign c2
  uint32_t rb = ( c1     & TWO_CHANNEL_MASK) + ( c2     & TWO_CHANNEL_MASK); // mask and add two colors at once
  uint32_t wg = ((c1>>8) & TWO_CHANNEL_MASK) + ((c2>>8) & TWO_CHANNEL_MASK); // mask and add two colors at once
  if (((rb | wg) & 0x01000100) != 0) {                  // detect overflow by checking 9th bit
    auto max = [](uint32_t a, uint32_t b){ return a > b ? a : b; };
    uint32_t maxC = max(rb >> 16, rb & 0xFFFF);         // maxC cannot be greater than 0x1FE (0xFF+0xFF)
    maxC = max(maxC, wg & 0xFFFF);
    maxC = max(maxC, wg >> 16);
    maxC = (255U<<8) / maxC;                            // 0x80 - 0xFF (0x1FE - 0x100)
    rb = ((rb * maxC) >> 8) &  TWO_CHANNEL_MASK;        // mask out unused lower bits
    wg =  (wg * maxC)       & ~TWO_CHANNEL_MASK;        // mask out unused lower bits
  } else wg <<= 8;
  c1 = rb | wg;
}

/*
 * fades color toward black
 * if using "video" method the resulting color will never become black unless it is already black
 */
uint32_t __attribute__((optimize("O2"))) color_fade(uint32_t c1, uint8_t amount, bool video) {
  if (amount == 255) return c1; // no fading
  uint32_t addRemains = 0;
  if (video && amount) { // video scaling: make sure colors do not dim to zero if they started non-zero
    addRemains  = R(c1) ? 0x00010000 : 0;
    addRemains |= G(c1) ? 0x00000100 : 0;
    addRemains |= B(c1) ? 0x00000001 : 0;
    addRemains |= W(c1) ? 0x01000000 : 0;
  }
  fast_color_scale(c1, amount);
  return c1 + addRemains;
}

// 1:1 replacement of fastled function optimized for ESP, slightly faster, more accurate and uses less flash (~ -200bytes)
// Palette (CRGBPalette16) is constructed from 16 CRGB elements and can produce 255 individual color entries which may be blended.
// Blending also occurs between the 16th and 1st elements when blendType is LINEARBLEND, producing wrap-around palette.
// If you do not want wrap-around, use LINEARBLEND_NOWRAP which effectively reduces color entris count to 240.
// If you do not want any blending at all, use NOBLEND which effectively reduces color entries count to 16.
CRGBA __attribute__((optimize("O2"))) ColorFromPaletteWLED(const CRGBPalette16& pal, uint8_t index, uint8_t brightness, TBlendType blendType) {
  if (blendType == LINEARBLEND_NOWRAP) {
    index = (index*241) >> 8; // Blend range is affected by lo4 blend of values, remap to avoid wrapping
  }
  const unsigned hi4 = (index & 0xF0) >> 4;
  const unsigned lo4 = (index & 0x0F);
  const CRGB* entry = (CRGB*)&(pal[0]) + hi4;
  unsigned red1   = entry->r;
  unsigned green1 = entry->g;
  unsigned blue1  = entry->b;
  if (lo4 && blendType != NOBLEND) {
    if (hi4 == 15) entry = &(pal[0]);
    else ++entry;
    const unsigned f2 = (lo4 << 4) + 1; // +1 so we scale by 256 as a max value, then result can just be shifted by 8
    const unsigned f1 = (257 - f2); // f2 is 1 minimum, so this is 256 max
    // actually color_blend(c1, c2, lo4<<4);
    red1   = (red1   * f1 + entry->r * f2) >> 8;
    green1 = (green1 * f1 + entry->g * f2) >> 8;
    blue1  = (blue1  * f1 + entry->b * f2) >> 8;
  }
  if (brightness < 255) { // note: zero checking could be done to return black but that is hardly ever used so it is omitted
    // actually color_fade(c1, brightness)
    const uint32_t scale = brightness + 1; // adjust for rounding (bitshift)
    red1   = (red1   * scale) >> 8;
    green1 = (green1 * scale) >> 8;
    blue1  = (blue1  * scale) >> 8;
  }
  return CRGBA(red1, green1, blue1);
}

#ifndef ESP8266
CRGBA __attribute__((optimize("O2"))) ColorFromPaletteWLED(const CRGBPalette256& pal, uint8_t index, uint8_t brightness, TBlendType blendType) {
  const CRGB* entry = &(pal[0]) + index;
  unsigned red1   = entry->r;
  unsigned green1 = entry->g;
  unsigned blue1  = entry->b;
  if (brightness < 255) { // note: zero checking could be done to return black but that is hardly ever used so it is omitted
    // actually color_fade(c1, brightness)
    const uint32_t scale = brightness + 1; // adjust for rounding (bitshift)
    red1   = (red1   * scale) >> 8;
    green1 = (green1 * scale) >> 8;
    blue1  = (blue1  * scale) >> 8;
  }
  return CRGBA(red1, green1, blue1);
}

/*
// 1:1 copy of FastLED's fill _gradient_RGB (to prevent linking of colorutils)
static void _fill_gradient_RGB(CRGB* leds, uint16_t startpos, CRGB startcolor, uint16_t endpos,   CRGB endcolor) {
  // if the points are in the wrong order, straighten them
  if( endpos < startpos ) {
    uint16_t t = endpos;
    CRGB tc = endcolor;
    endcolor = startcolor;
    endpos = startpos;
    startpos = t;
    startcolor = tc;
  }

  int16_t rdistance87;
  int16_t gdistance87;
  int16_t bdistance87;

  rdistance87 = (endcolor.r - startcolor.r) << 7;
  gdistance87 = (endcolor.g - startcolor.g) << 7;
  bdistance87 = (endcolor.b - startcolor.b) << 7;

  uint16_t pixeldistance = endpos - startpos;
  int16_t divisor = pixeldistance ? pixeldistance : 1;

  int16_t rdelta87 = rdistance87 / divisor;
  int16_t gdelta87 = gdistance87 / divisor;
  int16_t bdelta87 = bdistance87 / divisor;

  rdelta87 *= 2;
  gdelta87 *= 2;
  bdelta87 *= 2;

  uint16_t r88 = startcolor.r << 8;
  uint16_t g88 = startcolor.g << 8;
  uint16_t b88 = startcolor.b << 8;
  for (uint16_t i = startpos; i <= endpos; ++i) {
    leds[i] = CRGB( r88 >> 8, g88 >> 8, b88 >> 8);
    r88 += rdelta87;
    g88 += gdelta87;
    b88 += bdelta87;
  }
}
*/

void upscalePalette(const struct CRGBPalette16& srcpal16, struct CRGBPalette256& destpal256) {
  for (int i = 1; i < 16; ++i) {
    fill_gradient_RGB((CRGB*)&destpal256, (i-1)*17, srcpal16[i-1], i*17, srcpal16[i]);
  }
}

CRGBPalette16 downscalePalette(const CRGBPalette256 &src) {
  CRGBPalette16 tgt;
  constexpr uint8_t maxEntries = sizeof(CRGBPalette16) / sizeof(CRGB);
  for (uint8_t i = 0; i < maxEntries; i++) tgt[i] = src[i * (maxEntries + 1)];
  return tgt;
}
#endif

//#pragma GCC optimize ("-O0")

void setRandomColor(CRGBA &rgb)
{
  lastRandomIndex = get_random_wheel_index(lastRandomIndex);
  colorHStoRGB((uint16_t)lastRandomIndex << 8, 255, rgb);
}

/*
 * generates a random palette based on harmonic color theory
 * takes a base palette as the input, it will choose one color of the base palette and keep it
 */
CRGBPalette16 generateHarmonicRandomPalette(const CRGBPalette16 &basepalette)
{
  CHSV palettecolors[4]; // array of colors for the new palette
  uint8_t keepcolorposition = hw_random8(4); // color position of current random palette to keep
  palettecolors[keepcolorposition] = rgb2hsv(basepalette.entries[keepcolorposition*5]); // read one of the base colors of the current palette
  palettecolors[keepcolorposition].hue += hw_random8(10)-5; // +/- 5 randomness of base color
  // generate 4 saturation and brightness value numbers
  // only one saturation is allowed to be below 200 creating mostly vibrant colors
  // only one brightness value number is allowed below 200, creating mostly bright palettes

  for (int i = 0; i < 3; i++) { // generate three high values
    palettecolors[i].saturation = hw_random8(200,255);
    palettecolors[i].value = hw_random8(220,255);
  }
  // allow one to be lower
  palettecolors[3].saturation = hw_random8(20,255);
  palettecolors[3].value = hw_random8(80,255);

  // shuffle the arrays
  for (int i = 3; i > 0; i--) {
    std::swap(palettecolors[i].saturation, palettecolors[hw_random8(i + 1)].saturation);
    std::swap(palettecolors[i].value, palettecolors[hw_random8(i + 1)].value);
  }

  // now generate three new hues based off of the hue of the chosen current color
  uint8_t basehue = palettecolors[keepcolorposition].hue;
  uint8_t harmonics[3]; // hues that are harmonic but still a little random
  uint8_t type = hw_random8(5); // choose a harmony type

  switch (type) {
    case 0: // analogous
      harmonics[0] = basehue + hw_random8(30, 50);
      harmonics[1] = basehue + hw_random8(10, 30);
      harmonics[2] = basehue - hw_random8(10, 30);
      break;

    case 1: // triadic
      harmonics[0] = basehue + 113 + hw_random8(15);
      harmonics[1] = basehue + 233 + hw_random8(15);
      harmonics[2] = basehue -   7 + hw_random8(15);
      break;

    case 2: // split-complementary
      harmonics[0] = basehue + 145 + hw_random8(10);
      harmonics[1] = basehue + 205 + hw_random8(10);
      harmonics[2] = basehue -   5 + hw_random8(10);
      break;

    case 3: // square
      harmonics[0] = basehue +  85 + hw_random8(10);
      harmonics[1] = basehue + 175 + hw_random8(10);
      harmonics[2] = basehue + 265 + hw_random8(10);
     break;

    case 4: // tetradic
      harmonics[0] = basehue +  80 + hw_random8(20);
      harmonics[1] = basehue + 170 + hw_random8(20);
      harmonics[2] = basehue -  15 + hw_random8(30);
     break;
  }

  if (hw_random8() < 128) {
    // 50:50 chance of shuffling hues or keep the color order
    for (int i = 2; i > 0; i--) {
      std::swap(harmonics[i], harmonics[hw_random8(i + 1)]);
    }
  }

  // now set the hues
  int j = 0;
  for (int i = 0; i < 4; i++) {
    if (i==keepcolorposition) continue; // skip the base color
    palettecolors[i].hue = harmonics[j];
    j++;
  }

  bool makepastelpalette = false;
  if (hw_random8() < 25) { // ~10% chance of desaturated 'pastel' colors
    makepastelpalette = true;
  }

  // apply saturation & gamma correction
  CRGB RGBpalettecolors[4];
  for (int i = 0; i < 4; i++) {
    if (makepastelpalette && palettecolors[i].saturation > 180) {
      palettecolors[i].saturation -= 160; //desaturate all four colors
    }
    RGBpalettecolors[i] = (CRGB)palettecolors[i]; //convert to RGB
    RGBpalettecolors[i] = ((uint32_t)RGBpalettecolors[i]) & 0x00FFFFFFU; //strip alpha from CRGB
  }

  return CRGBPalette16(RGBpalettecolors[0],
                       RGBpalettecolors[1],
                       RGBpalettecolors[2],
                       RGBpalettecolors[3]);
}

CRGBPalette16 generateRandomPalette()  // generate fully random palette
{
  return CRGBPalette16(CHSV(hw_random8(), hw_random8(160, 255), hw_random8(128, 255)),
                       CHSV(hw_random8(), hw_random8(160, 255), hw_random8(128, 255)),
                       CHSV(hw_random8(), hw_random8(160, 255), hw_random8(128, 255)),
                       CHSV(hw_random8(), hw_random8(160, 255), hw_random8(128, 255)));
}


static const char nameTemplate[] PROGMEM = "/palette%u.json";
// loads custom palettes from JSON files into customPalettes vector
// JSON file contains JSON object with 1 key "palette" containing array of RGB entries
// format: [index, red, green, blue, index, red, green, blue, ...] or [index, "RRGGBBhex", index, "RRGGBBhex", ...]
void loadCustomPalettes() {
  std::array<byte, 72> tcp; //support gradient palettes with up to 18 entries [i, r, g, b]
  customPalettes.clear(); // start fresh

  PSRAMDynamicJsonDocument doc(1536); // barely enough to fit 72 numbers
  StaticJsonDocument<64> filter;
  filter[F("palette")] = true;
  size_t palCount = 0;

  // before accessing file system wait for buses to become idle
  BusManager::waitForIdle();

  for (unsigned index = 0; index < WLED_MAX_CUSTOM_PALETTES; index++) {
    char fileName[32];
    sprintf_P(fileName, nameTemplate, index);
    File f = WLED_FS.open(fileName,"r");
    if (f) {
      DEBUG_PRINTF_P(PSTR("Reading palette from %s\n"), fileName);
      doc.clear(); // make sure it is empty
      ReadBufferingStream bufferedFile(f, 256);
      DeserializationError err = deserializeJson(doc, bufferedFile, DeserializationOption::Filter(filter));
      if (err == DeserializationError::Ok) {
        JsonArray pal = doc[F("palette")];
        if (!pal.isNull() && pal.size()>3) { // not an empty palette (at least 2 entries)
          tcp.fill(255); tcp[0] = 0;  // all white palette (2 entries)
          bool endMarker = false;
          if (pal[0].is<int>() && pal[1].is<const char *>()) {
            // we have an array of index & hex strings
            size_t palSize = MIN(pal.size(), 36);
            palSize -= palSize % 2; // make sure size is multiple of 2
            for (size_t i=0, j=0; i<palSize && pal[i].as<int>()<256; i+=2) {
              CRGBA rgb(0,0,0,0);
              if (colorFromHexString(rgb, pal[i+1].as<const char *>())) { // will catch non-string entires
                tcp[ j ] = (uint8_t) pal[ i ].as<int>(); // index
                for (size_t c=0; c<3; c++) tcp[j+1+c] = rgb[2-c]; // only use RGB component (CRGBA has b in [0] - reverse order)
                DEBUG_PRINTF_P(PSTR("%2u -> %3d [%3d,%3d,%3d]\n"), i/2, int(tcp[j]), int(tcp[j+1]), int(tcp[j+2]), int(tcp[j+3]));
                j += 4;
                if (tcp[j] == 255) endMarker = true;
              }
            }
          } else {
            size_t palSize = MIN(pal.size(), 72);
            palSize -= palSize % 4; // make sure size is multiple of 4
            for (size_t i=0; i<palSize && pal[i].as<int>()<256; i+=4) {
              tcp[ i ] = (uint8_t) pal[ i ].as<int>(); // index
              for (size_t c=0; c<3; c++) tcp[i+1+c] = (uint8_t) pal[i+1+c].as<int>();
              DEBUG_PRINTF_P(PSTR("%2u -> %3d [%3d,%3d,%3d]\n"), i/4, int(tcp[i]), int(tcp[i+1]), int(tcp[i+2]), int(tcp[i+3]));
              if (tcp[i] == 255) endMarker = true;
            }
          }
          if (!endMarker) tcp[68] = 255; // add end of palette marker (last entry has to have index 255)
          customPalettes.push_back(tcp);
        } else {
          DEBUG_PRINTLN(F("Wrong palette format."));
        }
      } else {
        DEBUG_PRINTF_P(PSTR("Palette deserialization error: %s\n"), err.c_str());
      }
      f.close();
      if (palCount != index) {
        // if there is a gap in list of files rename file
        char newName[32];
        sprintf_P(newName, nameTemplate, palCount);
        WLED_FS.rename(fileName, newName);
        DEBUG_PRINTF_P(PSTR("Renamed %s to %s\n"), fileName, newName);
      }
      palCount++;
    }
  }
  savedCustomPalettes = palCount;
  // append usermod palettes
  UsermodManager::appendPalettes();
}

void removeCustomPalette(size_t index) {
  char fileName[32];
  sprintf_P(fileName, nameTemplate, index);
  if (WLED_FS.exists(fileName)) {
    WLED_FS.remove(fileName);
    loadCustomPalettes();
    cacheInvalidate++;  // we need to force refresh of UI
  }
}

// convert HSV (16bit hue) to RGB (32bit with white = 0) does not affect alpha/white
void hsv2rgb(const CHSV32& hsv, CRGBA &rgb)
{
  unsigned int sector, f, p, q, t;
  const unsigned int h = hsv.h;
  const unsigned int s = hsv.s;
  const unsigned int v = hsv.v;
  const uint8_t a = rgb.a;
  if (s == 0) {
    rgb = CRGBA(v,v,v,a);
    return;
  }
  sector = h / 10923;             // 65536 / 6 = 10923
  f = (h - (sector * 10923)) * 6; // fraction/remainder: f = (hue % 10923) * 65536 / 10923
  p = (v * (255 - s)) >> 8;
  q = (v * (255 - ((s * f) >> 16))) >> 8;
  t = (v * (255 - ((s * (65535 - f)) >> 16))) >> 8;
  switch (sector) {
    case  0: rgb = CRGBA(v, t, p, a); break;
    case  1: rgb = CRGBA(q, v, p, a); break;
    case  2: rgb = CRGBA(p, v, t, a); break;
    case  3: rgb = CRGBA(p, q, v, a); break;
    case  4: rgb = CRGBA(t, p, v, a); break;
    default: rgb = CRGBA(v, p, q, a); break;
  }
}

// convert RGB to HSV (16bit hue), much more accurate and faster than fastled version
void rgb2hsv(const CRGBA& rgb, CHSV32& hsv)
{
    hsv.raw = 0;
    int32_t minval, maxval, delta;
    minval = min(rgb.r, rgb.g);
    minval = min((uint8_t)minval, rgb.b);
    maxval = max(rgb.r, rgb.g);
    maxval = max((uint8_t)maxval, rgb.b);
    if (maxval == 0)  return; // black
    hsv.v = maxval;
    delta = maxval - minval;
    hsv.s = (255 * delta) / maxval;
    if (hsv.s == 0)  return; // gray value
    if (maxval == rgb.r) hsv.h = (10923 * (rgb.g - rgb.b)) / delta;
    else if (maxval == rgb.g)  hsv.h = 21845 + (10923 * (rgb.b - rgb.r)) / delta;
    else hsv.h = 43690 + (10923 * (rgb.r - rgb.g)) / delta;
}

//get RGB values from color temperature in K (https://tannerhelland.com/2012/09/18/convert-temperature-rgb-algorithm-code.html)
void colorKtoRGB(uint16_t kelvin, CRGBA &rgb) //white spectrum to rgb, calc
{
  int r = 0, g = 0, b = 0;
  float temp = kelvin / 100.0f;
  if (temp <= 66.0f) {
    r = 255;
    g = roundf(99.4708025861f * logf(temp) - 161.1195681661f);
    if (temp <= 19.0f) {
      b = 0;
    } else {
      b = roundf(138.5177312231f * logf((temp - 10.0f)) - 305.0447927307f);
    }
  } else {
    r = roundf(329.698727446f * powf((temp - 60.0f), -0.1332047592f));
    g = roundf(288.1221695283f * powf((temp - 60.0f), -0.0755148492f));
    b = 255;
  }
  //g += 12; //mod by Aircoookie, a bit less accurate but visibly less pinkish
  rgb.r = (uint8_t) constrain(r, 0, 255);
  rgb.g = (uint8_t) constrain(g, 0, 255);
  rgb.b = (uint8_t) constrain(b, 0, 255);
  rgb.a = 0;
}

void colorCTtoRGB(uint16_t mired, CRGBA &rgb) //white spectrum to rgb, bins
{
  //this is only an approximation using WS2812B with gamma correction enabled
  if (mired > 475) {
    rgb.r=255;rgb.g=199;rgb.b=92;//500
  } else if (mired > 425) {
    rgb.r=255;rgb.g=213;rgb.b=118;//450
  } else if (mired > 375) {
    rgb.r=255;rgb.g=216;rgb.b=118;//400
  } else if (mired > 325) {
    rgb.r=255;rgb.g=234;rgb.b=140;//350
  } else if (mired > 275) {
    rgb.r=255;rgb.g=243;rgb.b=160;//300
  } else if (mired > 225) {
    rgb.r=250;rgb.g=255;rgb.b=188;//250
  } else if (mired > 175) {
    rgb.r=247;rgb.g=255;rgb.b=215;//200
  } else {
    rgb.r=237;rgb.g=255;rgb.b=239;//150
  }
  rgb.a = 0;
}

#ifndef WLED_DISABLE_HUESYNC
void colorXYtoRGB(float x, float y, CRGBA &rgb) //coordinates to rgb (https://www.developers.meethue.com/documentation/color-conversions-rgb-xy)
{
  float z = 1.0f - x - y;
  float X = (1.0f / y) * x;
  float Z = (1.0f / y) * z;
  float r = (int)255*(X * 1.656492f - 0.354851f - Z * 0.255038f);
  float g = (int)255*(-X * 0.707196f + 1.655397f + Z * 0.036152f);
  float b = (int)255*(X * 0.051713f - 0.121364f + Z * 1.011530f);
  if (r > b && r > g && r > 1.0f) {
    // red is too big
    g = g / r;
    b = b / r;
    r = 1.0f;
  } else if (g > b && g > r && g > 1.0f) {
    // green is too big
    r = r / g;
    b = b / g;
    g = 1.0f;
  } else if (b > r && b > g && b > 1.0f) {
    // blue is too big
    r = r / b;
    g = g / b;
    b = 1.0f;
  }
  // Apply gamma correction
  r = r <= 0.0031308f ? 12.92f * r : (1.0f + 0.055f) * powf(r, (1.0f / 2.4f)) - 0.055f;
  g = g <= 0.0031308f ? 12.92f * g : (1.0f + 0.055f) * powf(g, (1.0f / 2.4f)) - 0.055f;
  b = b <= 0.0031308f ? 12.92f * b : (1.0f + 0.055f) * powf(b, (1.0f / 2.4f)) - 0.055f;

  if (r > b && r > g) {
    // red is biggest
    if (r > 1.0f) {
      g = g / r;
      b = b / r;
      r = 1.0f;
    }
  } else if (g > b && g > r) {
    // green is biggest
    if (g > 1.0f) {
      r = r / g;
      b = b / g;
      g = 1.0f;
    }
  } else if (b > r && b > g) {
    // blue is biggest
    if (b > 1.0f) {
      r = r / b;
      g = g / b;
      b = 1.0f;
    }
  }
  rgb.r = byte(255.0f*r);
  rgb.g = byte(255.0f*g);
  rgb.b = byte(255.0f*b);
  rgb.a = 0;
}

void colorRGBtoXY(const CRGBA &rgb, float* xy) //rgb to coordinates (https://www.developers.meethue.com/documentation/color-conversions-rgb-xy)
{
  float X = rgb.r * 0.664511f + rgb.g * 0.154324f + rgb.b * 0.162028f;
  float Y = rgb.r * 0.283881f + rgb.g * 0.668433f + rgb.b * 0.047685f;
  float Z = rgb.r * 0.000088f + rgb.g * 0.072310f + rgb.b * 0.986039f;
  xy[0] = X / (X + Y + Z);
  xy[1] = Y / (X + Y + Z);
}
#endif // WLED_DISABLE_HUESYNC

//RRGGBB / WWRRGGBB order for hex
void colorFromDecOrHexString(CRGBA &rgb, const char* in) {
  if (in == nullptr || in[0] == 0) return;
  const char first = in[0];
  const bool isHex = first == '#' || first == 'h' || first == 'H';
  rgb = (uint32_t)strtoul(in, NULL, isHex ? 16 : 10);
}

//contrary to the colorFromDecOrHexString() function, this uses the more standard RRGGBB / RRGGBBWW order
bool colorFromHexString(CRGBA &rgb, const char* in) {
  if (in == nullptr) return false;
  size_t inputSize = strnlen(in, 9);
  if (inputSize != 6 && inputSize != 8) return false;

  uint32_t c = strtoul(in, NULL, 16);

  if (inputSize == 6) {
    rgb = c;
  } else {
    rgb = c >> 8;
    rgb.a = c & 0xFF;
  }
  return true;
}

static inline float minf(float v, float w)
{
  if (w > v) return v;
  return w;
}

static inline float maxf(float v, float w)
{
  if (w > v) return w;
  return v;
}

// adjust RGB values based on color temperature in K (range [2800-10200]) (https://en.wikipedia.org/wiki/Color_balance)
// called from bus manager when color correction is enabled!
uint32_t colorBalanceFromKelvin(uint16_t kelvin, uint32_t rgb)
{
  //remember so that slow colorKtoRGB() doesn't have to run for every setPixelColor()
  static CRGBA correctionRGB(0,0,0,0);
  static uint16_t lastKelvin = 0;
  if (lastKelvin != kelvin) colorKtoRGB(kelvin, correctionRGB);  // convert Kelvin to RGB
  lastKelvin = kelvin;
  CRGBA rgbw;
  rgbw.r = ((uint16_t) correctionRGB.r * R(rgb)) /255; // correct R
  rgbw.g = ((uint16_t) correctionRGB.g * G(rgb)) /255; // correct G
  rgbw.b = ((uint16_t) correctionRGB.b * B(rgb)) /255; // correct B
  rgbw.a =                               W(rgb);
  return rgbw.color32;
}

//approximates a Kelvin color temperature from an RGB color.
//this does no check for the "whiteness" of the color,
//so should be used combined with a saturation check (as done by auto-white)
//values from http://www.vendian.org/mncharity/dir3/blackbody/UnstableURLs/bbr_color.html (10deg)
//equation spreadsheet at https://bit.ly/30RkHaN
//accuracy +-50K from 1900K up to 8000K
//minimum returned: 1900K, maximum returned: 10091K (range of 8192)
uint16_t approximateKelvinFromRGB(uint32_t rgb) {
  //if not either red or blue is 255, color is dimmed. Scale up
  uint8_t r = R(rgb), b = B(rgb);
  if (r == b) return 6550; //red == blue at about 6600K (also can't go further if both R and B are 0)

  if (r > b) {
    //scale blue up as if red was at 255
    uint16_t scale = 0xFFFF / r; //get scale factor (range 257-65535)
    b = ((uint16_t)b * scale) >> 8;
    //For all temps K<6600 R is bigger than B (for full bri colors R=255)
    //-> Use 9 linear approximations for blackbody radiation blue values from 2000-6600K (blue is always 0 below 2000K)
    if (b < 33)  return 1900 + b       *6;
    if (b < 72)  return 2100 + (b-33)  *10;
    if (b < 101) return 2492 + (b-72)  *14;
    if (b < 132) return 2900 + (b-101) *16;
    if (b < 159) return 3398 + (b-132) *19;
    if (b < 186) return 3906 + (b-159) *22;
    if (b < 210) return 4500 + (b-186) *25;
    if (b < 230) return 5100 + (b-210) *30;
                 return 5700 + (b-230) *34;
  } else {
    //scale red up as if blue was at 255
    uint16_t scale = 0xFFFF / b; //get scale factor (range 257-65535)
    r = ((uint16_t)r * scale) >> 8;
    //For all temps K>6600 B is bigger than R (for full bri colors B=255)
    //-> Use 2 linear approximations for blackbody radiation red values from 6600-10091K (blue is always 0 below 2000K)
    if (r > 225) return 6600 + (254-r) *50;
    uint16_t k = 8080 + (225-r) *86;
    return (k > 10091) ? 10091 : k;
  }
}

// gamma lookup tables used for color correction (filled on 1st use (cfg.cpp & set.cpp))
uint8_t NeoGammaWLEDMethod::gammaT[256];

// re-calculates & fills gamma tables
void NeoGammaWLEDMethod::calcGammaTable(float gamma)
{
  for (size_t i = 1; i < 255; i++) {
    gammaT[i] = (int)(powf((float)i / 255.0f, gamma) * 255.0f + 0.5f);
  }
  gammaT[0]   = 0;    // gammaT[0] is always 0
  gammaT[255] = 255;  // gammaT[255] is always 255
  #ifdef WLED_DEBUG
  DEBUG_PRINT(F("Gamma table:"));
  for (unsigned i=0; i<256; i++) {
    if (!(i%16)) DEBUG_PRINTLN();
    DEBUG_PRINTF_P(PSTR("%4d,"), gammaT[i]);
  }
  DEBUG_PRINTLN();
  #endif
}

// used for color gamma correction
uint32_t NeoGammaWLEDMethod::Correct32(uint32_t color)
{
  uint8_t w = W(color);
  uint8_t r = R(color);
  uint8_t g = G(color);
  uint8_t b = B(color);
  return RGBW32(Correct(r), Correct(g), Correct(b), Correct(w));
}

uint32_t nullGamma32(uint32_t c) {
  return c;
}
