#include "wled.h"

#ifdef WLED_ENABLE_LOXONE

/*
 * Parser for Loxone formats
 */
bool parseLx(int lxValue, CRGBA &rgbw)
{
  DEBUG_PRINT(F("LX: Lox = "));
  DEBUG_PRINTLN(lxValue);

  bool ok = false;
  float lxRed = 0, lxGreen = 0, lxBlue = 0;

  if (lxValue < 200000000) {
    // Loxone RGB
    ok = true;
    lxRed = roundf((lxValue % 1000) * 2.55f);
    lxGreen = roundf(((lxValue / 1000) % 1000) * 2.55f);
    lxBlue = roundf(((lxValue / 1000000) % 1000) * 2.55f);
  } else if ((lxValue >= 200000000) && (lxValue <= 201006500)) {
    // Loxone Lumitech
    ok = true;
    float tmpBri = floorf((lxValue - 200000000) / 10000); ;
    uint16_t ct = (lxValue - 200000000) - (((uint8_t)tmpBri) * 10000);

    tmpBri *= 2.55f;
    tmpBri = constrain(tmpBri, 0.0f, 255.0f) / 255.0f; // normalize [0.0,1.0]

    colorKtoRGB(ct, rgbw);
    lxRed = rgbw.r; lxGreen = rgbw.g; lxBlue = rgbw.b;

    lxRed *= tmpBri;
    lxGreen *= tmpBri;
    lxBlue *= tmpBri;
  }

  if (ok) {
    rgbw.r = (uint8_t) constrain(lxRed, 0, 255);
    rgbw.g = (uint8_t) constrain(lxGreen, 0, 255);
    rgbw.b = (uint8_t) constrain(lxBlue, 0, 255);
    rgbw.a = 0;
    return true;
  }
  return false;
}

#endif
