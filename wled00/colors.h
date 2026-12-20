#pragma once
#ifndef WLED_COLORS_H
#define WLED_COLORS_H

#define FASTLED_ALL_PINS_HARDWARE_SPI
#define FASTLED_ESP32_SPI_BUS HSPI
#include <FastLED.h>

//color mangling macros
#define RGBW32(r,g,b,w) (uint32_t((byte(w) << 24) | (byte(r) << 16) | (byte(g) << 8) | (byte(b))))
#define R(c) (byte((c) >> 16))
#define G(c) (byte((c) >> 8))
#define B(c) (byte(c))
#define W(c) (byte((c) >> 24))

struct CHSV32; // forward declaration
struct CRGBA;  // forward declaration

// similar to NeoPixelBus NeoGammaTableMethod but allows dynamic changes (superseded by NPB::NeoGammaDynamicTableMethod)
class NeoGammaWLEDMethod {
  public:
    static inline uint8_t Correct(uint8_t value)        { return gammaT[value]; };  // apply Gamma to single channel
    [[gnu::hot]] static uint32_t Correct32(uint32_t color);                         // apply Gamma to RGBW32 color (WLED specific, not used by NPB)
    static void calcGammaTable(float gamma);                                        // re-calculates & fills gamma tables
  private:
    static uint8_t gammaT[256];
};
#define gamma32(c) NeoGammaWLEDMethod::Correct32(c)
#define gamma8(c)  NeoGammaWLEDMethod::Correct(c)
uint32_t nullGamma32(uint32_t);

// addidion, blending & scaling
[[gnu::hot, gnu::pure]] uint32_t color_blend(uint32_t c1, uint32_t c2 , uint8_t blend);
inline uint32_t color_blend16(uint32_t c1, uint32_t c2, uint16_t b) { return color_blend(c1, c2, (b >> 8) + ((uint8_t)b >> 7)); }; // add a bit of rounding
[[gnu::hot, gnu::pure]] uint32_t color_add(uint32_t c1, uint32_t c2, bool preserveCR=false);
[[gnu::hot]] void fast_color_add(uint32_t &c1, uint32_t c2, uint8_t scale = 255);
[[gnu::hot]] void fast_color_scale(uint32_t &c1, uint8_t scale);
[[gnu::hot, gnu::pure]] uint32_t color_fade(uint32_t c1, uint8_t amount, bool video=false);
#ifndef FASTLED_VERSION
inline uint8_t scale8(uint8_t i, uint8_t scale) { return (uint16_t(i) * (1 + scale)) >> 8; }
#endif

// palette functions
[[gnu::hot]] CRGBA ColorFromPaletteWLED(const CRGBPalette16 &pal, uint8_t index, uint8_t brightness = (uint8_t)255U, TBlendType blendType = LINEARBLEND);
CRGBPalette16 generateHarmonicRandomPalette(const CRGBPalette16 &basepalette);
CRGBPalette16 generateRandomPalette();
void loadCustomPalettes();
void removeCustomPalette(size_t index);
#define getPaletteCount() (FIXED_PALETTE_COUNT + customPalettes.size())
#ifndef ESP8266
[[gnu::hot]] CRGBA ColorFromPaletteWLED(const CRGBPalette256 &pal, uint8_t index, uint8_t brightness = (uint8_t)255U, TBlendType blendType = NOBLEND);
void upscalePalette(const struct CRGBPalette16& srcpal16, struct CRGBPalette256& destpal256);
CRGBPalette16 downscalePalette(const CRGBPalette256 &src);
#endif
// templated 1:1 copy of FastLED's nblendPaletteTowardPalette
// very slow for large palettes (CRGBPalette256)
template <class T>
void _nblendPaletteTowardPalette(T& current, const T& target, size_t maxChanges = sizeof(T)/2) {
  size_t   changes = 0;
  uint8_t* p1 = (uint8_t*)current.entries;
  uint8_t* p2 = (uint8_t*)target.entries;

  constexpr size_t totalChannels = sizeof(T);
  for (size_t i = 0; i < totalChannels && changes < maxChanges; ++i) {
    // if the values are equal, no changes are needed
    if (p1[i] == p2[i]) { continue; }

    // if the current value is less than the target, increase it by one
    if (p1[i] < p2[i]) { ++p1[i]; ++changes; } else

    // if the current value is greater than the target,
    // increase it by one (or two if it's still greater).
    if (p1[i] > p2[i]) {
      --p1[i]; ++changes;
      if (p1[i] > p2[i]) { --p1[i]; }
    }
  }
}

// color conversion functions
inline __attribute__((always_inline)) uint32_t colorFromRgbw(byte* rgbw) { return RGBW32(rgbw[0], rgbw[1], rgbw[2], rgbw[3]); }
void setRandomColor(CRGBA &rgb);                // will choose random color (alpha/white is always 0)
void hsv2rgb(const CHSV32& hsv, CRGBA &rgb);    // converts HSV into RGB (does not affect alpha/white)
void rgb2hsv(const CRGBA& rgb, CHSV32& hsv);    // converts RGB into HSV (ignores alpha/white)
void colorKtoRGB(uint16_t kelvin, CRGBA &rgb);    // alpha/white is always 0
void colorCTtoRGB(uint16_t mired, CRGBA &rgb);    // white spectrum to rgb (alpha/white is always 0)
void colorXYtoRGB(float x, float y, CRGBA &rgb);  // only defined if huesync disabled TODO
void colorRGBtoXY(const CRGBA rgb, float* xy);    // only defined if huesync disabled TODO
void colorFromDecOrHexString(CRGBA &rgb, const char* in); // considers string as (WW)RRGGBB
bool colorFromHexString(CRGBA &rgb, const char* in);      // considers string as RRGGBB(WW) (returns false if string is not 6 or 8 chars long)
uint32_t colorBalanceFromKelvin(uint16_t kelvin, uint32_t rgb);
uint16_t approximateKelvinFromRGB(uint32_t rgb);

// CRGBA is like FastLED's CRGB but has an alpha channel
// in some cases it can be used as RGBW (where W is alpha channel)
// in such case opacity functions will not work as expected
struct CRGBA {
  union {
      uint32_t color32; // Access as a 32-bit value (0xAARRGGBB)
      struct {
        union {
          uint8_t b;
          uint8_t blue;
        };
        union {
          uint8_t g;
          uint8_t green;
        };
        union {
          uint8_t r;
          uint8_t red;
        };
        union {
          uint8_t a;
          uint8_t alpha;
        };
      };
      uint8_t raw[4];   // Access as an array in the order B, G, R, alpha
  };

  // Default constructor
  inline CRGBA() = default;

  // Constructor from a 32-bit color (0xAARRGGBB or 0xWWRRGGBB)
  inline __attribute__((always_inline)) CRGBA(uint32_t color) : color32(color|0xFF000000) {} // assumes no alpha or white is encoded in highest byte

  // Constructor with r, g, b, alpha values (use this constructor to create RGBW color, where W is encoded in alpha channel)
  inline __attribute__((always_inline)) CRGBA(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha = 255) : b(blue), g(green), r(red), a(alpha) {}

  // Constructor from CHSV32
  inline __attribute__((always_inline)) CRGBA(const CHSV32& hsv) { hsv2rgb(hsv, *this); a = 255; }

  // set opacity (alpha channel) to a specific value (0-255)
  inline __attribute__((always_inline)) CRGBA& setOpacity(uint8_t alpha) { a = alpha; return *this; }
  inline __attribute__((always_inline)) CRGBA  opacity(uint8_t amount) const { CRGBA c(*this); c.a = amount; return c; }
  inline __attribute__((always_inline)) bool   isOpaque() const { return a == 255; }
  inline __attribute__((always_inline)) bool   isTransparent() const { return a == 0; }

  // Fade alpha channel (make transparent by amount)
  inline __attribute__((always_inline)) CRGBA& nfadeOut(uint8_t amount) { a = ((uint16_t)a*(256-amount)) >> 8; return *this; }
  inline __attribute__((always_inline)) CRGBA  fadeOut(uint8_t amount) const { CRGBA c(*this); c.a = ((uint16_t)c.a*(256-amount)) >> 8; return c; }

  // maintain compatibility with FastLED
  CRGBA& nscale8(uint8_t scale);
  inline __attribute__((always_inline)) CRGBA& nscale8_white(uint8_t scale) { fast_color_scale(color32, scale); return *this; }
  inline __attribute__((always_inline)) CRGBA  scale8(uint8_t scale) const { CRGBA c(*this); c.nscale8(scale); return c; }
  inline __attribute__((always_inline)) CRGBA  scale8_white(uint8_t scale) const { CRGBA c(*this); c.nscale8_white(scale); return c; }

  // maintain compatibility with FastLED
  inline CRGBA& nscale8_video(uint8_t scale) {
    uint32_t remains = ((uint32_t)(r && scale)<<16) | ((uint32_t)(g && scale)<<8) | (b && scale);
    nscale8(scale);
    color32 += remains; // add back the remains (1 per non-zero channel)
    return *this;
  }
  inline CRGBA& nscale8_video_white(uint8_t scale) {
    uint32_t remains = ((uint32_t)(a && scale)<<24) | ((uint32_t)(r && scale)<<16) | ((uint32_t)(g && scale)<<8) | (b && scale);
    nscale8_white(scale);
    color32 += remains; // add back the remains (1 per non-zero channel)
    return *this;
  }
  inline __attribute__((always_inline)) CRGBA scale8_video(uint8_t scale) const { CRGBA c(*this); c.nscale8_video(scale); return c; }
  inline __attribute__((always_inline)) CRGBA scale8_video_white(uint8_t scale) const { CRGBA c(*this); c.nscale8_video_white(scale); return c; }

  // blend c2 into this color by amount (0-255; 0 = no c2, 255 = full c2)
  inline __attribute__((always_inline)) CRGBA& nblend(CRGBA c2, uint8_t amount) { color32 = color_blend(color32, c2.color32, amount); return *this; }
  inline __attribute__((always_inline)) CRGBA& nblend(CRGBA c2, uint16_t amount) { return nblend(c2, (uint8_t)((amount>>8)+((amount>>7)&1))); }
  inline __attribute__((always_inline)) CRGBA  blend(const CRGBA c2, uint8_t amount) const { CRGBA c(*this); c.nblend(c2, amount); return c; }
  inline __attribute__((always_inline)) CRGBA  blend(const CRGBA c2, uint16_t amount) const { CRGBA c(*this); c.nblend(c2, (uint8_t)((amount>>8)+((amount>>7)&1))); return c; }

  // add c2 into this color, scaling c2 by its alpha channel; if preserveCR is true, the resulting color is scaled to preserve the original color ratio
  CRGBA& nadd(const CRGBA &c2, bool preserveCR = false);
  inline __attribute__((always_inline)) CRGBA& add_white(CRGBA c2, bool preserveCR = false) { color32 = color_add(color32, c2.color32, preserveCR); return *this; }
  inline __attribute__((always_inline)) CRGBA& nadd(uint8_t x) { return nadd(CRGBA(x,x,x)); }
  inline __attribute__((always_inline)) CRGBA  add(CRGBA c2, bool preserveCR = false) { CRGBA c(*this); c.nadd(c2, preserveCR); return c; }
  inline __attribute__((always_inline)) CRGBA  add(uint8_t x) const { CRGBA c(*this); c.nadd(CRGBA(x,x,x)); return c; }

  // maintain compatibility with FastLED
  inline __attribute__((always_inline)) CRGBA& fadeToBlackBy(uint8_t amount) { return nscale8(255 - amount); }

  inline __attribute__((always_inline)) uint8_t getAverageLight() const { return (unsigned(r) + unsigned(g) + unsigned(b)) * unsigned(a) / (3*255); }
  inline __attribute__((always_inline)) uint8_t getPureValue() const { return (unsigned(r) * 77 + unsigned(g) * 150 + unsigned(b) * 29) >> 8; }
  // get the average of the R, G, B values
  inline __attribute__((always_inline)) uint8_t getRGBaverage() const {
    return ((r + g + b) * 21846) >> 16; // x*21846>>16 is equal to "divide by 3"
  }

  CRGBA&  desaturate(uint8_t amount);

  // custom operators to shorten code (see: https://en.cppreference.com/w/cpp/language/operators.html for friend operators)

  // Access as an array
  inline __attribute__((always_inline)) uint8_t& operator[](size_t x) { return raw[x]; }

  // Assignment from 32-bit RGBW color
  inline __attribute__((always_inline)) CRGBA& operator=(uint32_t color) { color32 = color; return *this; }

  // Assignment from CHSV32
  inline __attribute__((always_inline)) CRGBA& operator=(const CHSV32& hsv) { hsv2rgb(hsv, *this); a = 255; return *this;}

  // Scaling assignment
  inline __attribute__((always_inline)) CRGBA& operator*=(uint8_t scale) { return nscale8(scale); }
  inline __attribute__((always_inline)) CRGBA& operator/=(uint8_t scale) { return nscale8(255 - scale); }

  // video scaling: make sure colors do not dim to zero if they started non-zero
  inline __attribute__((always_inline)) CRGBA& operator%=(uint8_t scale) { return nscale8_video(scale); }

  // Comparison
  inline __attribute__((always_inline)) bool operator==(const CRGBA &rhs)   { return color32 == rhs.color32; }
  inline __attribute__((always_inline)) bool operator==(const uint32_t rhs) { return (color32 & 0x00FFFFFF) == (rhs & 0x00FFFFFF); } // ignore white or alpha
  inline __attribute__((always_inline)) bool operator!=(const CRGBA &rhs)   { return color32 != rhs.color32; }
  inline __attribute__((always_inline)) bool operator!=(const uint32_t rhs) { return (color32 & 0x00FFFFFF) != (rhs & 0x00FFFFFF); } // ignore white or alpha
  
  // Addition assignment with scaling of added color
  inline __attribute__((always_inline)) CRGBA& operator+=(const CRGBA& rhs) { return nadd(rhs, false); }
  inline __attribute__((always_inline)) CRGBA& operator+=(uint8_t x)        { return nadd(CRGBA(x,x,x), false); }

  inline CRGBA& operator-=(const CRGBA& rhs) {
    auto qsub8 = [](uint8_t a, uint8_t b) { return a > b ? a - b : 0; };
    r = qsub8(r, rhs.r*(rhs.a+1)>>8);
    g = qsub8(g, rhs.g*(rhs.a+1)>>8);
    b = qsub8(b, rhs.b*(rhs.a+1)>>8);
    return *this;
  }

  inline CRGBA& operator-=(uint8_t x) {
    auto qsub8 = [](uint8_t a, uint8_t b) { return a > b ? a - b : 0; };
    r = qsub8(r, x);
    g = qsub8(g, x);
    b = qsub8(b, x);
    return *this;
  }

  // Saturate channels
  inline CRGBA& operator|=(const CRGBA& rhs) {
    if (rhs.r > r) r = rhs.r;
    if (rhs.g > g) g = rhs.g;
    if (rhs.b > b) b = rhs.b;
    if (rhs.a > a) a = rhs.a;
    return *this;
  }

  inline __attribute__((always_inline)) CRGBA operator+(uint8_t x) const { CRGBA res = *this; res += CRGBA(x,x,x); return res; }
  //inline CRGBA operator+(CRGBA rhs) const { CRGBA res = *this; res += rhs;          return res; } // prefer friend version below
  inline __attribute__((always_inline)) CRGBA operator|(uint8_t x) const { CRGBA res = *this; res |= CRGBA(x,x,x); return res; }

  // friend operators (to allow optimization of chained operators)
  friend inline __attribute__((always_inline)) CRGBA operator*(CRGBA lhs, const uint8_t scale)        { lhs *= scale; return lhs; }
  friend inline __attribute__((always_inline)) CRGBA operator/(CRGBA lhs, const uint8_t scale)        { lhs /= scale; return lhs; }
  friend inline __attribute__((always_inline)) CRGBA operator%(CRGBA lhs, const uint8_t scale)        { lhs %= scale; return lhs; }
  friend inline __attribute__((always_inline)) CRGBA operator+(CRGBA lhs, const CRGBA& rhs)           { lhs += rhs;   return lhs; }
  friend inline __attribute__((always_inline)) CRGBA operator+(CRGBA lhs, const uint8_t x)            { lhs += x;     return lhs; }
  friend inline __attribute__((always_inline)) CRGBA operator-(CRGBA lhs, const CRGBA& rhs)           { lhs -= rhs;   return lhs; }
  friend inline __attribute__((always_inline)) CRGBA operator-(CRGBA lhs, const uint8_t x)            { lhs -= x;     return lhs; }
  friend inline __attribute__((always_inline)) CRGBA operator|(CRGBA lhs, const CRGBA& rhs)           { lhs |= rhs;   return lhs; }
  friend inline __attribute__((always_inline)) bool  operator==(const CRGBA& lhs, const CRGBA& rhs)   { return lhs.color32 == rhs.color32; }
  friend inline __attribute__((always_inline)) bool  operator!=(const CRGBA& lhs, const CRGBA& rhs)   { return lhs.color32 != rhs.color32; }
  friend inline __attribute__((always_inline)) bool  operator==(const CRGBA& lhs, const uint32_t rhs) { return (lhs.color32 & 0x00FFFFFF) == (rhs & 0x00FFFFFF); } // ignore white or alpha
  friend inline __attribute__((always_inline)) bool  operator!=(const CRGBA& lhs, const uint32_t rhs) { return (lhs.color32 & 0x00FFFFFF) != (rhs & 0x00FFFFFF); } // ignore white or alpha

  // Conversion operator to uint32_t (!!! will strip alpha channel, producing 0x00RRGGBB)
  explicit inline __attribute__((always_inline)) operator uint32_t() const { return color32 & 0x00FFFFFF; }

#ifdef FASTLED_VERSION
  // Constructor from CRGB
  inline __attribute__((always_inline)) CRGBA(const CRGB &rgb) : b(rgb.b), g(rgb.g), r(rgb.r), a(255) {}

  // Assignment from CRGB
  inline __attribute__((always_inline)) CRGBA& operator=(const CRGB& rgb) { b = rgb.b; g = rgb.g; r = rgb.r; a = 255; return *this; }
  inline __attribute__((always_inline)) CRGBA& operator=(CRGB&& rgb) { b = rgb.b; g = rgb.g; r = rgb.r; a = 255; rgb = (uint32_t)0; return *this; }

  // Addition from CRGB
  friend inline __attribute__((always_inline)) CRGBA operator+(CRGBA lhs, const CRGB& rhs) { lhs += rhs; return lhs; }

  // Conversion operator to CRGB
  inline __attribute__((always_inline)) operator CRGB() const { return CRGB(r, g, b); }
#endif
};

struct CHSV32 { // 32bit HSV color with 16bit hue for more accurate conversions
  union {
    struct {
      union {
        uint16_t h;  // hue
        uint16_t hue;
      };
      union {
        uint8_t s;   // saturation
        uint8_t saturation;
      };
      union {
        uint8_t v;   // value
        uint8_t value;
      };
    };
    uint32_t raw;    // 32bit access
  };
  inline CHSV32() = default; // default constructor
  /// Allow construction from hue, saturation, and value
  /// @param ih input hue
  /// @param is input saturation
  /// @param iv input value
  inline CHSV32(uint16_t ih, uint8_t is, uint8_t iv) // constructor from 16bit h, s, v
    : h(ih), s(is), v(iv) {}
  inline CHSV32(uint8_t ih, uint8_t is, uint8_t iv) // constructor from 8bit h, s, v
    : h((uint16_t)ih << 8), s(is), v(iv) {}
  inline CHSV32(const CHSV& chsv)  // constructor from CHSV
    : h((uint16_t)chsv.h << 8), s(chsv.s), v(chsv.v) {}
  inline CHSV32(const CRGBA& rgb) { rgb2hsv(rgb, *this); } // constructor from CRGBA
  inline CHSV32(uint32_t rgb) { rgb2hsv(rgb, *this); } // constructor from uint32_t (represented as 0x00RRGGBB)

  #ifdef FASTLED_VERSION
  explicit inline operator CHSV() const { return CHSV((uint8_t)(h >> 8), s, v); } // typecast to CHSV
  #endif
};

#ifdef FASTLED_VERSION
inline CHSV rgb2hsv(const CRGB c) { CHSV32 hsv; rgb2hsv(CRGBA(c), hsv); return CHSV(hsv); } // CRGB to hsv
#endif

// declared after CRGBA and CHSV32 have been defined
inline void colorHStoRGB(uint16_t hue, byte sat, CRGBA &rgb) { hsv2rgb(CHSV32(hue, sat, 255), rgb); }
inline uint16_t approximateKelvinFromRGB(CRGBA rgb) { return approximateKelvinFromRGB((uint32_t)rgb); }

// palettes
extern const TProgmemRGBPalette16* const fastledPalettes[];
extern const uint8_t* const gGradientPalettes[];

#endif