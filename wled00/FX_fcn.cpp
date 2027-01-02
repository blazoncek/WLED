/*
  WS2812FX_fcn.cpp contains all utility functions
  Harm Aldick - 2016
  www.aldick.org

  Copyright (c) 2016  Harm Aldick
  Licensed under the EUPL v. 1.2 or later
  Adapted from code originally licensed under the MIT license

  Modified heavily for WLED
*/
#include "wled.h"
#include <forward_list>
#include <StreamUtils.h>

/*
  Custom per-LED mapping has moved!
  Create a file "ledmap.json" using the edit page. See: https://kno.wled.ge/advanced/mapping/
*/

static_assert(MAX_NUM_SEGMENTS >= WLED_MAX_BUSSES, "Max segments must be at least max number of busses!");

#ifdef WLED_DEBUG_FX
  #warning Effect debugging enabled. Performance may suffer.
#endif

///////////////////////////////////////////////////////////////////////////////
// Segment class implementation
///////////////////////////////////////////////////////////////////////////////
unsigned      Segment::_usedSegmentData   = 0U; // amount of RAM all segments use for their data[]
uint16_t      Segment::maxWidth           = DEFAULT_LED_COUNT;
uint16_t      Segment::maxHeight          = 1;
unsigned      Segment::_vLength           = 0;
unsigned      Segment::_vWidth            = 0;
unsigned      Segment::_vHeight           = 0;
CRGBA         Segment::_currentColors[NUM_COLORS] = {{0,0,0},{0,0,0},{0,0,0}};
CRGBPaletteD  Segment::_currentPalette    = CRGBPaletteD(CRGB::Black);
CRGBPalette16 Segment::_randomPalette     = generateRandomPalette();  // was CRGBPalette16(DEFAULT_COLOR);
CRGBPalette16 Segment::_newRandomPalette  = generateRandomPalette();  // was CRGBPalette16(DEFAULT_COLOR);
uint16_t      Segment::_lastPaletteChange = 0; // in seconds; perhaps it should be per segment
uint16_t      Segment::_nextPaletteBlend  = 0; // in millis

uint16_t Segment::_clipStart = 0;
uint16_t Segment::_clipStop = 0;
uint8_t  Segment::_clipStartY = 0;
uint8_t  Segment::_clipStopY = 1;

Segment::Segment(uint16_t sStart, uint16_t sStop, uint16_t sStartY, uint16_t sStopY)
: pixels(nullptr)
, _t(nullptr)
, data(nullptr)
, name(nullptr)
, next_time(0)
, step(0)
, call(0)
, aux0(0)
, aux1(0)
, colors{BLACK,BLACK,BLACK}
, start(sStart)
, stop(sStop > sStart ? sStop : sStart+1) // minimum length is 1
, startY(sStartY)
, stopY(sStopY > sStartY ? sStopY : sStartY+1) // minimum height is 1
, offset(0)
, options(SELECTED | SEGMENT_ON | ZOOM_WRAP | ZOOM_MIRROR) // default: selected, on, zoom wrap & mirror
, grouping(1)
, spacing(0)
, opacity(255)
, cct(127)
, mode(DEFAULT_MODE)
, palette(0)
, speed(DEFAULT_SPEED)
, intensity(DEFAULT_INTENSITY)
, custom1(DEFAULT_C1)
, custom2(DEFAULT_C2)
, custom3(DEFAULT_C3)
, check1(false)
, check2(false)
, check3(false)
, blendMode(0)    // top blend mode
, zoomAmount(8)   // no zoom
, rotateSpeed(8)  // no rotation
, blurAmount(0)   // no bluring
, _dataLen(0)
, _default_palette(6) // PartyColors
, _capabilities(0)
, _rotatedAngle(0)
{
  DEBUGFX_PRINTF_P(PSTR("-- Creating segment: %p [%d,%d:%d,%d]\n"), this, (int)start, (int)stop, (int)startY, (int)stopY);
  reallocatePixelBuffer();
  if (!pixels) {
    DEBUGFX_PRINTF_P(PSTR("!!! Not enough RAM for pixel buffer !!! (%u)\n"), length() * sizeof(CRGBA));
    extern byte errorFlag;
    errorFlag = ERR_NORAM_PX;
    //stop = 0; // mark segment as inactive/invalid
  }
  refreshLightCapabilities();
}

// copy constructor
Segment::Segment(const Segment &orig) {
  DEBUGFX_PRINTF_P(PSTR("-- Copy segment constructor: %p -> %p\n"), &orig, this);
  memcpy((void*)this, (void*)&orig, sizeof(Segment));
  _t   = nullptr; // copied segment cannot be in transition
  name = nullptr;
  data = nullptr;
  _dataLen = 0;
  pixels = nullptr;
  if (!stop) return;  // nothing to do if segment is inactive/invalid
  if (orig.pixels) {
    reallocatePixelBuffer();
    if (pixels) {
      memcpy(pixels, orig.pixels, sizeof(CRGBA) * orig.length());
      if (orig.name) { name = static_cast<char*>(d_malloc(strlen(orig.name)+1)); if (name) strcpy(name, orig.name); }
      if (orig.data) { if (allocateData(orig._dataLen)) memcpy(data, orig.data, orig._dataLen); }
    } else {
      DEBUGFX_PRINTLN(F("!!! Not enough RAM for pixel buffer !!!"));
      errorFlag = ERR_NORAM_PX;
      //stop = 0; // mark segment as inactive/invalid
    }
  } //else stop = 0; // mark segment as inactive/invalid
}

// move constructor
Segment::Segment(Segment &&orig) noexcept {
  DEBUGFX_PRINTF_P(PSTR("-- Move segment constructor: %p -> %p\n"), &orig, this);
  memcpy((void*)this, (void*)&orig, sizeof(Segment));
  orig._t   = nullptr; // old segment cannot be in transition any more
  orig.name = nullptr;
  orig.data = nullptr;
  orig._dataLen = 0;
  orig.pixels = nullptr;
}

// copy assignment
Segment& Segment::operator= (const Segment &orig) {
  DEBUGFX_PRINTF_P(PSTR("-- Copying segment: %p -> %p\n"), &orig, this);
  if (this != &orig) {
    cleanup();  // also erases pointers to allocated data
    // copy source
    memcpy((void*)this, (void*)&orig, sizeof(Segment));
    if (!stop) return *this;  // nothing to do if segment is inactive/invalid
    // copy source data
    if (orig.pixels) {
      reallocatePixelBuffer();
      if (pixels) {
        memcpy(pixels, orig.pixels, sizeof(CRGBA) * orig.length());
        if (orig.name) { name = static_cast<char*>(d_malloc(strlen(orig.name)+1)); if (name) strcpy(name, orig.name); }
        if (orig.data) { if (allocateData(orig._dataLen)) memcpy(data, orig.data, orig._dataLen); }
      } else {
        DEBUGFX_PRINTLN(F("!!! Not enough RAM for pixel buffer !!!"));
        errorFlag = ERR_NORAM_PX;
        //stop = 0; // mark segment as inactive/invalid
      }
    } //else stop = 0; // mark segment as inactive/invalid
  }
  return *this;
}

// move assignment
Segment& Segment::operator= (Segment &&orig) noexcept {
  DEBUGFX_PRINTF_P(PSTR("-- Moving segment: %p -> %p\n"), &orig, this);
  if (this != &orig) {
    cleanup();
    // move source data
    memcpy((void*)this, (void*)&orig, sizeof(Segment));
    orig.name = nullptr;
    orig.data = nullptr;
    orig._dataLen = 0;
    orig.pixels = nullptr;
    orig._t = nullptr; // old segment cannot be in transition
  }
  return *this;
}

void Segment::apply(const Segment::Parameters &p) {
  DEBUGFX_PRINTF_P(PSTR("-- Parameters: [%d,%d]:[%d,%d] p:%d,%d,%d c:[%08x,%08x,%08x] lD:%d D:%x\n"),
    (int)p.start, (int)p.stop, (int)p.startY, (int)p.stopY,
    (int)p.mode, (int)p.palette, (int)p.opacity,
    (int)p.colors[0].color32, (int)p.colors[1].color32, (int)p.colors[2].color32,
    (int)p.modeDefaults, p.differsFrom(*this)
  );
  // this may stop transition
  setGeometry(p.start, p.stop, p.grouping, p.spacing, p.offset, p.startY, p.stopY, p.map1D2D);
  if (stop == 0) return; // segment has become inactive, stop processing
  refreshLightCapabilities(); // fix for #3403
  if (getLightCapabilities() & (SEG_CAPABILITY_RGB | SEG_CAPABILITY_W)) {
    // these start or update transition
    setMode(p.mode, p.modeDefaults);
    if (!p.modeDefaults) setPalette(getLightCapabilities() & SEG_CAPABILITY_RGB ? p.palette : 0); // only apply palette to RGB segment
    setOpacity(p.opacity);
    setCCT(p.cct);
    for (size_t i = 0; i < NUM_COLORS; i++) setColor(i, p.colors[i].color32); // correctly sets W/alpha
  } else {
    // On/Off segments can't have colors, palettes, cct, opacity or transitions
    mode = p.mode;
    palette = 0;
    opacity = p.opacity ? 255 : 0;
    cct = 127;
    colors[0].color32 = ULTRAWHITE;
    colors[1].color32 = BLACK;
    colors[2].color32 = BLACK;
  }
  if (on != p.on) setOption(SEG_OPTION_ON, p.on);
  // these do not start transition
  options = (options & 0b1100000000100101U) | (p.options & ~0b1100000000100101U); // ignore "selected", "set", "on" and "reset" options ("on" set above)
  if (!p.modeDefaults) {
    // if loading defaults is requested then we do not apply manually defined values (that would be an uncommon scenario)
    speed = p.speed;
    intensity = p.intensity;
    custom1 = p.custom1;
    custom2 = p.custom2;
    custom3 = p.custom3;
    check1 = p.check1;
    check2 = p.check2;
    check3 = p.check3;
  }
  blendMode = p.blendMode;
  zoomAmount = p.zoomAmount;
  rotateSpeed = p.rotateSpeed;
  blurAmount = p.blurAmount;
}

// allocates effect data buffer on heap and initialises (erases) it
bool Segment::allocateData(size_t len) {
  if (len == 0) return false;    // nothing to do
  if (data && _dataLen >= len) { // already allocated enough (reduce fragmentation)
    if (call == 0) memset(data, 0, len);  // erase buffer if called during effect initialisation
    return true;
  }
  //DEBUGFX_PRINTF_P(PSTR("--   Allocating data (%d): %p\n"), len, this);
  // limit to MAX_SEGMENT_DATA if there is no PSRAM, otherwise prefer functionality over speed
  #ifndef BOARD_HAS_PSRAM
  if (Segment::getUsedSegmentData() + len - _dataLen > MAX_SEGMENT_DATA) {
    // not enough memory
    DEBUGFX_PRINTF_P(PSTR("FX data limit reached: %d/%d !!!\n"), len, Segment::getUsedSegmentData());
    errorFlag = ERR_NORAM;
    return false;
  }
  #endif
  Segment::addUsedSegmentData(-_dataLen); // subtract original buffer size (is 0 if no buffer was allocated)
  d_free(data); // free data and try to allocate again (segment buffer may be blocking continuous heap)
  // prefer DRAM over PSRAM on ESP32 since it is faster
  data = static_cast<byte*>(d_calloc(len, sizeof(data[0])));
  if (data) {
    Segment::addUsedSegmentData(len);
    _dataLen = len;
    //DEBUGFX_PRINTF_P(PSTR("---  Allocated data (%p): %d/%d -> %p\n"), this, len, Segment::getUsedSegmentData(), data);
    return true;
  }
  // allocation failed
  DEBUGFX_PRINTLN(F("!!! FX data allocation failed. !!!"));
  errorFlag = ERR_NORAM;
  return false;
}

void Segment::deallocateData() {
  if (!data) { _dataLen = 0; return; }
  //if ((Segment::getUsedSegmentData() > 0) && (_dataLen > 0)) { // check that we don't have a dangling / inconsistent data pointer
    DEBUGFX_PRINTF_P(PSTR("-- Released FX data (%p): %d/%d -> %p\n"), this, _dataLen, Segment::getUsedSegmentData(), data);
    d_free(data);
  //}
  data = nullptr;
  Segment::addUsedSegmentData(_dataLen <= Segment::getUsedSegmentData() ? -_dataLen : -Segment::getUsedSegmentData());
  _dataLen = 0;
}

/**
  * If reset of this segment was requested, clears runtime
  * settings of this segment.
  * Must not be called while an effect mode function is running
  * because it could access the data buffer and this method
  * may free that data buffer.
  */
void Segment::resetIfRequired() {
  if (!(reset && isActive())) return;
  DEBUGFX_PRINTF_P(PSTR("-- Segment reset: %p\n"), this);
  #ifdef WLED_ENABLE_GIF
  if (mode == FX_MODE_IMAGE) endImagePlayback(this);
  #endif
  if (_dataLen > FAIR_DATA_PER_SEG) deallocateData();   // do not keep large allocations
  else if (data && _dataLen > 0) memset(data, 0, _dataLen);  // prevent heap fragmentation (just erase buffer instead of deallocateData())
  if (pixels) for (size_t i = 0; i < length(); i++) pixels[i] = hasWhite() ? BLACK : CRGBA(BLACK); // clear pixel buffer
  next_time = 0; step = 0; call = 0; aux0 = 0; aux1 = 0;
  reset = false;
}

CRGBPaletteD &Segment::loadPalette(CRGBPaletteD &targetPalette, uint8_t pal) {
  // there is one randomy generated palette (1) followed by 4 palettes created from segment colors (2-5)
  // those are followed by 7 fastled palettes (6-12) and 59 gradient palettes (13-71)
  // then come the custom palettes (255,254,...) growing downwards from 255 (255 being 1st custom palette)
  // palette 0 is a varying palette depending on effect and may be replaced by segment's color if so
  // instructed in color_from_palette()
  if (pal > FIXED_PALETTE_COUNT && pal < 255-customPalettes.size()+1) pal = 0; // out of bounds palette
  //default palette. Differs depending on effect
  if (pal == 0) pal = _default_palette; // _default_palette is set in setMode()
  switch (pal) {
    case 0: //default palette. Invalid entry, kept for "just in case".
      targetPalette = *fastledPalettes[0];
      break;
    case 1: //randomly generated palette
      targetPalette = _randomPalette; //random palette is generated at intervals in handleRandomPalette()
      break;
    case 2: {//primary color only
      CRGB prim = colors[0];
      targetPalette = CRGBPaletteD(prim);
      break;}
    case 3: {//primary + secondary
      CRGB prim = colors[0];
      CRGB sec  = colors[1];
      targetPalette = CRGBPaletteD(prim,prim,sec,sec);
      break;}
    case 4: {//primary + secondary + tertiary
      CRGB prim = colors[0];
      CRGB sec  = colors[1];
      CRGB ter  = colors[2];
      targetPalette = CRGBPaletteD(ter,sec,prim);
      break;}
    case 5: {//primary + secondary (+tertiary if not off), more distinct
      CRGB prim = colors[0];
      CRGB sec  = colors[1];
      if (colors[2] != BLACK) {
        CRGB ter = colors[2];
        targetPalette = CRGBPaletteD(prim,prim,prim,prim,prim,sec,sec,sec,sec,sec,ter,ter,ter,ter,ter,prim);
      } else {
        targetPalette = CRGBPaletteD(prim,prim,prim,prim,prim,prim,prim,prim,sec,sec,sec,sec,sec,sec,sec,sec);
      }
      break;}
    default: //progmem palettes
      if (pal < DYNAMIC_PALETTE_COUNT + FASTLED_PALETTE_COUNT) { // palette 6 - 12, fastled palettes
        targetPalette = *fastledPalettes[pal - DYNAMIC_PALETTE_COUNT];
      } else {
        byte tcp[72];
        if (pal > 255 - customPalettes.size())
          memcpy(tcp, &(customPalettes[255 - pal]), sizeof(tcp));
        else
          memcpy_P(tcp, (byte*)pgm_read_dword(&(gGradientPalettes[pal - (DYNAMIC_PALETTE_COUNT + FASTLED_PALETTE_COUNT)])), sizeof(tcp));
        targetPalette.loadDynamicGradientPalette(tcp);
      }
      break;
  }
  return targetPalette;
}

// starting a transition has to occur before change so we get current values 1st
void Segment::startTransition(uint16_t dur, bool segmentCopy) {
  if (dur == 0 || !isActive()) {
    if (isInTransition()) _t->_dur = 0;
    return;
  }
  if (pixels == nullptr) segmentCopy = false;

  // check if we have enough memory to store old segment if requested
  unsigned freeMem = getFreeHeapSize() - 3*MIN_HEAP_SIZE/4; // allow slight memory overallocation since transitions are temporary
  unsigned segMem = sizeof(uint32_t)*length() + _dataLen + sizeof(Segment) + sizeof(Transition); // pixel buffer + data buffer + segment + transition
  if (segmentCopy && freeMem < segMem) {
    DEBUGFX_PRINTLN(F("!!! Not enough RAM to store old segment for transition !!!"));
    errorFlag = ERR_TRANSITION;
    segmentCopy = false; // try to continue without segment copy
  }

  DEBUGFX_PRINTF_P(PSTR("-- Starting transition: %ums w/%s segment copy\n"), (unsigned)dur, (segmentCopy ? "" : "o"));

  // When any of segment's parameters change in deserializeSegment() (i.e. seg.setSxxxx())
  // startTransition() is called. This means that multiple startTransition() calls are made
  // as the JSON (or HTTP) API is processed. First call will either make a copy of segment or store original values
  // for colors, palettes & brightness. Subsequent calls should only modify these values if transition
  // has already progressed beyond 0 (or 1 frame to be exact)
  // _t->_progress is updated in WS2812FX::service() using handleTransition() call and changing _t->_start has no effect
  if (isInTransition()) {
    if (segmentCopy && !_t->_oldSegment) {
      // already in transition but segment copy requested and not yet created
      _t->_oldSegment = new(std::nothrow) Segment(*this); // store/copy current segment settings
      if (_t->_oldSegment) {
        if (!_t->_oldSegment->isActive()) {               // even though segment's copy may be created it may lack pixel buffer
          stopTransition();                               // in such case it will be marked inactive so stop transition entirely
          return;
        }
        _t->_start = millis();                            // restart countdown
        _t->_dur = dur;
        _t->_prevPaletteBlends = 0;                       // reset previous palette blends
        _t->_oldSegment->opacity = _t->_bri;              // restore original opacity
        _t->_oldSegment->cct     = _t->_cct;              // restore original CCT
        _t->_oldSegment->palette = _t->_palette;          // restore original palette and colors (from start of transition)
        for (unsigned i = 0; i < NUM_COLORS; i++) _t->_oldSegment->colors[i] = _t->_colors[i];
        DEBUGFX_PRINTF_P(PSTR("-- Updated transition with segment copy: S=%p T(%p) O[%p] OP[%p]\n"), this, _t, _t->_oldSegment, _t->_oldSegment->pixels);
      } else {
        DEBUGFX_PRINTLN(F("-- Error allocating memory for segment copy."));
        errorFlag = ERR_NORAM;
      }
    }
    if (_t->_progress > 0) {
      // If we are already in transition we need to copy current intermediate color into old color
      // so that changing it will not produce abrup change. We will also do similar for brightness and CCT.
      // However, palette change progress is recorded in _palT (see beginDraw()) so we just reset blend count.
      // We also need to restart transition (for all transitions!)
      _t->_start = millis();                              // restart countdown
      _t->_dur   = dur;                                   // update duration
      _t->_prevPaletteBlends = 0;                         // reset previous palette blends
      if (_t->_oldSegment) {
        for (unsigned i = 0; i < NUM_COLORS; i++) _t->_oldSegment->colors[i].nblend(colors[i], _t->_progress);
        _t->_oldSegment->palette = _t->_palette;          // update palette and colors (from middle of transition)
        _t->_oldSegment->opacity = currentBri();          // update opacity (from middle of transition)
        _t->_oldSegment->cct     = currentCCT();          // update CCT (from middle of transition)
      } else {
        for (unsigned i = 0; i < NUM_COLORS; i++) _t->_colors[i].nblend(colors[i], _t->_progress);
        _t->_palette = palette;                           // update palette and colors (from middle of transition)
        _t->_bri   = currentBri();                        // update opacity (from middle of transition)
        _t->_cct   = currentCCT();                        // update CCT (from middle of transition)
      }
      DEBUGFX_PRINTF_P(PSTR("-- Updated transition: S=%p T(%p) O[%p]\n"), this, _t, _t->_oldSegment);
    }
    return;
  }

  // no previous transition running, start by allocating memory for segment copy
  _t = new(std::nothrow) Transition(dur);
  if (_t) {
    _t->_bri = on ? opacity : 0;
    _t->_cct = cct;
    _t->_palette = palette;
    #ifdef ESP8266
    loadPalette(_t->_palT, palette);
    #else
    CRGBPaletteD tmp;
    _t->_palT = downscalePalette(loadPalette(tmp, palette));
    #endif
    for (int i=0; i<NUM_COLORS; i++) _t->_colors[i] = colors[i];
    if (segmentCopy) _t->_oldSegment = new(std::nothrow) Segment(*this); // store/copy current segment settings
    if (_t->_oldSegment) {
      DEBUGFX_PRINTF_P(PSTR("-- Started transition: S=%p T(%p) O[%p] OP[%p]\n"), this, _t, _t->_oldSegment, _t->_oldSegment->pixels);
      if (!_t->_oldSegment->isActive()) stopTransition();
    } else {
      DEBUGFX_PRINTF_P(PSTR("-- Started transition without old segment: S=%p T(%p)\n"), this, _t);
      if (segmentCopy) errorFlag = ERR_NORAM;
    }
  } else {
    DEBUGFX_PRINTLN(F("-- Error allocating memory for transition."));
    errorFlag = ERR_NORAM;
  }
}

void Segment::stopTransition() {
  if (!isInTransition()) return;
  DEBUGFX_PRINTF_P(PSTR("-- Stopping transition: S=%p T(%p) O[%p]\n"), this, _t, _t->_oldSegment);
  delete _t;  // will also call destructor for _oldSegment and free its memory
  _t = nullptr;
}

// will return segment's CCT during a transition
// if the transition is not FADE return current CCT
uint8_t Segment::currentCCT() const {
  unsigned prog = progress();
  if (transitionStyle == TRANSITION_FADE && prog < 0xFFFFU) {
    return (cct * prog + (_t->_cct * (0xFFFFU - prog))) / 0xFFFFU;
  }
  return cct;
}

// will return segment's opacity during a transition
// if the transition is not FADE return current opacity
uint8_t Segment::currentBri() const {
  unsigned prog = progress();
  unsigned curBri = on ? opacity : 0;
  if (transitionStyle == TRANSITION_FADE && prog < 0xFFFFU) {
    curBri = (prog * curBri + _t->_bri * (0xFFFFU - prog)) / 0xFFFFU;
  }
  return curBri;
}

bool Segment::needsUpdate(unsigned long time) const {
  if (time > next_time) return true;
  if (isInTransition() && _t->_oldSegment && time > _t->_oldSegment->next_time) return true;
  return false;
}

// pre-calculate drawing parameters for faster access (based on the idea from @softhack007 from MM fork)
// and blends colors and palettes if necessary
// prog is the progress of the transition (0-65535) and is passed to the function as it may be called in the context of old segment
// which does not have transition structure
void Segment::beginDraw(uint16_t prog) {
  setDrawDimensions();
  // load colors into _currentColors
  for (unsigned i = 0; i < NUM_COLORS; i++) _currentColors[i] = colors[i];
  // load palette into _currentPalette
  loadPalette(Segment::_currentPalette, palette);
  if (isInTransition() && prog < 0xFFFFU && transitionStyle == TRANSITION_FADE) {
    // blend colors
    for (unsigned i = 0; i < NUM_COLORS; i++) _currentColors[i] = _t->_colors[i].blend(colors[i], prog);
    // blend palettes
    // there are about 255 blend passes of 48 "blends" to completely blend two palettes (in _dur time)
    // minimum blend time is 100ms maximum is 65535ms
    unsigned noOfBlends = ((255U * prog) / 0xFFFFU) - _t->_prevPaletteBlends;
    #ifdef ESP8266
    for (unsigned i = 0; i < noOfBlends; i++, _t->_prevPaletteBlends++) nblendPaletteTowardPalette(_t->_palT, Segment::_currentPalette, 48);
    Segment::_currentPalette = _t->_palT; // copy transitioning/temporary palette
    #else
    // convert palette since there is no blending function for CRGBPalette256
    CRGBPalette16 tmp{downscalePalette(Segment::_currentPalette)};
    for (unsigned i = 0; i < noOfBlends; i++, _t->_prevPaletteBlends++) nblendPaletteTowardPalette(_t->_palT, tmp, 48);
    upscalePalette(_t->_palT, Segment::_currentPalette); // copy transitioning/temporary palette
    #endif
  }
}

// relies on WS2812FX::service() to call it for each frame
void Segment::handleRandomPalette() {
  unsigned long now = millis();
  uint16_t now_s = now / 1000; // we only need seconds (and @dedehai hated shift >> 10)
  now = (now_s)*1000 + (now % 1000); // ignore days (now is limited to 18 hours as now_s can only store 65535s ~ 18h 12min)
  if (now_s < Segment::_lastPaletteChange) Segment::_lastPaletteChange = 0; // handle overflow (will cause 2*randomPaletteChangeTime glitch at most)
  // is it time to generate a new palette?
  if (now_s > Segment::_lastPaletteChange + randomPaletteChangeTime) {
    Segment::_newRandomPalette  = useHarmonicRandomPalette ? generateHarmonicRandomPalette(Segment::_randomPalette) : generateRandomPalette();
    Segment::_lastPaletteChange = now_s;
    Segment::_nextPaletteBlend  = now; // starts blending immediately
  }
  // there are about 255 blend passes of 48 "blends" to completely blend two palettes (in strip.getTransition() time)
  // if randomPaletteChangeTime is shorter than strip.getTransition() palette will never fully blend
  unsigned frameTime = strip.getFrameTime();  // in ms [8-1000]
  unsigned transitionTime = strip.getTransition(); // in ms [100-65535]
  if (transitionTime == 0) transitionTime = randomPaletteChangeTime * 100; // 10% of change time if no transition set
  if ((uint16_t)now < Segment::_nextPaletteBlend || now > ((Segment::_lastPaletteChange*1000) + transitionTime + 2*frameTime)) return; // not yet time or past transition time, no need to blend
  unsigned transitionFrames = frameTime > transitionTime ? 1 : transitionTime / frameTime; // i.e. 700ms/23ms = 30 or 20000ms/8ms = 2500 or 100ms/1000ms = 0 -> 1
  unsigned noOfBlends = transitionFrames > 255 ? 1 : (255 + (transitionFrames>>1)) / transitionFrames;  // we do some rounding here
  for (unsigned i = 0; i < noOfBlends; i++) nblendPaletteTowardPalette(Segment::_randomPalette, Segment::_newRandomPalette, 48);
  Segment::_nextPaletteBlend = now + ((transitionFrames >> 8) * frameTime); // postpone next blend if necessary
}

// sets Segment geometry (length or width/height and grouping, spacing and offset as well as 2D mapping)
// strip must be suspended (strip.suspend()) before calling this function
// this function may call fill() to clear pixels if spacing or mapping changed (which requires setting _vWidth, _vHeight, _vLength or beginDraw())
void Segment::setGeometry(uint16_t i1, uint16_t i2, uint8_t grp, uint8_t spc, uint16_t ofs, uint16_t i1Y, uint16_t i2Y, uint8_t m12) {
  // constrain start/stop indexes, grouping, spacing and mapping
  const unsigned matrixSize = Segment::maxWidth*Segment::maxHeight; // in pixel count; equal to strip.getLengthTotal() for 1D set-up
  // i1 must be less than matrix width - 1 (1D/2D) or larger than matrix pixel count but smaller than total pixel count(2D)
  if (i1 >= matrixSize) {
    i1 = MIN(i1, strip.getLengthTotal() - 1); // limit trailing strip
    i1Y = 0;                                  // this is 1D segment; force it
    i2Y = 1;                                  // this is 1D segment; force it
  } else if (i1 >= Segment::maxWidth) {
    i1 = Segment::maxWidth - 1;               // set to last column
    //i1 = start;                               // revert/ignore change (<0.15.3 behaviour)
  }
  // i2 must be smaller than total pixel count or smaller than martix width
  if (i2 > matrixSize && i1 >= matrixSize) {
    i2 = MIN(i2, strip.getLengthTotal());     // limit trailing strip
  } else if (i2 > Segment::maxWidth) {
    i2 = Segment::maxWidth;                   // limit to matrix width
  }
  #ifndef WLED_DISABLE_2D
  // for 2D constrain startY/stopY
  if (Segment::maxHeight > 1) { // 2D
    if (i1Y >= Segment::maxHeight) {
      i1Y = Segment::maxHeight - 1;
      //i1Y = startY;                           // revert/ignore change (<0.15.3 behaviour)
    }
    i2Y = constrain(i2Y, 1, Segment::maxHeight);
  } else
  #endif
  {
    i1Y = 0;
    i2Y = 1;
    int width = i2 - i1;
    if (ofs < UINT16_MAX && width <= (int)ofs) {
      ofs = width - 1;  // same behaviour as in deserializeSegment()
    }
  }
  // fix invalid grouping (and reset spacing)
  if (grp == 0) {
    grp = 1;
    spc = 0;
  }
  m12 = constrain(m12, 0, M12_maxMapping);

  // return if neither bounds, grouping or mapping have changed
  // changing grouping and/or spacing and/or mapping changes virtual segment length (painting dimensions)
  const bool boundsUnchanged = (start == i1 && stop == i2) &&
  #ifndef WLED_DISABLE_2D
    (startY == i1Y && stopY == i2Y) && // 2D
  #endif
    (grouping == grp && spacing == spc && m12 == map1D2D && ofs == offset);

  if (boundsUnchanged) return;

  DEBUGFX_PRINTF_P(PSTR("Geometry: (%d,%d -> %d,%d) [%d,%d] ofs:%d m:%d\n"), (int)i1, (int)i2, (int)i1Y, (int)i2Y, (int)grp, (int)spc, (int)ofs, (int)m12);

  markForReset();
  stopTransition(); // we can't use transition if segment dimensions changed (see WS2812FX::blendSegment())
  stateChanged = true;      // send UDP/WS broadcast

  // safety check
  if (i2 <= i1 || i2Y <= i1Y) { // disable segment if stop is smaller or equal to start
    deallocateData();
    d_free(pixels);
    pixels = nullptr;
    stop = 0;
    // reset grouping, spacing and offset on deactivation
    grouping = 1;
    spacing = 0;
    offset = 0;
    return;
  }

  if (spc > 0 || m12 != map1D2D) clear(); // clear entire segment if spacing or mapping changed

  unsigned oldLength = length();
  // apply change
  map1D2D = m12;
  grouping = grp;
  spacing = spc;
  start = i1;
  stop = i2;
  startY = i1Y;
  stopY = i2Y;
  if (ofs < UINT16_MAX) offset = ofs;

  // allocate FX render buffer only if increased in size (prevent fragmentation)
  if (length() > oldLength) {
    // allocate render buffer (always entire segment), prefer IRAM/PSRAM. Note: impact on FPS with PSRAM buffer is low (<2% with QSPI PSRAM) on S2/S3
    reallocatePixelBuffer();
    if (!pixels) {
      DEBUGFX_PRINTLN(F("!!! Not enough RAM for pixel buffer !!!"));
      //deallocateData();
      errorFlag = ERR_NORAM_PX;
      //stop = 0;
      // no reset
      return;
    }
  }
}


// c is considered opaque if segment has no white channel (0xFF000000 is added)
Segment &Segment::setColor(uint8_t slot, uint32_t c) {
  c |= hasWhite() ? 0 : 0xFF000000; // force opaque color if RGB only
  return setColor(slot, CRGBA(R(c), G(c), B(c), W(c)));
}

Segment &Segment::setColor(uint8_t slot, CRGBA c) {
  if (slot >= NUM_COLORS || c == colors[slot]) return *this;
  if (!hasRGB() && !hasWhite()) {
    if (slot == 0 && c == BLACK) return *this; // on/off segment cannot have primary color black
    if (slot == 1 && c != BLACK) return *this; // on/off segment cannot have secondary color non black
  }
  DEBUGFX_PRINTF_P(PSTR("- Starting color transition: %d [0x%06X]\n"), slot, c.color32);
  startTransition(strip.getTransition(), transitionStyle != TRANSITION_FADE); // start transition prior to change
  colors[slot] = c;
  stateChanged = true; // send UDP/WS broadcast
  return *this;
}

Segment &Segment::setCCT(uint16_t k) {
  if (k > 255) { //kelvin value, convert to 0-255
    if (k < 1900)  k = 1900;
    if (k > 10091) k = 10091;
    k = (k - 1900) >> 5;
  }
  if (cct != k) {
    DEBUGFX_PRINTF_P(PSTR("- Starting CCT transition: %d\n"), k);
    startTransition(strip.getTransition(), false); // start transition prior to change (no need to copy segment)
    cct = k;
    stateChanged = true; // send UDP/WS broadcast
  }
  return *this;
}

Segment &Segment::setOpacity(uint8_t o) {
  if (opacity != o) {
    DEBUGFX_PRINTF_P(PSTR("- Starting opacity transition: %d\n"), o);
    startTransition(strip.getTransition(), transitionStyle != TRANSITION_FADE); // start transition prior to change
    opacity = o;
    stateChanged = true; // send UDP/WS broadcast
  }
  return *this;
}

Segment &Segment::setOption(uint8_t n, bool val) {
  bool prev = (options >> n) & 0x01;
  if (val == prev) return *this;
  if (n == SEG_OPTION_ON) {
    DEBUGFX_PRINTF_P(PSTR("- Starting on/off transition: %d\n"), n);
    startTransition(strip.getTransition(), transitionStyle != TRANSITION_FADE); // start transition prior to change
  }
  if (val) options |=   0x01 << n;
  else     options &= ~(0x01 << n);
  stateChanged = true; // send UDP/WS broadcast
  return *this;
}

Segment &Segment::setMode(uint8_t fx, bool loadDefaults) {
  // skip reserved
  while (fx < strip.getModeCount() && strncmp_P("RSVD", strip.getModeData(fx), 4) == 0) fx++;
  if (fx >= strip.getModeCount()) fx = 0; // set solid mode
  // if we have a valid mode & is not reserved
  if (fx != mode) {
    DEBUGFX_PRINTF_P(PSTR("- Starting effect transition: %d\n"), fx);
    startTransition(strip.getTransition(), true); // set effect transitions (must create segment copy)
    mode = fx;
    int sOpt;
    // load default values from effect string
    if (loadDefaults) {
      DEBUGFX_PRINTF_P(PSTR("-- Loading effect defaults\n"), fx);
      sOpt = extractModeDefaults(fx, "sx");  speed     = (sOpt >= 0) ? sOpt : DEFAULT_SPEED;
      sOpt = extractModeDefaults(fx, "ix");  intensity = (sOpt >= 0) ? sOpt : DEFAULT_INTENSITY;
      sOpt = extractModeDefaults(fx, "c1");  custom1   = (sOpt >= 0) ? sOpt : DEFAULT_C1;
      sOpt = extractModeDefaults(fx, "c2");  custom2   = (sOpt >= 0) ? sOpt : DEFAULT_C2;
      sOpt = extractModeDefaults(fx, "c3");  custom3   = (sOpt >= 0) ? constrain(sOpt, 0, 31) : DEFAULT_C3;
      sOpt = extractModeDefaults(fx, "o1");  check1    = (sOpt >= 0) ? (bool)sOpt : false;
      sOpt = extractModeDefaults(fx, "o2");  check2    = (sOpt >= 0) ? (bool)sOpt : false;
      sOpt = extractModeDefaults(fx, "o3");  check3    = (sOpt >= 0) ? (bool)sOpt : false;
      sOpt = extractModeDefaults(fx, "m12"); if (sOpt >= 0) map1D2D   = constrain(sOpt, 0, M12_maxMapping); else map1D2D = M12_Pixels;  // reset mapping if not defined (2D FX may not work)
      sOpt = extractModeDefaults(fx, "rev"); if (sOpt >= 0) reverse   = (bool)sOpt;
      sOpt = extractModeDefaults(fx, "mi");  if (sOpt >= 0) mirror    = (bool)sOpt; // NOTE: setting this option is a risky business
      sOpt = extractModeDefaults(fx, "rY");  if (sOpt >= 0) reverse_y = (bool)sOpt;
      sOpt = extractModeDefaults(fx, "mY");  if (sOpt >= 0) mirror_y  = (bool)sOpt; // NOTE: setting this option is a risky business
      sOpt = extractModeDefaults(fx, "rS");  if (sOpt >= 0) rotateSpeed = constrain(sOpt, 0, 15); // 8 = no rotation
      sOpt = extractModeDefaults(fx, "zA");  if (sOpt >= 0) zoomAmount  = constrain(sOpt, 0, 15); // 8 = no zoom
      sOpt = extractModeDefaults(fx, "zW");  if (sOpt >= 0) zoomWrap    = (bool)sOpt;
      sOpt = extractModeDefaults(fx, "zM");  if (sOpt >= 0) zoomMirror  = (bool)sOpt;
    }
    sOpt = extractModeDefaults(fx, "pal"); // always extract 'pal' to set _default_palette
    if (sOpt >= 0 && loadDefaults) setPalette(sOpt);
    if (sOpt <= 0) sOpt = 6; // partycolors if zero or not set
    _default_palette = sOpt; // _deault_palette is loaded into pal0 in loadPalette() (if selected)
    markForReset();
    stateChanged = true; // send UDP/WS broadcast
  }
  return *this;
}

Segment &Segment::setPalette(uint8_t pal) {
  if (pal <= 255-customPalettes.size() && pal > FIXED_PALETTE_COUNT) pal = 0; // not built in palette or custom palette
  if (pal != palette) {
    DEBUGFX_PRINTF_P(PSTR("- Starting palette transition: %d\n"), pal);
    startTransition(strip.getTransition(), transitionStyle != TRANSITION_FADE || pal == 0 || palette == 0); // start transition prior to change
    palette = pal;
    stateChanged = true; // send UDP/WS broadcast
  }
  return *this;
}

Segment &Segment::setName(const char *newName) {
  if (newName) {
    char *oldName = name;
    const size_t newLen = min(strlen(newName), (size_t)WLED_MAX_SEGNAME_LEN);
    if (newLen) {
      if (name && strlen(name) == newLen && strcmp(name, newName) == 0) return *this; // if name doesn't change skip everything
      if (mode == FX_MODE_2DSCROLLTEXT) {
        // if the name changes in scrolling text mode, we need to copy segment for blending
        // this also ensures that mode_scrollingtext() doesn't use freed buffer
        DEBUGFX_PRINTLN(F("- Starting name transition\n"));
        startTransition(strip.getTransition(), true);
      }
      char *newBuf = static_cast<char*>(d_malloc(newLen+1));
      if (newBuf) {
        strlcpy(newBuf, newName, newLen+1);
        name = newBuf;
        d_free(oldName);
      } else {
        // if allocation failed copy as much as possible into existing buffer
        DEBUGFX_PRINTLN(F("- New name allocation failed, using old buffer\n"));
        if (name) strlcpy(name, newName, strlen(name)+1);
      }
      return *this;
    }
/*
    if (mode == FX_MODE_2DSCROLLTEXT) {
      DEBUGFX_PRINTLN(F("- Starting name transition\n"));
      startTransition(strip.getTransition(), true); // if the name changes in scrolling text mode, we need to copy the segment for blending
    }
    if (name && newLen > strlen(name)) {
      char *newBuf = static_cast<char*>(d_malloc(newLen+1));
      if (newBuf) {
        strlcpy(newBuf, newName, newLen+1);
        name = newBuf;
        d_free(oldName);
      } else {
        // if allocation failed copy as much as possible into existing buffer
        strlcpy(name, newName, strlen(name)+1);
      }
    } else {
      // do not reallocate buffer if new name fits into old one (sacrifice a few bytes)
      if (!name) name = static_cast<char*>(d_malloc(newLen+1));
      if (name) strlcpy(name, newName, newLen+1);
    }
    return *this;
*/
  }
  return clearName();
}

// 2D matrix
unsigned Segment::virtualWidth() const {
  unsigned groupLen = groupLength();
  unsigned vWidth = ((transpose ? height() : width()) + groupLen - 1) / groupLen;
  if (mirror) vWidth = (vWidth + 1) /2;  // divide by 2 if mirror, leave at least a single LED
  return vWidth;
}

unsigned Segment::virtualHeight() const {
  unsigned groupLen = groupLength();
  unsigned vHeight = ((transpose ? width() : height()) + groupLen - 1) / groupLen;
  if (mirror_y) vHeight = (vHeight + 1) /2;  // divide by 2 if mirror, leave at least a single LED
  return vHeight;
}

// Constants for mapping mode "Pinwheel"
#ifndef WLED_DISABLE_2D
constexpr int Fixed_Scale = 16384; // fixpoint scaling factor (14bit for fraction)

// Pinwheel helper function: matrix dimensions to number of rays
static inline unsigned getPinwheelLength(unsigned vW, unsigned vH) {
  // Returns multiple of 8, prevents over drawing
  return (max(vW, vH) + 15) & ~7;
}

static void setPinwheelParameters(unsigned i, unsigned vW, unsigned vH, int& startx, int& starty, int* cosVal, int* sinVal, bool getPixel = false) {
  unsigned steps = getPinwheelLength(vW, vH);
  unsigned baseAngle = ((0xFFFF + steps / 2) / steps);  // 360° / steps, in 16 bit scale round to nearest integer
  unsigned rotate = 0;
  if (getPixel) rotate = baseAngle / 2; // rotate by half a ray width when reading pixel color
  for (unsigned k = 0; k < 2; k++) {    // angular steps for two consecutive rays
    unsigned angle = (i + k) * baseAngle + rotate;
    cosVal[k] = (cos16_t(angle) * Fixed_Scale) >> 15; // step per pixel in fixed point, cos16 output is -0x7FFF to +0x7FFF
    sinVal[k] = (sin16_t(angle) * Fixed_Scale) >> 15; // using explicit bit shifts as dividing negative numbers is not equivalent (rounding error is acceptable)
  }
  startx = (vW * Fixed_Scale) / 2; // + cosVal[0] / 4; // starting position = center + 1/4 pixel (in fixed point)
  starty = (vH * Fixed_Scale) / 2; // + sinVal[0] / 4;
}
#endif

// 1D strip
uint16_t Segment::virtualLength() const {
#ifndef WLED_DISABLE_2D
  if (is2D()) {
    unsigned vW = virtualWidth();
    unsigned vH = virtualHeight();
    unsigned vLen;
    switch (map1D2D) {
      case M12_pBar:
        vLen = vH;
        break;
      case M12_pCorner:
        vLen = max(vW,vH); // get the longest dimension
        break;
      case M12_pArc:
        // we need to multiply hypotenuse by 4 within sqrt and divide by 2 afterwards to improve resolution
        vLen = (sqrt16((vH*vH + vW*vW) << 2) + 1) >> 1; // use hypotenuse (rounded up)
        break;
      case M12_sPinwheel:
        vLen = getPinwheelLength(vW, vH);
        break;
      default:
        vLen = vW * vH; // use all pixels from segment
        break;
    }
    return vLen;
  }
#endif
  unsigned groupLen = groupLength(); // is always >= 1
  unsigned vLength = (length() + groupLen - 1) / groupLen;
  if (mirror) vLength = (vLength + 1) /2;  // divide by 2 if mirror, leave at least a single LED
  return vLength;
}

#ifndef WLED_DISABLE_2D
// maximum length of a mapped 1D segment, used in PS for buffer allocation
uint16_t Segment::maxMappingLength() const {
  uint32_t vW = virtualWidth();
  uint32_t vH = virtualHeight();
  return max(sqrt32_bw(vH*vH + vW*vW), (uint32_t)getPinwheelLength(vW, vH)); // use diagonal
}
#endif

// set clipping range
void Segment::setClippingRect(unsigned startX, unsigned stopX, unsigned startY, unsigned stopY) {
  _clipStart  = startX;
  _clipStop   = stopX;
  _clipStartY = startY;
  _clipStopY  = stopY;
}

// pixel is clipped if it falls outside clipping range
// if clipping start > stop the clipping range is inverted
bool Segment::isPixelClipped(unsigned i) const {
  if (transitionStyle != TRANSITION_FADE && isInTransition() && _clipStart != _clipStop) {
    const bool invert = _clipStart > _clipStop;  // ineverted start & stop
    unsigned   start  = invert ? _clipStop : _clipStart;
    unsigned   stop   = invert ? _clipStart : _clipStop;
    if (transitionStyle == TRANSITION_FAIRY_DUST) {
      unsigned len = stop - start;
      if (len < 2) return false;
      unsigned shuffled = hashInt(i) % len;
      unsigned pos = (shuffled * 0xFFFFU) / len;
      return progress() <= pos;
    }
    const bool iInside = (i >= start && i < stop);
    return !iInside ^ invert; // thanks @willmmiles (https://github.com/wled/WLED/pull/3877#discussion_r1554633876)
  }
  return false;
}

void Segment::setStripPixelColor(unsigned i, const CRGBA &c) const {
  // TODO: for now ignore W, CCT and opacity
  const uint32_t col = hasWhite() ? c.color32 : (uint32_t)c.scale8(c.a);  // explicit uint32_t conversion strips alpha/white channel
  unsigned indx = reverse ? virtualLength() - i - 1 : i;  // might use vLength()
  strip.setPixelColor(start + indx, col);
  if (mirror) {
    indx = length() - indx - 1;
    strip.setPixelColor(start + indx, col);
  }
}

void Segment::setPixelColor(unsigned i, CRGBA col) const {
  if (!isActive()) return; // not active or invalid index
  #ifndef WLED_DISABLE_2D
  unsigned vStrip = i>>16;        // hack to allow running on virtual strips (2D segment columns/rows)
  #endif
  const unsigned vL = vLength();
  // if the 1D effect is using virtual strips "i" will have virtual strip id stored in upper 16 bits
  // in such case "i" will be > virtualLength()
  i &= 0xFFFF;          // truncate vStrip index
  if (i >= vL) return;  // if pixel would still fall out of segment just exit

#ifndef WLED_DISABLE_2D
  const unsigned vW = vWidth();   // segment width in logical pixels (can be 0 if segment is inactive)
  const unsigned vH = vHeight();  // segment height in logical pixels (is always >= 1)
  void (Segment::*setPixelXY)(unsigned, unsigned, const CRGBA&) const = pixels ? &Segment::setPixelColorXYRaw : &Segment::setStripPixelColorXY;
  if (is2D()) {
    switch (map1D2D) {
      case M12_Pixels:
        // use all available pixels as a long strip (respect transpose)
        (this->*setPixelXY)(i % vW, i / vW, col);
        break;
      case M12_pBar:
        // expand 1D effect vertically or have it play on virtual strips
        if (vStrip > 0)                        (this->*setPixelXY)(vStrip - 1, vH - i - 1, col);
        else for (unsigned x = 0; x < vW; x++) (this->*setPixelXY)(x, vH - i - 1, col);
        break;
      case M12_pArc: {
        // expand 1D effect in a circular manner
        // adapted code by @brandon502 wled#4994
        if (i == 0)    { (this->*setPixelXY)(0, 0, col);       break; }  // with only 1 pixel to draw, return early
        if (i == vL-1) { (this->*setPixelXY)(vW-1, vH-1, col); break; }  // extreme (last) pixel is always in corner
        if (i == 2)    { (this->*setPixelXY)(1, 1, col);              }  // cover anomally (missing pixel with square detection)
        // Tony Barrera's circle algorithm
        // https://softwareengineering.stackexchange.com/questions/287478/drawing-concentric-circles-without-gaps/357445#357445
        unsigned x = 0, y = i;  // i is the radius
        int d = -(i >> 1); // initial decision parameter
        while (x <= y) {
          if (i != x || i != y) { // prevent early square
            // as segment may not be square limit pixel drawing (faster than letting setPixelColorXY() decide)
            if (x < vW && y < vH) (this->*setPixelXY)(x, y, col);
            if (y < vW && x < vH) (this->*setPixelXY)(y, x, col);
          }
          if (d <= 0) d += ++x;
          else        d -= --y;
        }
        break;
      }
      case M12_pCorner: {
        // corner expansion can work on non-square segments, but virtualLength() returns
        // maximum dimension (either virtualWidth() or virtualHeight()) so we needt to limit
        // drawing in that particular dimension
        unsigned w = min(i, vW - 1);
        unsigned h = min(i, vH - 1);
        if (i < vH) for (unsigned x = 0; x <= w; x++) (this->*setPixelXY)(x, i, col);
        if (i < vW) for (unsigned y = 0; y <= h; y++) (this->*setPixelXY)(i, y, col);
        break;
      }
      case M12_sPinwheel: {
        // Uses Bresenham's algorithm to place coordinates of two lines in arrays then draws between them
        int startX, startY, cosVal[2], sinVal[2]; // in fixed point scale
        setPinwheelParameters(i, vW, vH, startX, startY, cosVal, sinVal);

        unsigned maxLineLength = max(vW, vH) + 2; // pixels drawn is always smaller than dx or dy, +1 pair for rounding errors
        uint16_t lineCoords[2][maxLineLength];    // uint16_t to save ram
        int lineLength[2] = {0};

        static int prevRays[2] = {INT_MAX, INT_MAX}; // previous two ray numbers
        int closestEdgeIdx = INT_MAX; // index of the closest edge pixel

        for (int lineNr = 0; lineNr < 2; lineNr++) {
          int x0 = startX; // x, y coordinates in fixed scale
          int y0 = startY;
          int x1 = (startX + (cosVal[lineNr] << 9)); // outside of grid
          int y1 = (startY + (sinVal[lineNr] << 9)); // outside of grid
          const int dx =  abs(x1-x0), sx = x0<x1 ? 1 : -1; // x distance & step
          const int dy = -abs(y1-y0), sy = y0<y1 ? 1 : -1; // y distance & step
          uint16_t* coordinates = lineCoords[lineNr]; // 1D access is faster
          int* length = &lineLength[lineNr];          // faster access
          x0 /= Fixed_Scale; // convert to pixel coordinates
          y0 /= Fixed_Scale;

          // Bresenham's algorithm
          int idx = 0;
          int err = dx + dy;
          while (true) {
            if ((unsigned)x0 >= vW || (unsigned)y0 >= vH) {
              closestEdgeIdx = min(closestEdgeIdx, idx-2);
              break; // stop if outside of grid (exploit unsigned int overflow)
            }
            coordinates[idx++] = x0;
            coordinates[idx++] = y0;
            (*length)++;
            // note: since endpoint is out of grid, no need to check if endpoint is reached
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
          }
        }

        // fill up the shorter line with missing coordinates, so block filling works correctly and efficiently
        int diff = lineLength[0] - lineLength[1];
        int longLineIdx = (diff > 0) ? 0 : 1;
        int shortLineIdx = longLineIdx ? 0 : 1;
        if (diff != 0) {
          int idx = (lineLength[shortLineIdx] - 1) * 2; // last valid coordinate index
          int lastX = lineCoords[shortLineIdx][idx++];
          int lastY = lineCoords[shortLineIdx][idx++];
          bool keepX = lastX == 0 || lastX == (int)vW - 1;
          for (int d = 0; d < abs(diff); d++) {
            lineCoords[shortLineIdx][idx] = keepX ? lastX : lineCoords[longLineIdx][idx];
            idx++;
            lineCoords[shortLineIdx][idx] = keepX ? lineCoords[longLineIdx][idx] : lastY;
            idx++;
          }
        }

        // draw and block-fill the line coordinates. Note: block filling only efficient if angle between lines is small
        closestEdgeIdx += 2;
        int max_i = getPinwheelLength(vW, vH) - 1;
        bool drawFirst = !(prevRays[0] == (int)i - 1 || ((int)i == 0 && prevRays[0] == max_i)); // draw first line if previous ray was not adjacent including wrap
        bool drawLast  = !(prevRays[0] == (int)i + 1 || ((int)i == max_i && prevRays[0] == 0)); // same as above for last line
        for (int idx = 0; idx < lineLength[longLineIdx] * 2;) { //!! should be long line idx!
          int x1 = lineCoords[0][idx];
          int x2 = lineCoords[1][idx++];
          int y1 = lineCoords[0][idx];
          int y2 = lineCoords[1][idx++];
          int minX, maxX, minY, maxY;
          (x1 < x2) ? (minX = x1, maxX = x2) : (minX = x2, maxX = x1);
          (y1 < y2) ? (minY = y1, maxY = y2) : (minY = y2, maxY = y1);

          // fill the block between the two x,y points
          bool alwaysDraw = (drawFirst && drawLast) || // No adjacent rays, draw all pixels
                            (idx > closestEdgeIdx)  || // Edge pixels on uneven lines are always drawn
                            (i == 0 && idx == 2)    || // Center pixel special case
                            ((int)i == prevRays[1]);   // Effect drawing twice in 1 frame
          for (int x = minX; x <= maxX; x++) {
            for (int y = minY; y <= maxY; y++) {
              bool onLine1 = x == x1 && y == y1;
              bool onLine2 = x == x2 && y == y2;
              if ((alwaysDraw) ||
                  (!onLine1 && (!onLine2 || drawLast))  || // Middle pixels and line2 if drawLast
                  (!onLine2 && (!onLine1 || drawFirst))    // Middle pixels and line1 if drawFirst
                ) {
                if (x < (int)vW && y < (int)vH) (this->*setPixelXY)(x, y, col);
              }
            }
          }
        }
        prevRays[1] = prevRays[0];
        prevRays[0] = i;
        break;
      }
    }
    return;
  } else if (Segment::maxHeight != 1 && (width() == 1 || height() == 1)) {
    if (start < Segment::maxWidth*Segment::maxHeight) {
      // we have a vertical or horizontal 1D segment (WARNING: virtual...() may be transposed)
      unsigned x = 0, y = 0;
      if (vH > 1) y = i;
      if (vW > 1) x = i;
      if (x < vW && y < vH) (this->*setPixelXY)(x, y, col);
      return;
    }
  }
#endif
  if (pixels) setPixelColorRaw(i, col);
  else setStripPixelColor(i, col);
}

CRGBA Segment::getPixelColor(unsigned i) const {
#ifndef WLED_DISABLE_2D
  unsigned vStrip = i>>16; // virtual strips are only relevant in Bar expansion mode
#endif
  i &= 0xFFFF;
  if (i >= vLength() || !isActive()) return 0; // not active or invalid index

#ifndef WLED_DISABLE_2D
  if (is2D()) {
    const unsigned vW = vWidth();   // segment width in logical pixels (can be 0 if segment is inactive)
    const unsigned vH = vHeight();  // segment height in logical pixels (is always >= 1)
    int x = 0, y = 0;
    switch (map1D2D) {
      case M12_Pixels:
        x = i % vW;
        y = i / vW;
        break;
      case M12_pBar:
        if (vStrip > 0) { x = vStrip - 1; y = vH - i - 1; }
        else            { y = vH - i - 1; };
        break;
      case M12_pArc:
        if (i >= vW && i >= vH) {
          // using diagonal/hypotenuse pixel has a drawback as not every arc paints diagonal pixels
          // so we need to reverse-plot the circle to find a pixel that was painted
          // using Barerra's circle algorithm (see above, i is outside of segment dimensions)
          unsigned cx = 0, cy = i;  // i is the radius (i.e. > vW or vH)
          int d = -(i >> 1);        // initial decision parameter
          int validCount = 0;       // count of valid pixels found
          while (cx <= cy && validCount < 2) { // when we find 2 valid pixels we are done otherwise continue until circle is complete
            if      (cy < vH && cx < vW) { x = cx; y = cy; validCount++; }
            else if (cy < vW && cx < vH) { x = cy; y = cx; validCount++; }
            if (d <= 0) d += ++cx;
            else        d -= --cy;
          }
          break;
        }
        // otherwise fallthrough
      case M12_pCorner:
        // use longest dimension
        if (vW > vH) x = i;
        else         y = i;
        break;
      case M12_sPinwheel: {
        // not 100% accurate, returns pixel at outer edge
        int cosVal[2], sinVal[2];
        setPinwheelParameters(i, vW, vH, x, y, cosVal, sinVal, true);
        int maxX = (vW-1) * Fixed_Scale;
        int maxY = (vH-1) * Fixed_Scale;
        // trace ray from center until we hit any edge - to avoid rounding problems, we use fixed point coordinates
        while ((x < maxX) && (y < maxY) && (x > Fixed_Scale) && (y > Fixed_Scale)) {
          x += cosVal[0]; // advance to next position
          y += sinVal[0];
        }
        x /= Fixed_Scale;
        y /= Fixed_Scale;
        break;
      }
    }
    if (x >= (int)vW || y >= (int)vH) return CRGBA(0, 0, 0, hasWhite() ? 0 : 255); // out of bounds
    i = XY(x, y);
  }
#endif
  return pixels ? getPixelColorRaw(i) : strip.getPixelColor(start + i);
}

void Segment::refreshLightCapabilities() const {
  unsigned capabilities = 0;

  if (!isActive()) {
    _capabilities = 0;
    return;
  }

  // we must traverse each pixel in segment to determine its capabilities (as pixel may be mapped)
  for (unsigned y = startY; y < stopY; y++) for (unsigned x = start; x < stop; x++) {
    unsigned index = x + Segment::maxWidth * y;
    index = strip.getMappedPixelIndex(index); // convert logical address to physical
    if (index == 0xFFFF) continue;  // invalid/missing  pixel
    for (unsigned b = 0; b < BusManager::getNumBusses(); b++) {
      const Bus *bus = BusManager::getBus(b);
      if (!bus || !bus->isOk()) break;
      if (bus->containsPixel(index)) {
        if (bus->hasRGB() || (strip.cctFromRgb && bus->hasCCT())) capabilities |= SEG_CAPABILITY_RGB;
        if (!strip.cctFromRgb && bus->hasCCT())                   capabilities |= SEG_CAPABILITY_CCT;
        if (strip.correctWB && (bus->hasRGB() || bus->hasCCT()))  capabilities |= SEG_CAPABILITY_CCT; //white balance correction (CCT slider)
        if (bus->hasWhite()) {
          unsigned aWM = Bus::getGlobalAWMode() == AW_GLOBAL_DISABLED ? bus->getAutoWhiteMode() : Bus::getGlobalAWMode();
          bool whiteSlider = (aWM == RGBW_MODE_DUAL || aWM == RGBW_MODE_MANUAL_ONLY); // white slider allowed
          // if auto white calculation from RGB is active (Accurate/Brighter), force RGB controls even if there are no RGB busses
          if (!whiteSlider) capabilities |= SEG_CAPABILITY_RGB;
          // if auto white calculation from RGB is disabled/optional (None/Dual), allow white channel adjustments
          if ( whiteSlider) capabilities |= SEG_CAPABILITY_W;
        }
        if (bus->is16bit()) capabilities |= SEG_CAPABILITY_16BIT;
        break;
      }
    }
  }
  _capabilities = capabilities;
}

/*
 * Fills segment with color
 */
void Segment::fill(CRGBA c) const {
  if (!isActive()) return; // not active
  void (Segment::*setPixel)(unsigned, const CRGBA&) const = pixels ? &Segment::setPixelColorRaw : &Segment::setStripPixelColor;
  for (unsigned i = 0; i < length(); i++) (this->*setPixel)(i,c); // always fill all pixels (blending will take care of grouping, spacing and clipping)
}

// formula that converts linear rate into parabolic/non-linear, keeping 0 and 255
inline static constexpr uint8_t getMappedRate(uint8_t rate) { return ((int)rate*rate*240 + 255*(255 - rate)) / 61200; }

// fade out function, higher rate = quicker fade (applies to all pixels in segment, does not respect virtual strips)
// fading is highly dependant on frame rate (higher frame rates, faster fading)
// each frame will fade at max 9% or as little as 0.8%
void Segment::fade_out(uint8_t rate) const {
  if (!isActive()) return; // not active
  const uint8_t mappedRate = 256 / (((256-rate) >> 1) + 1) - 1; // range [0, 255] extremely non-linear

  // support bufferless segment
  void  (Segment::*setPixel)(unsigned, const CRGBA&) const = pixels ? &Segment::setPixelColorRaw : &Segment::setStripPixelColor;
  CRGBA (Segment::*getPixel)(unsigned) const               = pixels ? &Segment::getPixelColorRaw : &Segment::getPixelColor;

  for (unsigned j = 0; j < length(); j++) {
    CRGBA color = (this->*getPixel)(j);
    if (color == colors[1]) continue;   // already at target color
    //color.nblend(colors[1], mappedRate);
    for (int i = 0; i < 4; i ++) {
      uint8_t c2 = colors[1].raw[i];    // get background channel
      uint8_t c1 = color[i];            // get foreground channel
      // we can't use bitshift since we are using int
      int delta = (c2 - c1) * mappedRate / 256;
      // if fade isn't complete, make sure delta is at least 1 (fixes rounding issues)
      if (delta == 0) delta += (c2 == c1) ? 0 : (c2 > c1) ? 1 : -1;
      // stuff new value back into color
      color[i] = constrain(c1 + delta, 0, 255);
    }
    (this->*setPixel)(j, color);
  }
}

// fades all pixels to secondary color (applies to all pixels in segment, does not respect virtual strips)
void Segment::fadeToSecondaryBy(uint8_t fadeBy) const {
  if (!isActive() || fadeBy == 0) return;   // optimization - no scaling to apply
  // always fade all pixels (blending will take care of grouping, spacing and clipping)
  const uint8_t mappedFade = getMappedRate(fadeBy); // range [0, 255] non-linear; to behave more like fade_out()
  if (pixels) for (unsigned i = 0; i < length(); i++) setPixelColorRaw(i, getPixelColorRaw(i).nblend(colors[1], mappedFade));
  else        for (unsigned i = 0; i < length(); i++) setStripPixelColor(i, getPixelColor(i).nblend(colors[1], mappedFade));
}

// fades all pixels to black using nscale8() (applies to all pixels in segment, does not respect virtual strips)
// fading is highly dependant on frame rate (higher frame rates, faster fading)
void Segment::fadeToBlackBy(uint8_t fadeBy) const {
  if (!isActive() || fadeBy == 0) return;   // optimization - no scaling to apply
  // always fade all pixels (blending will take care of grouping, spacing and clipping)
  uint8_t scale = 255 - fadeBy; // slight optimization
  if (pixels) for (unsigned i = 0; i < length(); i++) setPixelColorRaw(i, getPixelColorRaw(i).nscale8(scale)); // will not fade white channel
  else        for (unsigned i = 0; i < length(); i++) setStripPixelColor(i, getPixelColor(i).nscale8(scale)); // will not fade white channel
}

// fades all pixels to transparent (applies to all pixels in segment, does not respect virtual strips)
// fading is highly dependant on frame rate (higher frame rates, faster fading)
void Segment::fadeOut(uint8_t fadeBy) const {
  if (!isActive() || fadeBy == 0 || hasWhite()) return;   // optimization - no scaling to apply
  // always fade all pixels (blending will take care of grouping, spacing and clipping)
  const uint8_t mappedFade = getMappedRate(fadeBy); // range [0, 255] non-linear; to behave more like fade_out()
  if (pixels) for (unsigned i = 0; i < length(); i++) setPixelColorRaw(i, getPixelColorRaw(i).nfadeOut(mappedFade)); // only fades alpha channel
  else        for (unsigned i = 0; i < length(); i++) setStripPixelColor(i, getPixelColor(i).nfadeOut(mappedFade)); // only fades alpha channel
}

// blurs 1D segment content, source: FastLED colorutils.cpp (applies to all pixels in segment, does not respect virtual strips)
// Note: for blur_amount > 215 this function does not work properly (creates alternating pattern)
void Segment::blur(uint8_t blur_amount, bool smear) const {
  if (!isActive() || blur_amount == 0) return; // optimization: 0 means "don't blur"

  // support bufferless segment
  void  (Segment::*setPixel)(unsigned, const CRGBA&) const = pixels ? &Segment::setPixelColorRaw : &Segment::setStripPixelColor;
  CRGBA (Segment::*getPixel)(unsigned) const               = pixels ? &Segment::getPixelColorRaw : &Segment::getPixelColor;

  uint8_t keep = smear ? 255 : 255 - blur_amount;
  uint8_t seep = blur_amount >> (1 + smear);
  CRGBA carryover{0,0,0,0};
  for (unsigned i = 0; i < length(); i++) {
    CRGBA cur = (this->*getPixel)(i);
    CRGBA part = cur.scale8(seep);
    cur.nscale8(keep);
    cur += carryover;
    if (i > 0) (this->*setPixel)(i - 1, (this->*getPixel)(i - 1).nadd(part));
    (this->*setPixel)(i, cur); // first pixel
    carryover = part;
  }
}

/*
 * Gets a single color from the currently selected palette.
 * @param i Palette Index (if mapping is true, the full palette will be _virtualSegmentLength long, if false, 255). Will wrap around automatically.
 * @param mapping if true, LED position in segment is considered for color
 * @param moving FastLED palettes will usually wrap back to the start smoothly. Set to true if effect has moving palette and you want wrap.
 * @param mcol If the default palette 0 is selected, return the standard color 0, 1 or 2 instead. If >2 rainbow colors are used if not pixel-mapped otherwise Default/Partycolors palette
 * @param pbri Value to scale the brightness of the returned color by. Default is 255. (no scaling)
 * @returns Single color from palette
 */
CRGBA Segment::color_from_palette(uint16_t i, bool mapping, bool moving, uint8_t mcol, uint8_t pbri) const {
  CRGBA color = getCurrentColor(mcol);  // _currentColor[] either has W channel if segment hasWhite() or forces alpha channel to 255 otherwise
  bool hasW = hasWhite(); // slight optimization
  // default palette or no RGB support on segment
  if ((palette == 0 && mcol < NUM_COLORS) || !hasRGB()) {
    return hasW ? color.nscale8_white(pbri) : color.nscale8(pbri); // preserve alpha/white channel if RGB
  }

  unsigned paletteIndex = i;
  if (mapping) paletteIndex = min((i*255)/vLength(), 255U);

  CRGBA palcol;
  if (palette == 0 && mcol >= NUM_COLORS && !mapping) {
    // behave like color_wheel() if default palette is selected and no mapping is requested and no standard color is requested
    paletteIndex = 255 - (paletteIndex & 0xFF);
    unsigned r = 0, g = 0, b = 0;
    // by @TripleWhy https://github.com/Aircoookie/WLED/pull/3681 (https://github.com/TripleWhy)
    // HSV 2 RGB conversion, assuming H=pos*360°/256, S=1 and V=1. (see also hsv2rgb() for more universal approach)
    const unsigned h = (paletteIndex * 3) >> 7;    // avoid division: s = (pos * 3) / 128;
    const unsigned f = (paletteIndex * 6) & 0xFF;  // avoid modulus: f = (pos * 6) % 256
    switch (h) {
      case  0: r = 255;     g = f;       break;
      case  1: r = 255 - f; g = 255;     break;
      case  2: g = 255;     b = f;       break;
      case  3: g = 255 - f; b = 255;     break;
      case  4: r = f;       b = 255;     break;
      default: r = 255;     b = 255 - f; break;
    }
    palcol = CRGBA(r, g, b).nscale8(pbri);
  } else {
    // paletteBlend: 0 - wrap when moving, 1 - always wrap, 2 - never wrap, 3 - none (undefined/no interpolation of palette entries)
    // ColorFromPalette (for CRGBPalette16) interpolations are: NOBLEND, LINEARBLEND, LINEARBLEND_NOWRAP, we use LINEARBLEND for wrapping palette
    #ifdef ESP8266
    TBlendType blend = NOBLEND;
    switch (paletteBlend) {
      case 0: blend = moving ? LINEARBLEND : LINEARBLEND_NOWRAP; break;
      case 1: blend = LINEARBLEND; break;
      case 2: blend = LINEARBLEND_NOWRAP; break;
    }
    palcol = ColorFromPalette(_currentPalette, paletteIndex, pbri, blend);
    #else
    TBlendType blend = (moving && paletteBlend == 0) || paletteBlend == 1 ? LINEARBLEND : NOBLEND;
    if (blend == LINEARBLEND) {
      if (paletteIndex > 240) {
        // we need wrapping -> create gradient for last 16 entries
        CRGB tmp[16];
        fill_gradient_RGB(tmp, 0, _currentPalette[255], 15, _currentPalette[0]);
        palcol = tmp[paletteIndex - 240];
      } else {
        paletteIndex = (paletteIndex * 255) / 240;  // expand index to fit 256 entries in palette
        palcol = ColorFromPalette(_currentPalette, paletteIndex, pbri, blend); // all 256 entries are pre-blended (if set so) and do not wrap
      }
    } else
      palcol = ColorFromPalette(_currentPalette, paletteIndex, pbri, blend); // all 256 entries are pre-blended (if set so) and do not wrap
    #endif
  }
  if (hasW) palcol.alpha = color.alpha; // preserve white channel
  return palcol;
}


///////////////////////////////////////////////////////////////////////////////
// WS2812FX class implementation
///////////////////////////////////////////////////////////////////////////////

//do not call this method from system context (network callback)
void WS2812FX::finalizeInit() {
  //reset segment runtimes
  restartRuntime();

  _options = 0; // _hasRGB = _hasWhiteChannel = _hasCCT = _isOffRefreshRequired = false;
  BusManager::removeAll();

  unsigned digitalCount = 0;
  unsigned maxI2S = 0;
#if defined(ARDUINO_ARCH_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32C3)
  // determine if it is sensible to use parallel I2S outputs on ESP32 (i.e. more than 5 outputs = 1 I2S + 4 RMT)
  bool needsParallelI2S = useParallelI2S;
  unsigned busType = 0;
  for (const auto &bus : busConfigs) {
    if (Bus::isDigital(bus.type) && !Bus::is2Pin(bus.type)) {
      const unsigned memB = bus.memUsage(digitalCount++);   // does not include DMA/RMT buffer
      if (digitalCount <= WLED_MAX_RMT_CHANNELS) continue;  // no restrictions for RMT buses
      if (busType == 0) busType = bus.type;                 // remember first I2S bus type
      if (busType != bus.type || bus.count > MAX_I2S_LEDS) {
        DEBUG_PRINTF_P(PSTR("Mixed digital I2S bus types detected or too many LEDs! Forcing single I2S output.\n"));
        needsParallelI2S = false; // mixed bus types, no parallel I2S
      }
      if (memB > maxI2S) maxI2S = memB;
    }
  }
  // we may remove 600 LEDs per bus limit if there is more than 60kB free DMA memory (S3 or plain ESP32 without usermods)
  if (needsParallelI2S && digitalCount > WLED_MAX_RMT_CHANNELS+1) {
    BusManager::useParallelOutput(); // must call before creating buses
    maxI2S *= 8;
  }
  DEBUG_PRINTF_P(PSTR("Maximum I2S memory: %uB\nDigital buses: %u\n"), maxI2S, digitalCount);
  digitalCount = 0; // reset for actual bus creation
#endif

  DEBUG_PRINTF_P(PSTR("Heap before buses: %d\n"), getFreeHeapSize());
  // create buses/outputs
  unsigned mem = 0;
  for (const auto &bus : busConfigs) {
    const bool isDigitalNon2Pin = Bus::isDigital(bus.type) && !Bus::is2Pin(bus.type);
    unsigned memB = bus.memUsage(isDigitalNon2Pin ? digitalCount++ : 0); // does not include DMA/RMT buffer
    if (!isDigitalNon2Pin || digitalCount <= WLED_MAX_RMT_CHANNELS) mem += memB;
    if (mem + maxI2S <= MAX_LED_MEMORY) {
      if (BusManager::add(bus) < 0) {
        DEBUG_PRINTF_P(PSTR("Bus %d (%d) #%u not created or not valid!\n"), (int)bus.type, (int)bus.count, digitalCount);
        break;
      }
    } else {
      DEBUG_PRINTF_P(PSTR("Out of LED memory! Bus %d (%d) #%u not created."), (int)bus.type, (int)bus.count, digitalCount);
      break;
    }
  }
  DEBUG_PRINTF_P(PSTR("LED buffer size: %uB/%uB\n"), mem + maxI2S, BusManager::memUsage());
  busConfigs.clear();
  busConfigs.shrink_to_fit();

  // validation and initialisation of buses
  _length = 0;
  for (size_t i=0; i<BusManager::getNumBusses(); i++) {
    Bus *bus = BusManager::getBus(i);
    if (!bus || !bus->isOk() || bus->getStart() + bus->getLength() > MAX_LEDS) break;
    //RGBW mode is enabled if at least one of the strips is RGBW
    _hasWhiteChannel |= bus->hasWhite();
    _hasCCT          |= bus->hasCCT();
    _hasRGB          |= bus->hasRGB();
    //refresh is required to remain off if at least one of the strips requires the refresh.
    _isOffRefreshRequired |= bus->isOffRefreshRequired() && !(bus->isPWM() || bus->isHub75()); // use refresh bit for phase shift with analog or hub75
    unsigned busEnd = bus->getStart() + bus->getLength();
    if (busEnd > _length) _length = busEnd;
    // This must be done after all buses have been created, as some kinds (parallel I2S) interact
    bus->begin();
    bus->setBrightness(bri);
  }

  // if no valid bus was added, add a dummy one
  if (_length == 0) {
    BusManager::removeAll(); // release all memory allocated by buses created so far
    uint8_t pins[] = { DEFAULT_LED_PIN };
    if (BusManager::add(BusConfig(DEFAULT_LED_TYPE,pins,0,DEFAULT_LED_COUNT)) < 0) { // add dummy bus to avoid crashes
      // something went horribly wrong
      DEBUG_PRINTLN(F("Fatal error: unable to add fallback bus!"));
      _length = 1;
    } else {
      _length = DEFAULT_LED_COUNT;
      _hasWhiteChannel = _hasCCT = _isOffRefreshRequired = false;
      _hasRGB = true;
      BusManager::getBus(0)->begin();
      BusManager::getBus(0)->setBrightness(bri);
      DEBUG_PRINTLN(F("Added fallback bus."));
    }
  }

  BusManager::initializeABL(milliAmpsMax);  // if milliAmpsMax is 0, per output ABL will be enabled if supported by bus
  DEBUG_PRINTF_P(PSTR("Heap after buses: %d\n"), getFreeHeapSize());

  Segment::maxWidth  = _length;
  Segment::maxHeight = 1;

  //segments are created in makeAutoSegments();
  DEBUG_PRINTLN(F("Loading custom ledmaps"));
  deserializeMap();     // (re)load default ledmap (will also setUpMatrix() if ledmap does not exist)
  reallocatePixelBuffer();  // fix for wled#5669
  DEBUG_PRINTF_P(PSTR("strip buffer %uB @ %p\n"), getLengthTotal() * sizeof(uint32_t), _pixels);
  DEBUG_PRINTF_P(PSTR("Heap after strip init: %uB\n"), getFreeHeapSize());
}

void WS2812FX::service() {
  unsigned long nowUp = millis(); // Be aware, millis() rolls over every 49 days
  now = nowUp + timebase;
  if (nowUp - _lastShow < MIN_SHOW_DELAY || _suspend) return;
  bool doShow = false;

  applySegmentUpdates(); // apply any geometry updates (e.g. segment length changes) before servicing segments

  _isServicing = true;
  _segment_index = 0;

  for (Segment &seg : _segments) {
    if (_suspend) break; // immediately stop processing segments if suspend requested during service()

    // process transition (also pre-calculates progress value)
    seg.handleTransition();
    // reset the segment runtime data if needed
    seg.resetIfRequired();

    const bool mustUpdate = _triggered || (doShow && seg.mode == FX_MODE_STATIC);
    // only run effect function on active segment, if not frozen and not off (except in transition)
    // last condition ensures all solid segments are updated at the same time
    if (seg.isActive() && !seg.freeze && (seg.on || seg.isInTransition()) && (mustUpdate || seg.needsUpdate(nowUp))) {
      doShow = true;

      #if defined(BOARD_HAS_PSRAM) && (defined(CONFIG_IDF_TARGET_ESP32S2)|| defined(CONFIG_IDF_TARGET_ESP32S3))
      // preload PSRAM buffer into cache
      preload_psram_buffer(seg.getPixels(), seg.length() * sizeof(CRGBA));
      #endif

      // Effect blending
      uint16_t prog = seg.progress();
      // rely on segment's pixel buffer to maintain pixel values if effect function is not called
      if (mustUpdate || nowUp >= seg.next_time) {
        seg.beginDraw(prog);                // set up parameters for get/setPixelColor() (will also blend colors and palette if blend style is FADE)
        _currentSegment = &seg;             // set current segment for effect functions (SEGMENT & SEGENV)
        // workaround for on/off transition to respect blending style
        seg.next_time = nowUp + getMode(seg.mode)();  // run new/current mode (needed for bri workaround)
        seg.call++;
      }

      // if segment is in transition and no old segment exists we don't need to run the old mode
      // (blendSegments() takes care of On/Off transitions and clipping)
      Segment *segO = seg.getOldSegment();
      if (segO && /*segO->isActive() &&*/ (seg.mode != segO->mode || transitionStyle != TRANSITION_FADE ||
          (segO->name != seg.name && segO->name && seg.name && strncmp(segO->name, seg.name, WLED_MAX_SEGNAME_LEN) != 0))) {
        // rely on old segment's pixel buffer to maintain pixel values if effect function is not called
        if (mustUpdate || nowUp >= segO->next_time) {
          segO->beginDraw(prog);            // set up palette & colors (also sets draw dimensions), parent segment has transition progress
          _currentSegment = segO;           // set current segment
          segO->next_time = nowUp + getMode(segO->mode)();  // run old mode
          segO->call++;                     // increment old mode run counter
        }
      }
    }
    _segment_index++;
  }
  // if _frametime has passed and no segments updated (doShow==false) we will still do show()
  // this will allow brightness change to be applied regardless of actual pixels change
  if (nowUp - _lastShow >= _frametime) doShow = true;

  #ifdef WLED_DEBUG_FX
  if (millis() - nowUp > _frametime) DEBUGFX_PRINTF_P(PSTR("Slow effects %u/%d.\n"), (unsigned)(millis()-nowUp), (int)_frametime);
  #endif
  if (doShow && !_suspend) {
    yield();
    Segment::handleRandomPalette(); // slowly transition random palette; move it into for loop when each segment has individual random palette
    show();
  }
  #ifdef WLED_DEBUG_FX
  if (millis() - nowUp > _frametime) DEBUGFX_PRINTF_P(PSTR("Slow strip %u/%d.\n"), (unsigned)(millis()-nowUp), (int)_frametime);
  #endif

  if (!_suspend) _triggered = false;  // remove triggered flag if not suspended
  _isServicing = false;
}

/*
// inplace 1D blur
static void blur1D(CRGBA *src, unsigned len, uint8_t amount, bool smear = false) {
  // shortcuts
  auto getPixel = [&](unsigned x) { return src[x]; };
  auto setPixel = [&](unsigned x, const CRGBA &c) { src[x] = c; };

  if (amount) {
    const uint8_t keepx = smear ? 255 : 255 - amount;
    const uint8_t seepx = amount >> (1 + smear);
    CRGBA carryover{0,0,0,0};
    for (unsigned x = 0; x < len; x++) {
      CRGBA cur{getPixel(x)};
      CRGBA part{cur.scale8(seepx)}; // we are assuming RGBW pixels here as we also want to blur alpha channel
      cur.nscale8(keepx);
      cur += carryover;
      if (x > 0) setPixel(x - 1, getPixel(x - 1).nadd(part));
      setPixel(x, cur); // first pixel
      carryover = part;
    }
  }
}

// inplace 2D blur, can be asymmetrical
static void blur2D(CRGBA *src, unsigned cols, unsigned rows, uint8_t blur_x, uint8_t blur_y, bool smear = false) {
  // shortcuts
  auto getPixelXY = [&](unsigned x, unsigned y) { return src[x + y * cols]; };
  auto setPixelXY = [&](unsigned x, unsigned y, const CRGBA &c) { src[x + y * cols] = c; };

  if (blur_x) {
    const uint8_t keepx = smear ? 255 : 255 - blur_x;
    const uint8_t seepx = blur_x >> (1 + smear);
    for (unsigned row = 0; row < rows; row++) { // blur rows (x direction)
      CRGBA carryover{0,0,0,0};
      for (unsigned x = 0; x < cols; x++) {
        CRGBA cur{getPixelXY(x, row)};
        CRGBA part{cur.scale8(seepx)}; // we are assuming RGBW pixels here as we also want to blur alpha channel
        cur.nscale8(keepx);
        cur += carryover;
        if (x > 0) setPixelXY(x - 1, row, getPixelXY(x - 1, row).nadd(part));
        setPixelXY(x, row, cur); // first pixel
        carryover = part;
      }
    }
  }
  if (blur_y) {
    const uint8_t keepy = smear ? 255 : 255 - blur_y;
    const uint8_t seepy = blur_y >> (1 + smear);
    for (unsigned col = 0; col < cols; col++) {
      CRGBA carryover{0,0,0,0};
      for (unsigned y = 0; y < rows; y++) {
        CRGBA cur{getPixelXY(col, y)};
        CRGBA part{cur.scale8(seepy)};
        cur.nscale8(keepy);
        cur += carryover;
        if (y > 0) setPixelXY(col, y - 1, getPixelXY(col, y - 1).nadd(part));
        setPixelXY(col, y, cur); // first pixel
        carryover = part;
      }
    }
  }
}
*/

// SIMD & Gaussian-like blur credit @dedehai wled#6064
// CRGBA conversion @blazoncek

// produces fully opaque averaged color
static inline CRGBA avg2Floor(const CRGBA &a, const CRGBA &b) {
  return (a.color32 & b.color32) + (((a.color32 ^ b.color32) & 0xFEFEFEFEu) >> 1); // fast floor((x + y) / 2) without channel unpacking
}
// produces fully opaque averaged color
static inline CRGBA avg2Ceil(const CRGBA &a, const CRGBA &b) {
  return (a.color32 | b.color32) - (((a.color32 ^ b.color32) & 0xFEFEFEFEu) >> 1); // fast ceil((x + y) / 2)  without channel unpacking
}

// empirically determined max strength of IIR pass (in forumla: alpha = 255 - ((blur * iirWeight) >> 8); were blur=[0,127])
static constexpr unsigned iirWeight = 160U;

// Speed optimized in-place Gaussian-like 1D blur: weighted binomial ([1,2,1]/4 max) + symmetric Neumann Fwd/Bwd IIR.
// @param alpha strength of IIR (176 - 255, 255 == no IIR)
// @param bwdInit backwards pass init parameter (to remove jumps)
// @param binomAmt strength of binomial part (255==full binomial; else add half of prev/next average)
static void blurGaussian(CRGBA *px, unsigned len, unsigned stride, uint8_t alpha, uint8_t bwdInit, uint8_t binomAmt) {
  // [t/4, 1-t/2, t/4] == blend(cur, avg(prev,next), t/2); at 255 use bias-balanced avg2Ceil(cur, avg2Floor(prev,next))
  const uint8_t half = (binomAmt + 1) >> 1;
  const bool fullBinom = (binomAmt == 255);
  auto binomial = [&](const CRGBA &prev, const CRGBA &cur, const CRGBA &next) {
    CRGBA avg = avg2Floor(prev, next);
    return (fullBinom ? avg2Ceil(cur, avg) : cur.blend(avg, half)).setOpacity(cur.a);
  };

  CRGBA *lastPx = px + (len - 1) * stride;
  CRGBA  last = *lastPx;  // store last pixel for backward pass

  // forward pass IIR (using weighted binomial smoothing)
  CRGBA *p = px;
  CRGBA  prev = *p;
  CRGBA  cur = *p;
  CRGBA  s = cur;
  while (p != lastPx) {
    CRGBA next = *(p + stride);
    *p = s.nblend(binomial(prev, cur, next), alpha);
    prev = cur;
    cur = next;
    p += stride;
  }
  *p = s.nblend(binomial(prev, cur, cur), alpha);  // last pixel, Neumann edge

  // backward pass: s still holds the forward result of the last pixel, no need to reload it
  s.nblend(last, (uint8_t)(255-bwdInit));
  while (true) {
    *p = s.nblend(*p, alpha);
    if (p == px) break;
    p -= stride;
  }
}

// https://en.wikipedia.org/wiki/Blend_modes but using a for top layer & b for bottom layer
static uint8_t _top       (uint8_t a, uint8_t b) { return a; } // not really used, but implemented for completeness
static uint8_t _bottom    (uint8_t a, uint8_t b) { return b; } // not really used, but implemented for completeness
static uint8_t _add       (uint8_t a, uint8_t b) { unsigned t = a + b; return t > 255 ? 255 : t; } // not really used, but implemented for completeness
static uint8_t _subtract  (uint8_t a, uint8_t b) { return b > a ? (b - a) : 0; }
static uint8_t _difference(uint8_t a, uint8_t b) { return b > a ? (b - a) : (a - b); }
static uint8_t _average   (uint8_t a, uint8_t b) { return (a + b) >> 1; }
#if defined(ESP8266) || defined(CONFIG_IDF_TARGET_ESP32C3)
static uint8_t _multiply  (uint8_t a, uint8_t b) { return (((uint16_t)a * b) + 255) >> 8; } // faster than division on C3 but slightly less accurate
#else
static uint8_t _multiply  (uint8_t a, uint8_t b) { return (a * b) / 255; } // origianl uses a & b in range [0,1]
#endif
static uint8_t _divide    (uint8_t a, uint8_t b) { return a > b ? (b * 255) / a : 255; }
static uint8_t _lighten   (uint8_t a, uint8_t b) { return a > b ? a : b; }
static uint8_t _darken    (uint8_t a, uint8_t b) { return a < b ? a : b; }
static uint8_t _screen    (uint8_t a, uint8_t b) { return 255 - _multiply(~a,~b); } // 255 - (255-a)*(255-b)/255
static uint8_t _overlay   (uint8_t a, uint8_t b) { return b < 128 ? 2 * _multiply(a,b) : (255 - 2 * _multiply(~a,~b)); }
static uint8_t _hardlight (uint8_t a, uint8_t b) { return a < 128 ? 2 * _multiply(a,b) : (255 - 2 * _multiply(~a,~b)); }
#if defined(ESP8266) || defined(CONFIG_IDF_TARGET_ESP32C3)
static uint8_t _softlight (uint8_t a, uint8_t b) { return (((b * b * (255 - 2 * a) + 255) >> 8) + 2 * a * b + 255) >> 8; } // Pegtop's formula (1 - 2a)b^2 + 2ab
#else
static uint8_t _softlight (uint8_t a, uint8_t b) { return (b * b * (255 - 2 * a) + 2*255 * a * b) / (255*255); } // Pegtop's formula (1 - 2a)b^2 + 2ab
#endif
static uint8_t _dodge     (uint8_t a, uint8_t b) { return _divide(~a,b); }
static uint8_t _burn      (uint8_t a, uint8_t b) { return ~_divide(a,~b); }
static uint8_t _stencil   (uint8_t a, uint8_t b) { return a ? a : b; } // not really used, but implemented for completeness
static uint8_t _hue       (uint8_t a, uint8_t b) { return a; } // not really used, but implemented for completeness
static uint8_t _sat       (uint8_t a, uint8_t b) { return a; } // not really used, but implemented for completeness
static uint8_t _val       (uint8_t a, uint8_t b) { return a; } // not really used, but implemented for completeness

void WS2812FX::blendSegment(const Segment &topSegment, uint8_t *_pixelCCT) const {

  typedef uint8_t(*FuncType)(uint8_t, uint8_t);
  // when expanding the funcs array, also update "bm" property limits in json.cpp
  FuncType funcs[BLEND_MODE_COUNT] = {
    _top,        _bottom,    _add,      _subtract,
    _difference, _average,   _multiply, _divide,
    _lighten,    _darken,    _screen,   _overlay,
    _hardlight,  _softlight, _dodge,    _burn,
    _stencil,    _hue,       _sat,      _val
  };

  const size_t blendMode = topSegment.blendMode < countof(funcs) ? topSegment.blendMode : 0;
  const auto func  = funcs[blendMode]; // blendMode % (sizeof(funcs) / sizeof(FuncType))
  const auto blend = [&](uint32_t t, uint32_t b){
    // handle special modes first
    switch (blendMode) {
      case 0 : return t;              // top (faster than channel lambda)
      case 1 : return b;              // bottom (faster than channel lambda)
      case 2 : return color_add(t,b); // add (faster than channel lambda)
      case 16: return t ? t : b;      // stencil (use top layer if not black, else bottom)
      case 17: { // hue (uses top hue, bottom saturation & value), keeps top white channel
        CHSV32 ht = CHSV32(t), hb = CHSV32(b);
        CHSV32 hc(ht.h, hb.s, hb.v);
        CRGBA c; c = t;
        hsv2rgb(hc, c);
        return c.color32;
      }
      case 18: { // saturation (uses top saturation, bottom hue & value), keeps top white channel
        CHSV32 ht = CHSV32(t), hb = CHSV32(b);
        CHSV32 hc(hb.h, ht.s, hb.v);
        CRGBA c; c = t;
        hsv2rgb(hc, c);
        return c.color32;
      }
      case 19: { // value (uses top value, bottom hue & saturation), keeps top white channel
        CHSV32 ht = CHSV32(t), hb = CHSV32(b);
        CHSV32 hc(hb.h, hb.s, ht.v);
        CRGBA c; c = t;
        hsv2rgb(hc, c);
        return c.color32;
      }
    }
    return RGBW32(func(R(t),R(b)), func(G(t),G(b)), func(B(t),B(b)), func(W(t),W(b)));
  };

  const int     length     = topSegment.length();     // physical segment length (counts all pixels in 2D segment)
  const int     width      = topSegment.width();
  const int     height     = topSegment.height();
  // if we are in live (mainSegmentOnly or override) mode and arlsDisableGammaCorrection is true we need to apply gamma to non-main segments
  // (realtimeLock() will set gamma32Func to nullGamma32 so bus will not apply gamma correction)
  // fix for wled#5661
  const bool    applyGamma = realtimeMode                                                   // are we in realtime mode
                          && arlsDisableGammaCorrection                                     // does setting prevent gamma to be applied on bus level
                          && gammaCorrectCol                                                // do we even have gamma correction
                          && (&topSegment != &_segments[_mainSegment] || realtimeOverride); // is this a non-main segment or we have override
  const unsigned progress  = topSegment.progress();
  const unsigned progInv   = 0xFFFFU - progress;
  const uint8_t  opacity   = topSegment.currentBri(); // returns transitioned opacity for style FADE
  const uint8_t  cct       = topSegment.currentCCT();
  const bool     hasWhite  = topSegment.hasWhite();
  const unsigned orgTS     = transitionStyle;
  if (width*height == 1) transitionStyle = TRANSITION_FADE; // disable style for single pixel segments (use fade instead)

#ifndef WLED_DISABLE_2D
  const auto    XY         = [](int x, int y){ return x + y*Segment::maxWidth; };
  const size_t  matrixSize = Segment::maxWidth * Segment::maxHeight;
  const size_t  startIndx  = XY(topSegment.start, topSegment.startY);
  const size_t  stopIndx   = startIndx + length;

  // zooming and rotation
  const int speedAdjust = 10 * WLED_FPS / getTargetFps(); // adjust rotation speed based on target fps
  auto RotateAndZoom = [](const CRGBA *srcPixels, CRGBA *destPixels, int midX, int midY, int cols, int rows, int shearAngleTimesTen, int zoomOffset, bool wrap, bool mirror) {
    for (int i = 0; i < cols * rows; i++) destPixels[i] = CRGBA(0,0,0); // fill black

    constexpr uint8_t Scale_Shift = 10;
    constexpr int Fixed_Scale = (1 << Scale_Shift);
    constexpr int RoundVal = (1 << (Scale_Shift - 1));
    constexpr int zoomRange = (Fixed_Scale * 3) / 4;  // 768
    int zoomScale = Fixed_Scale + (zoomOffset * zoomRange) / 8; // zoomOffset: -8 .. +7 -> zoomScale: 256 .. 1696
    if (zoomScale <= 0) zoomScale = 1; // avoid divide-by-zero and negative zoom

    const bool flip = (shearAngleTimesTen > 900 && shearAngleTimesTen < 2700); // Flip to avoid instability near 180°
    if (flip) { shearAngleTimesTen = (shearAngleTimesTen + 1800); while (shearAngleTimesTen >= 3600) shearAngleTimesTen -= 3600; }

    // Calculate shearX and shearY
    const float angleRadians = radians(shearAngleTimesTen)*0.1f;
    const int shearX = -tan_t(angleRadians / 2) * Fixed_Scale;
    const int shearY =  sin_t(angleRadians)     * Fixed_Scale;

    const int WRAP_PAD_X = cols << 5; // ×32
    const int WRAP_PAD_Y = rows << 5; // Ensures wrap works with large negative coordinates when zoomed out

    // Use inverse mapping: iterate destination pixels, find source coordinates
    for (int destY = 0; destY < rows; destY++) {
      for (int destX = 0; destX < cols; destX++) {
        // Translate destination to origin
        int dx = destX - midX;
        int dy = destY - midY;

        // Inverse shear transformations (reverse order)
        int x1 = dx - ((shearX * dy + RoundVal) >> Scale_Shift);
        int y0 = dy - ((shearY * x1 + RoundVal) >> Scale_Shift);
        int x0 = x1 - ((shearX * y0 + RoundVal) >> Scale_Shift);

        // Apply zoom to source coordinates
        x0 = (x0 * Fixed_Scale) / zoomScale;
        y0 = (y0 * Fixed_Scale) / zoomScale;

        // Handle flip
        int srcX = flip ? (midX - x0) : (midX + x0);
        int srcY = flip ? (midY - y0) : (midY + y0);

        // Bounds check or wrap
        if (wrap) { // Wrap around
          srcX = (srcX + WRAP_PAD_X); while (srcX >= cols) srcX -= cols; // modulo operation: srcX %= cols;
          srcY = (srcY + WRAP_PAD_Y); while (srcY >= rows) srcY -= rows;
          if (mirror) { // Wrap plus mirror
            const int tileX = (srcX + WRAP_PAD_X) / cols;
            const int tileY = (srcY + WRAP_PAD_Y) / rows;
            // Flip on odd tiles
            if (tileX & 1) srcX = cols - 1 - srcX;
            if (tileY & 1) srcY = rows - 1 - srcY;
          }
        }
        if ((unsigned)srcX >= (unsigned)cols || (unsigned)srcY >= (unsigned)rows) continue;

        // Sample from source & write to destination
        destPixels[destX + destY * cols] = srcPixels[srcX + srcY * cols];
      }
    }
  };
#endif

#ifndef WLED_DISABLE_FASTPATH
  // fast path (by @dedehai): handle the default case - no transitions, no grouping/spacing, no mirroring, no CCT
  if (!topSegment.isInTransition() && topSegment.groupLength() == 1 && !topSegment.mirror && !topSegment.mirror_y) {
  #ifndef WLED_DISABLE_2D
    // 2D fast path
    if (isMatrix && stopIndx <= matrixSize && !_pixelCCT) {
      // support for segment zooming and rotation (relatively little impact if used)
      CRGBA *_pixelsN = topSegment.getPixels();
      const bool zoomOrRotate = topSegment.rotateSpeed != 8 || topSegment.zoomAmount != 8;
      if (zoomOrRotate || topSegment.blurAmount) {
        _pixelsN = new CRGBA[width * height];
        if (zoomOrRotate) {
          if (topSegment.rotateSpeed != 8) {
            int angle = topSegment._rotatedAngle;
            angle += (topSegment.rotateSpeed-8) * speedAdjust;
            while (angle < 0) angle += 3600;
            while (angle >= 3600) angle -= 3600;
            topSegment._rotatedAngle = angle;
          } else {
            topSegment._rotatedAngle = 0;
          }
          RotateAndZoom(topSegment.getPixels(), _pixelsN, width/2, height/2, width, height, topSegment._rotatedAngle, topSegment.zoomAmount - 8, topSegment.zoomWrap, topSegment.zoomMirror);
        } else memcpy(_pixelsN, topSegment.getPixels(), width * height * sizeof(CRGBA));
        //if (topSegment.blurAmount) blur2D(_pixelsN, width, height, topSegment.blurAmount, topSegment.blurAmount);
        if (topSegment.blurAmount) {
          const uint8_t binomAmt = (topSegment.blurAmount >= 64) ? 255 : ((topSegment.blurAmount * 255U + 32U) >> 6); // binomial full strength at blurAmount = 64 (linear ramp)
          const uint8_t alpha = 255U - ((iirWeight * topSegment.blurAmount) >> 8); // IIR alpha: controls strength of IIR
          const uint8_t bwdInit = ((255U - alpha) * 255U) / (510U - alpha); // jump-free backward-pass at edges
          if (width  > 1) for (unsigned y = 0; y < height; y++) blurGaussian(_pixelsN + y * width, width,  1,     alpha, bwdInit, binomAmt);
          if (height > 1) for (unsigned x = 0; x < width; x++)  blurGaussian(_pixelsN + x,         height, width, alpha, bwdInit, binomAmt);
        }
      }
      // adjust starting position and steps based on Reverse/Transpose
      if (!topSegment.transpose) {
        //DEBUGFX_PRINTLN(F("Fastpath 2D non-transposed."));
        // Calculate pointer steps to avoid 'if' and 'XY()' inside loops
        int x_inc = 1;
        int y_inc = Segment::maxWidth;
        size_t start_offset = startIndx;
        if (topSegment.reverse)   { start_offset += (width - 1); x_inc = -x_inc; }
        if (topSegment.reverse_y) { start_offset += (height - 1) * Segment::maxWidth; y_inc = -y_inc; }
        for (int y = 0; y < height; y++) {
          uint32_t* pRow = &_pixels[start_offset + y * y_inc];
          const int y_width = y * width;
          for (int x = 0; x < width; x++) {
            uint32_t* p = pRow + x * x_inc;
            CRGBA c_a = _pixelsN[x + y_width];
            const unsigned o   = hasWhite ? opacity : (opacity * (c_a.a + 1)) >> 8; // combine segment opacity with pixel opacity (c_a.a is alpha channel)
            const uint32_t c   = hasWhite ? c_a.color32 : c_a.color32 & 0xFFFFFF;
            *p = color_blend(*p, blend(c, *p), o);
          }
        }
      } else { // transposed
        //DEBUGFX_PRINTLN(F("Fastpath 2D transposed."));
        for (int y = 0; y < height; y++) {
          const int px = topSegment.reverse ? (height - y - 1) : y;                 // source pixel: swap y into x, reverse if needed
          for (int x = 0; x < width; x++) {
            const int      py  = topSegment.reverse_y ? (width  - x - 1) : x;       // source pixel: swap x into y, reverse if needed
            const CRGBA    c_a = _pixelsN[px + py * height];                        // height = virtual width
            const unsigned o   = hasWhite ? opacity : (opacity * (c_a.a + 1)) >> 8; // combine segment opacity with pixel opacity (c_a.a is alpha channel)
            const uint32_t c   = hasWhite ? c_a.color32 : c_a.color32 & 0xFFFFFF;
            const size_t   idx = XY(topSegment.start + x, topSegment.startY + y);   // write logical (non swapped) pixel coordinate
            _pixels[idx] = color_blend(_pixels[idx], blend(c, _pixels[idx]), o);
          }
        }
      }
      if (zoomOrRotate || topSegment.blurAmount) delete[] _pixelsN;
      return;
    } else
  #endif
    if (!isMatrix) {
      // 1D fast path, include CCT as it is more common on 1D setups
      int start = topSegment.start;
      int off   = topSegment.offset;
      CRGBA *_pixelsN = topSegment.getPixels();
      if (topSegment.blurAmount) {
        _pixelsN = new CRGBA[length];
        memcpy(_pixelsN, topSegment.getPixels(), length * sizeof(CRGBA));
        //blur1D(_pixelsN, length, topSegment.blurAmount);
        const uint8_t binomAmt = (topSegment.blurAmount >= 64) ? 255 : ((topSegment.blurAmount * 255U + 32U) >> 6); // binomial full strength at blurAmount = 64 (linear ramp)
        const uint8_t alpha = 255U - ((iirWeight * topSegment.blurAmount) >> 8); // IIR alpha: controls strength of IIR
        const uint8_t bwdInit = ((255U - alpha) * 255U) / (510U - alpha); // jump-free backward-pass at edges
        blurGaussian(_pixelsN, length, 1, alpha, bwdInit, binomAmt);
      }
      for (int i = 0; i < length; i++) {
        const CRGBA    c_a = _pixelsN[i];
        const unsigned o   = hasWhite ? opacity : (opacity * (c_a.a + 1)) >> 8; // combine segment opacity with pixel opacity (c_a.a is alpha channel)
        const uint32_t c   = hasWhite ? c_a.color32 : c_a.color32 & 0xFFFFFF;
        int p = topSegment.reverse ? (length - i - 1) : i;
        int idx = start + p + off;
        if (idx >= topSegment.stop) idx -= length;
        _pixels[idx] = color_blend(_pixels[idx], blend(c, _pixels[idx]), o);
        if (_pixelCCT) _pixelCCT[idx] = cct;
      }
      if (topSegment.blurAmount) delete[] _pixelsN;
      return;
    }
  }
#endif

  // slow path: handle transitions, grouping/spacing, segments with clipping and CCT pixels
  Segment::setClippingRect(0, 0);             // disable clipping by default

  const unsigned dw = (transitionStyle == TRANSITION_OUTSIDE_IN ? progInv : progress) * width / 0xFFFFU + 1;
  const unsigned dh = (transitionStyle == TRANSITION_OUTSIDE_IN ? progInv : progress) * height / 0xFFFFU + 1;
  switch (transitionStyle) {
    case TRANSITION_CIRCULAR_IN:  // (must set entire segment, see isPixelXYClipped())
    case TRANSITION_CIRCULAR_OUT: // (must set entire segment, see isPixelXYClipped())
    case TRANSITION_FAIRY_DUST:   // fairy dust (must set entire segment, see isPixelXYClipped())
      Segment::setClippingRect(0, width, 0, height);
      break;
    case TRANSITION_SWIPE_RIGHT:  // left-to-right
    case TRANSITION_PUSH_RIGHT:   // left-to-right
      Segment::setClippingRect(0, dw, 0, height);
      break;
    case TRANSITION_SWIPE_LEFT:   // right-to-left
    case TRANSITION_PUSH_LEFT:    // right-to-left
      Segment::setClippingRect(width - dw, width, 0, height);
      break;
    case TRANSITION_OUTSIDE_IN:   // corners
      Segment::setClippingRect((width + dw)/2, (width - dw)/2, (height + dh)/2, (height - dh)/2); // inverted!!
      break;
    case TRANSITION_INSIDE_OUT:   // outward
      Segment::setClippingRect((width - dw)/2, (width + dw)/2, (height - dh)/2, (height + dh)/2);
      break;
    case TRANSITION_SWIPE_DOWN:   // top-to-bottom (2D)
    case TRANSITION_PUSH_DOWN:    // top-to-bottom (2D)
      Segment::setClippingRect(0, width, 0, dh);
      break;
    case TRANSITION_SWIPE_UP:     // bottom-to-top (2D)
    case TRANSITION_PUSH_UP:      // bottom-to-top (2D)
      Segment::setClippingRect(0, width, height - dh, height);
      break;
    case TRANSITION_OPEN_H:       // horizontal-outward (2D) same look as INSIDE_OUT on 1D
      Segment::setClippingRect((width - dw)/2, (width + dw)/2, 0, height);
      break;
    case TRANSITION_OPEN_V:       // vertical-outward (2D)
      Segment::setClippingRect(0, width, (height - dh)/2, (height + dh)/2);
      break;
    case TRANSITION_SWIPE_TL:     // TL-to-BR (2D)
    case TRANSITION_PUSH_TL:      // TL-to-BR (2D)
      Segment::setClippingRect(0, dw, 0, dh);
      break;
    case TRANSITION_SWIPE_TR:     // TR-to-BL (2D)
    case TRANSITION_PUSH_TR:      // TR-to-BL (2D)
      Segment::setClippingRect(width - dw, width, 0, dh);
      break;
    case TRANSITION_SWIPE_BR:     // BR-to-TL (2D)
    case TRANSITION_PUSH_BR:      // BR-to-TL (2D)
      Segment::setClippingRect(width - dw, width, height - dh, height);
      break;
    case TRANSITION_SWIPE_BL:     // BL-to-TR (2D)
    case TRANSITION_PUSH_BL:      // BL-to-TR (2D)
      Segment::setClippingRect(0, dw, height - dh, height);
      break;
  }

  const Segment *segO = topSegment.getOldSegment();

#ifndef WLED_DISABLE_2D
  if (isMatrix && stopIndx <= matrixSize) {
    const int nCols = topSegment.virtualWidth();
    const int nRows = topSegment.virtualHeight();
    const int oCols = segO ? segO->virtualWidth() : nCols;
    const int oRows = segO ? segO->virtualHeight() : nRows;

    // TODO: CCT would require same treatement as opacity (but is rare and hence not yet implemented)
    const auto setMirroredPixel = [&](int x, int y, uint32_t c, uint8_t o) {
      const int baseX = topSegment.start  + x;
      const int baseY = topSegment.startY + y;
      size_t indx = XY(baseX, baseY); // absolute address on strip
      _pixels[indx] = color_blend(_pixels[indx], blend(c, _pixels[indx]), o);
      if (_pixelCCT) _pixelCCT[indx] = cct;
      // Apply mirroring
      if (topSegment.mirror || topSegment.mirror_y) {
        const int mirrorX = topSegment.start  + width  - x - 1;
        const int mirrorY = topSegment.startY + height - y - 1;
        const size_t idxMX = XY(topSegment.transpose ? baseX : mirrorX, topSegment.transpose ? mirrorY : baseY);
        const size_t idxMY = XY(topSegment.transpose ? mirrorX : baseX, topSegment.transpose ? baseY : mirrorY);
        const size_t idxMM = XY(mirrorX, mirrorY);
        if (topSegment.mirror)                        _pixels[idxMX] = color_blend(_pixels[idxMX], blend(c, _pixels[idxMX]), o);
        if (topSegment.mirror_y)                      _pixels[idxMY] = color_blend(_pixels[idxMY], blend(c, _pixels[idxMY]), o);
        if (topSegment.mirror && topSegment.mirror_y) _pixels[idxMM] = color_blend(_pixels[idxMM], blend(c, _pixels[idxMM]), o);
        if (_pixelCCT) {
          if (topSegment.mirror)                        _pixelCCT[idxMX] = cct;
          if (topSegment.mirror_y)                      _pixelCCT[idxMY] = cct;
          if (topSegment.mirror && topSegment.mirror_y) _pixelCCT[idxMM] = cct;
        }
      }
    };

    CRGBA *_pixelsN = topSegment.getPixels();
    const bool zoomOrRotate = topSegment.rotateSpeed != 8 || topSegment.zoomAmount != 8;
    if (zoomOrRotate || topSegment.blurAmount) {
      _pixelsN = new CRGBA[nCols * nRows];
      if (zoomOrRotate) {
        if (topSegment.rotateSpeed != 8) {
          int angle = topSegment._rotatedAngle;
          angle += (topSegment.rotateSpeed-8) * speedAdjust;
          while (angle < 0) angle += 3600;
          while (angle >= 3600) angle -= 3600;
          topSegment._rotatedAngle = angle;
        } else {
          topSegment._rotatedAngle = 0;
        }
        RotateAndZoom(topSegment.getPixels(), _pixelsN, nCols/2, nRows/2, nCols, nRows, topSegment._rotatedAngle, topSegment.zoomAmount - 8, topSegment.zoomWrap, topSegment.zoomMirror);
      } else memcpy(_pixelsN, topSegment.getPixels(), nCols * nRows * sizeof(CRGBA));
      //if (topSegment.blurAmount) blur2D(_pixelsN, nCols, nRows, topSegment.blurAmount, topSegment.blurAmount);
      if (topSegment.blurAmount) {
        const uint8_t binomAmt = (topSegment.blurAmount >= 64) ? 255 : (uint8_t)((topSegment.blurAmount * 255U + 32U) >> 6); // binomial full strength at blurAmount = 64 (linear ramp)
        const uint8_t alpha = 255 - ((iirWeight * topSegment.blurAmount) >> 8); // alpha: controls strength of IIR
        const uint8_t bwdInit = ((255U - alpha) * 255U) / (510U - alpha); // jump-free backward-pass at edges
        if (nCols > 1) for (unsigned y = 0; y < nRows; y++) blurGaussian(_pixelsN + y * nCols, nCols, 1,     alpha, bwdInit, binomAmt);
        if (nRows > 1) for (unsigned x = 0; x < nCols; x++) blurGaussian(_pixelsN + x,         nRows, nCols, alpha, bwdInit, binomAmt);
      }
    }
    CRGBA *_pixelsO = topSegment.getPixels();
    bool zoomOrRotateO = false;
    if (segO) {
      zoomOrRotateO = segO->rotateSpeed != 8 || segO->zoomAmount != 8;
      _pixelsO = segO->getPixels();
      if (zoomOrRotateO || segO->blurAmount) {
        _pixelsO = new CRGBA[oCols * oRows];
        if (zoomOrRotateO) {
          if (segO->rotateSpeed != 8) {
            int angle = segO->_rotatedAngle;
            angle += (segO->rotateSpeed-8) * speedAdjust;
            while (angle < 0) angle += 3600;
            while (angle >= 3600) angle -= 3600;
            segO->_rotatedAngle = angle;
          } else {
            segO->_rotatedAngle = 0;
          }
          RotateAndZoom(segO->getPixels(), _pixelsO, oCols/2, oRows/2, oCols, oRows, segO->_rotatedAngle, segO->zoomAmount - 8, segO->zoomWrap, segO->zoomMirror);
        } else memcpy(_pixelsO, segO->getPixels(), oCols * oRows * sizeof(CRGBA));
        //if (segO->blurAmount) blur2D(_pixelsO, oCols, oRows, segO->blurAmount, segO->blurAmount);
        if (segO->blurAmount) {
          const uint8_t binomAmt = (segO->blurAmount >= 64) ? 255 : (uint8_t)((segO->blurAmount * 255U + 32U) >> 6); // binomial full strength at blurAmount = 64 (linear ramp)
          const uint8_t alpha = 255 - ((iirWeight * segO->blurAmount) >> 8); // alpha: controls strength of IIR
          const uint8_t bwdInit = ((255U - alpha) * 255U) / (510U - alpha); // jump-free backward-pass at edges
          if (oCols > 1) for (unsigned y = 0; y < oRows; y++) blurGaussian(_pixelsO + y * oCols, oCols, 1,     alpha, bwdInit, binomAmt);
          if (oRows > 1) for (unsigned x = 0; x < oCols; x++) blurGaussian(_pixelsO + x,         oRows, oCols, alpha, bwdInit, binomAmt);
        }
      }
    }

    // if we blend using "push" style we need to "shift" canvas to left/right/up/down
    int offsetX = 0;
    int offsetY = 0;
    switch (transitionStyle) {
      case TRANSITION_PUSH_LEFT:  offsetX = progInv  * nCols / 0xFFFFU; break;
      case TRANSITION_PUSH_RIGHT: offsetX = progress * nCols / 0xFFFFU; break;
      case TRANSITION_PUSH_UP:    offsetY = progInv  * nRows / 0xFFFFU; break;
      case TRANSITION_PUSH_DOWN:  offsetY = progress * nRows / 0xFFFFU; break;
    }

    // we only traverse new segment, not old one
    for (int r = 0; r < nRows; r++) for (int c = 0; c < nCols; c++) {
      int x = c;            // temporary coordinates (used for "push" transitions and grouping)
      int y = r;            // temporary coordinates (used for "push" transitions and grouping)
      CRGBA c_a(0,0,0,0);   // source pixel (transparent black)
      unsigned o = opacity; // source opacity/brightness

      // get destination pixel data
      if (transitionStyle == TRANSITION_FADE) {
        c_a = _pixelsN[x + y*nCols];
        if (segO && x < oCols && y < oRows &&
            (topSegment.mode != segO->mode || (segO->name != topSegment.name && segO->name && topSegment.name && strncmp(segO->name, topSegment.name, WLED_MAX_SEGNAME_LEN) != 0))
           ) {
          // we need to blend old segment using fade as pixels are not clipped
          CRGBA c_b = x < oCols && y < oRows ? _pixelsO[x + y*oCols] : BLACK;
          // workaround for global On/Off transition (prevent segment flashing with previous color)
          // (bri != briT) && !bri => from On to Off
          // (bri != briT) &&  bri => from Off to On
          if ((briOld == 0 || bri == 0)) {
            if (bri != briT && !bri) c_a.color32 = BLACK;
            if (bri != briT &&  bri) c_b.color32 = BLACK;
          }
          c_a.nblend(c_b, (uint16_t)progInv);
        }
      } else {
        // clipped pixels contain previous values (color, brightness, palette and segment's pixels if mode was changed)
        const bool clipped = topSegment.isPixelXYClipped(c, r);
        // if we have global brightness change (not On/Off change) we will ignore transition style and just fade brightness (see led.cpp)
        // what follows is workaround for On/Off transition (briOld == 0 || bri == 0)
        if (!((briOld == 0 || bri == 0) && !(clipped ^ (bool)bri))) {
          // select source pixel intelligently either from new segment (unclipped) or old segment (clipped) in a sigle pass
          CRGBA *_pixelsR;
          int vCols;              // old segment may have different grouping or spacing or mapping
          int vRows;              // old segment may have different grouping or spacing or mapping
          // if segment is in transition and pixel is clipped take old segment's pixel and opacity
          // for clipped pixels use old segment's opacity (allow segment on/off/brightness transitions)
          if (clipped && segO) {
            o = segO->on ? segO->opacity : 0; // old segment is never in transition (_t == nullptr) so no need for currentBri()
            //cct = segO->cct;    // TODO: CCT would require same treatement as opacity
            _pixelsR = _pixelsO;
            vCols = oCols;
            vRows = oRows;
          } else {
            _pixelsR = _pixelsN;
            vCols = nCols;
            vRows = nRows;
          }
          // if we blend using "push" style we need to "shift" canvas to left/right/up/down
          if ((transitionStyle & TRANSITION_PUSH_MASK)) {
            x = (x + vCols - offsetX) % vCols;
            y = (y + vRows - offsetY) % vRows;
          }
          // safety check needed as old and new segment may have different goruping/spacing/mapping
          if (x < vCols && y < vRows) c_a = _pixelsR[x + y*vCols];
        }
      }

      // map it into frame buffer
      x = c;  // restore coordinates if we were PUSHing
      y = r;
      if (topSegment.reverse  ) x = nCols - x - 1;
      if (topSegment.reverse_y) y = nRows - y - 1;
      if (topSegment.transpose) std::swap(x,y); // swap X & Y if segment transposed
      // c_a is lacking white channel, we will try to add it back for Solid/Static effect where it is most likely missing
      uint32_t ct = hasWhite ? c_a.color32 : c_a.color32 & 0xFFFFFF;
      o  = hasWhite ? o : (o * (c_a.a + 1)) >> 8; // combine segment opacity with pixel opacity (c_a.a is alpha channel)
      if (applyGamma) ct = NeoGammaWLEDMethod::Correct32(ct); // gamma32Func is nullGamma32() so we must use regular gamma function
      // expand pixel
      const unsigned groupLen = topSegment.groupLength();
      if (groupLen == 1) {
        setMirroredPixel(x, y, ct, o);
      } else {
        // handle grouping and spacing
        x *= groupLen; // expand to physical pixels
        y *= groupLen; // expand to physical pixels
        const int maxX = std::min(x + topSegment.grouping, width);
        const int maxY = std::min(y + topSegment.grouping, height);
        while (y < maxY) {
          int _x = x;
          while (_x < maxX) setMirroredPixel(_x++, y, ct, o);
          y++;
        }
      }
    }
    // clean up
    if (segO && (zoomOrRotateO || segO->blurAmount)) delete[] _pixelsO;
    if (zoomOrRotate || topSegment.blurAmount) delete[] _pixelsN;
  } else
#endif
  {
    const int nLen = topSegment.virtualLength();
    const int oLen = segO ? segO->virtualLength() : nLen;

    // TODO: CCT would require same treatement as opacity (but is rare and hence not yet implemented)
    const auto setMirroredPixel = [&](int i, uint32_t c, uint8_t o) {
      int indx = topSegment.start + i;
      // Apply mirroring
      if (topSegment.mirror) {
        unsigned indxM = topSegment.stop - i - 1;
        indxM += topSegment.offset; // offset/phase
        if (indxM >= topSegment.stop) indxM -= length; // wrap
        _pixels[indxM] = color_blend(_pixels[indxM], blend(c, _pixels[indxM]), o);
        if (_pixelCCT) _pixelCCT[indxM] = cct;
      }
      indx += topSegment.offset; // offset/phase
      if (indx >= topSegment.stop) indx -= length; // wrap
      _pixels[indx] = color_blend(_pixels[indx], blend(c, _pixels[indx]), o);
      if (_pixelCCT) _pixelCCT[indx] = cct;
    };

    CRGBA *_pixelsN = topSegment.getPixels();
    if (topSegment.blurAmount) {
      _pixelsN = new CRGBA[nLen];
      memcpy(_pixelsN, topSegment.getPixels(), nLen * sizeof(CRGBA));
      //blur1D(_pixelsN, nLen, topSegment.blurAmount);
      // blurAmount = [0,127] -> binomAmt = [0-63:0-251,>=64:255], alpha = [255,179], bwdInit = [0,58]
      const uint8_t binomAmt = (topSegment.blurAmount >= 64) ? 255 : ((topSegment.blurAmount * 255U + 32U) >> 6); // binomial full strength at blurAmount = 64 (linear ramp)
      const uint8_t alpha = 255U - ((iirWeight * topSegment.blurAmount) >> 8); // alpha: controls strength of IIR
      const uint8_t bwdInit = ((255U - alpha) * 255U) / (510U - alpha); // jump-free backward-pass at edges
      blurGaussian(_pixelsN, nLen, 1, alpha, bwdInit, binomAmt);
    }
    CRGBA *_pixelsO = topSegment.getPixels();
    if (segO && segO->blurAmount) {
      _pixelsO = new CRGBA[oLen];
      memcpy(_pixelsO, segO->getPixels(), oLen * sizeof(CRGBA));
      //blur1D(_pixelsO, oLen, segO->blurAmount);
      // blurAmount = [0,127] -> binomAmt = [0-63:0-251,>=64:255], alpha = [255,179], bwdInit = [0,58]
      const uint8_t binomAmt = (segO->blurAmount >= 64) ? 255 : ((segO->blurAmount * 255U + 32U) >> 6); // binomial full strength at blurAmount = 64 (linear ramp)
      const uint8_t alpha = 255U - ((iirWeight * segO->blurAmount) >> 8); // alpha: controls strength of IIR
      const uint8_t bwdInit = ((255U - alpha) * 255U) / (510U - alpha); // jump-free backward-pass at edges
      blurGaussian(_pixelsO, oLen, 1, alpha, bwdInit, binomAmt);
    }

    // if we blend using "push" style we need to "shift" canvas to left/right/
    int offsetI = 0;
    switch (transitionStyle) {
      case TRANSITION_PUSH_RIGHT: offsetI = progInv  * nLen / 0xFFFFU; break;
      case TRANSITION_PUSH_LEFT:  offsetI = progress * nLen / 0xFFFFU; break;
    }

    for (int k = 0; k < nLen; k++) {
      int i = k;            // temporary index (used for "push" transitions and grouping)
      CRGBA c_a(0,0,0,0);   // source pixel (transparent black)
      unsigned o = opacity; // source opacity/brightness

      // get destination pixel data
      if (transitionStyle == TRANSITION_FADE) {
        c_a = _pixelsN[i];
        if (segO && topSegment.mode != segO->mode && i < oLen) {
          // we need to blend old segment using fade as pixels are not clipped
          CRGBA c_b = _pixelsO[i];
          // workaround for global On/Off transition (prevent segment flashing with previous color)
          // (bri != briT) && !bri => from On to Off
          // (bri != briT) &&  bri => from Off to On
          if ((briOld == 0 || bri == 0)) {
            if (bri != briT && !bri) c_a.color32 = BLACK;
            if (bri != briT &&  bri) c_b.color32 = BLACK;
          }
          c_a.nblend(c_b, (uint16_t)progInv);
        }
      } else {
        // clipped pixels contain previous values (color, brightness, palette and segment's pixels if mode was changed)
        const bool clipped = topSegment.isPixelClipped(k);
        // if we have global brightness change (not On/Off change) we will ignore transition style and just fade brightness (see led.cpp)
        // what follows is a workaround for On/Off transition (briOld == 0 || bri == 0)
        if (!((briOld == 0 || bri == 0) && !(clipped ^ (bool)bri))) {
          // if segment is in transition and pixel is clipped take old segment's pixel and opacity
          const CRGBA *_pixelsR;
          int vLen;
          if (clipped && segO) {
            o = segO->on ? segO->opacity : 0; // old segment is never in transition (_t == nullptr) so no need for currentBri()
            //cct = segO->cct;  // TODO: CCT would require same treatement as opacity
            vLen = oLen;
            _pixelsR = _pixelsO;
          } else {
            vLen = nLen;
            _pixelsR = _pixelsN;
          }
          // if we blend using "push" style we need to "shift" source canvas to left or right
          if ((transitionStyle & TRANSITION_PUSH_MASK)) i = (i + vLen - offsetI) % vLen;
          // get clipped pixel from old segment or unclipped pixel from new segment
          if (i < vLen) c_a = _pixelsR[i];
        }
      }

      // map into frame buffer
      i = k; // restore index if we were PUSHing
      if (topSegment.reverse) i = nLen - i - 1; // is segment reversed?
      // expand pixel
      i *= topSegment.groupLength();
      // c_a is lacking white channel, we will try to add it back for Solid/Static effect where it is most likely missing
      uint32_t c = hasWhite ? c_a.color32 : c_a.color32 & 0xFFFFFF;
      o = hasWhite ? o : (o * (c_a.a + 1)) >> 8; // combine segment opacity with pixel opacity (c_a.a is alpha channel)
      // set all the pixels in the group
      const int maxI = std::min(i + topSegment.grouping, length); // make sure to not go beyond physical length
      if (applyGamma) c = NeoGammaWLEDMethod::Correct32(c); // gamma32Func is nullGama32() so we must use regular gamma function
      while (i < maxI) setMirroredPixel(i++, c, o);
    }
    // cleanup
    if (segO && segO->blurAmount) delete[] _pixelsO;
    if (topSegment.blurAmount) delete[] _pixelsN;
  }

  transitionStyle = orgTS;
  Segment::setClippingRect(0, 0);             // disable clipping for overlays
}

void WS2812FX::calcMilliAmpsAvg() {
  // apply PI control to milliAmpsAvg (amplifying by 10 for better precision)
  milliAmpsAvg = (milliAmpsAvg*10 + (BusManager::currentMilliamps()*10 - milliAmpsAvg*10) / FPS_CALC_AVG) / 10; // simple PI controller over FPS_CALC_AVG frames
}

void WS2812FX::show() {
  if (!_pixels || isUpdating()) return; // no pixels allocated, nothing to show or data is still being sent to LEDs

  unsigned long showNow = millis();
  size_t diff = showNow - _lastShow;

  bool bufferLess = false;
  for (const Segment &seg : _segments) if (seg.getPixels() == nullptr) { bufferLess = true; break; }

  size_t totalLen = getLengthTotal();
  #if defined(BOARD_HAS_PSRAM) && (defined(CONFIG_IDF_TARGET_ESP32S2)|| defined(CONFIG_IDF_TARGET_ESP32S3))
  preload_psram_buffer(_pixels, totalLen * sizeof(uint32_t));
  #endif
  // WARNING: as WLED doesn't handle CCT on pixel level but on Segment level instead
  // we need to keep track of each pixel's CCT when blending segments (if CCT is present)
  // and then set appropriate CCT from that pixel during paint (see below).
  uint8_t *pixelCCT = nullptr;
  if ((hasCCTBus() || correctWB) && !cctFromRgb)
    pixelCCT = static_cast<uint8_t*>(d_malloc(totalLen * sizeof(uint8_t))); // allocate CCT buffer if necessary
  if (pixelCCT) memset(pixelCCT, 127, totalLen); // set neutral (50:50) CCT

  // if we are in live mode we don't do segment blending unless useMainSegmentOnly is on or override is on
  if (realtimeMode == REALTIME_MODE_INACTIVE || useMainSegmentOnly || realtimeOverride) {
    // clear frame buffer (if not it will allow strange result if topmost segment doesn't use Top/Default blend mode)
    if (!bufferLess) for (size_t i = 0; i < totalLen; i++) _pixels[i] = BLACK; // memset(_pixels, 0, sizeof(uint32_t) * getLengthTotal());
    // blend all segments into (cleared) buffer
    for (Segment &seg : _segments) if (seg.getPixels() != nullptr && seg.isActive() && (seg.on || seg.isInTransition())) {
      blendSegment(seg, pixelCCT);              // blend segment's buffer into frame buffer
    }
  }

  // avoid race condition, capture _callback value
  show_callback callback = _callback;
  if (callback) callback(); // should call strip.setPixelColor

  // paint actuall pixels
  int oldCCT = Bus::getCCT(); // store original CCT value (since it is global)
  // when cctFromRgb is true we implicitly calculate WW and CW from RGB values (cct==-1)
  if (cctFromRgb) BusManager::setSegmentCCT(-1);
  for (size_t i = 0; i < totalLen; i++) {
    // when correctWB is true setSegmentCCT() will convert CCT into K with which we can then
    // correct/adjust RGB value according to desired CCT value, it will still affect actual WW/CW ratio
    if (pixelCCT) { // cctFromRgb already exluded at allocation
      if (i == 0 || pixelCCT[i-1] != pixelCCT[i]) BusManager::setSegmentCCT(pixelCCT[i], correctWB);
    }
    // WARNING: BusDigital::setPixelColor() will pre-calculate sum of all channels for per-output ABL
    // this means we cannot modify bus pixel values after this point and need to call BusManager::show() immediately after this loop
    BusManager::setPixelColor(getMappedPixelIndex(i), _pixels[i]); // gamma has been moved to BusManager to get around incorrect application before ABL kicks in
  }
  Bus::setCCT(oldCCT);  // restore old CCT for ABL adjustments

  d_free(pixelCCT);
  pixelCCT = nullptr;

  // some buses send asynchronously and this method will return before
  // all of the data has been sent.
  // See https://github.com/Makuna/NeoPixelBus/wiki/ESP32-NeoMethods#neoesp32rmt-methods
  BusManager::show();

  if (diff > 0) { // skip calculation if no time has passed
    int fpsCurr = (1000 << FPS_CALC_SHIFT) / diff; // fixed point math (shift left for better precision)
    _cumulativeFps += ((fpsCurr - (_cumulativeFps << FPS_CALC_SHIFT)) / FPS_CALC_AVG + ((1<<FPS_CALC_SHIFT)/FPS_CALC_AVG)) >> FPS_CALC_SHIFT; // simple PI controller over FPS_CALC_AVG frames
    calcMilliAmpsAvg();   // calculate average milliAmps for this frame
    _lastShow = showNow;
  }
}

// convert logical address to physical
uint16_t WS2812FX::getMappedPixelIndex(uint16_t index) const {
  if (index < customMappingSize && (realtimeMode == REALTIME_MODE_INACTIVE || realtimeRespectLedMaps)) index = customMappingTable[index];
  return index;
};

// reset all segments
void WS2812FX::restartRuntime() {
  suspend().waitForIt();
  for (Segment &seg : _segments) seg.markForReset().resetIfRequired();
  resume();
}

// start or stop transition for all segments
void WS2812FX::setTransitionMode(bool t) {
  suspend().waitForIt();
  for (Segment &seg : _segments) seg.startTransition(t ? _transitionDur : 0);
  resume();
}

// wait until frame is over (service() has finished or time for 2 frames have passed; yield() crashes on 8266)
// the latter may, in rare circumstances, lead to incorrectly assuming strip is done servicing but will not block
// other processing "indefinitely"
// rare circumstances are: setting FPS to high number (i.e. 120) and have very slow effect that will need more
// time than 2 * _frametime (1000/FPS) to draw content
void WS2812FX::waitForIt() {
  unsigned long maxWait = millis() + 2 * getFrameTime(); // see wled#4779
  while (isServicing() && maxWait > millis()) delay(1);
  #ifdef WLED_DEBUG_FX
  if (millis() >= maxWait) DEBUGFX_PRINTLN(F("Waited for strip to finish servicing."));
  #endif
};

void WS2812FX::setTargetFps(unsigned fps) {
  if (fps > 0 && fps <= 120) _targetFps = fps;
  _frametime = 1000 / _targetFps + (1000 % _targetFps > 0 ? 1 : 0); // "round" up for safety (as precision is lost due to integer math)
}

void WS2812FX::setCCT(uint16_t k) {
  for (Segment &seg : _segments) {
    if (seg.isActive() && seg.isSelected()) {
      seg.setCCT(k);
    }
  }
}

// direct=true either expects the caller to call show() themselves (realtime modes) or be ok waiting for the next frame for the change to apply
// direct=false immediately triggers an effect redraw
void WS2812FX::setBrightness(uint8_t b, bool direct) {
  if (gammaCorrectBri) b = gamma8(b);
  if (_brightness == b) return;
  _brightness = b;
  BusManager::setBrightness(b);
  if (!direct) {
    if (millis() - _lastShow > MIN_SHOW_DELAY) trigger(); //apply brightness change immediately if no refresh soon
  }
}

struct SegmentUpdate {
  uint8_t  id;      // segment id
  Segment::Parameters p;
  SegmentUpdate(uint8_t i, Segment::Parameters &par) : id(i), p(std::move(par)) { DEBUGFX_PRINTF_P(PSTR("Created segment %d parameters.\n"), (int)id); }
  #ifdef WLED_DEBUG_FX
  ~SegmentUpdate() { DEBUGFX_PRINTF_P(PSTR("Destroyed segment %d parameters.\n"), (int)id); }
  #endif
};
static std::forward_list<SegmentUpdate> segUpdates;

void WS2812FX::addSegmentUpdate(uint8_t id, Segment::Parameters &par) {
  if (id >= _segments.size()) return; // invalid segment id
  segUpdates.emplace_front(id, par);
  //DEBUGFX_PRINTF_P(PSTR("Stored segment %d parameters (%u).\n"), (int)id, segUpdates.size());
}

void WS2812FX::applySegmentUpdates() {
  if (isServicing() || segUpdates.empty()) return; // nothing to update or wait for service() to finish
  DEBUGFX_PRINTLN(F("Applying segment parameters."));
  // change order of parameters if desired
  segUpdates.reverse(); // since members were added "in front"
  //segUpdates.sort([](const SegmentUpdate &t1, const SegmentUpdate &t2) { return t1.id < t2.id; }); // sort them in increasing order by id
  for (const auto &upd: segUpdates) {
    DEBUGFX_PRINTF_P(PSTR("- Segment %d.\n"), (int)upd.id);
    if (upd.id >= _segments.size()) continue; // invalid segment id
    Segment &seg = _segments[upd.id];
    seg.apply(upd.p);
    if (seg.stop == 0) {
      if (upd.id == getMainSegmentId()) setMainSegmentId(getFirstSelectedSegId());
    }
  }
  stateChanged = true;
  segUpdates.clear();         // clear updates for next time
  interfaceUpdateCallMode = CALL_MODE_WS_SEND; // schedule WS update (to inform UI)
}

uint8_t WS2812FX::getActiveSegsLightCapabilities(bool selectedOnly) const {
  uint8_t totalLC = 0;
  for (const Segment &seg : _segments) {
    if (seg.isActive() && (!selectedOnly || seg.isSelected())) totalLC |= seg.getLightCapabilities();
  }
  return totalLC;
}

uint8_t WS2812FX::getFirstSelectedSegId() const {
  size_t i = 0;
  for (const Segment &seg : _segments) {
    if (seg.isActive() && seg.isSelected()) return i;
    i++;
  }
  // if none selected, use the main segment
  return getMainSegmentId();
}

void WS2812FX::setMainSegmentId(unsigned n) {
  _mainSegment = getLastActiveSegmentId();
  if (n < _segments.size() && _segments[n].isActive()) {  // only set if segment is active
    _mainSegment = n;
  }
  return;
}

uint8_t WS2812FX::getLastActiveSegmentId() const {
  for (size_t i = _segments.size() -1; i > 0; i--) {
    if (_segments[i].isActive()) return i;
  }
  return 0;
}

uint8_t WS2812FX::getActiveSegmentsNum() const {
  unsigned c = 0;
  for (const Segment &seg : _segments) if (seg.isActive()) c++;
  return c;
}

uint16_t WS2812FX::getLengthTotal() const {
  unsigned len = Segment::maxWidth * Segment::maxHeight; // will be _length for 1D (see finalizeInit()) but should cover whole matrix for 2D
  if (isMatrix && _length > len) len = _length; // for 2D with trailing strip
  return len;
}

uint16_t WS2812FX::getLengthPhysical() const {
  return BusManager::getTotalLength(true);
}

void WS2812FX::purgeSegments() {
  // remove all inactive segments (from the back)
  int deleted = 0;
  if (_segments.size() <= 1) return;
  for (size_t i = _segments.size()-1; i > 0; i--)
    if (_segments[i].stop == 0) {
      deleted++;
      _segments.erase(_segments.begin() + i);
    }
  if (deleted) {
    _segments.shrink_to_fit();
    setMainSegmentId(0);
  }
}

Segment& WS2812FX::getSegment(unsigned id) {
  return _segments[id >= _segments.size() ? getMainSegmentId() : id]; // vectors
}

// WARNING: resetSegments(), makeAutoSegments() and fixInvalidSegments() must not be called while
// strip is being serviced (strip.service()), you must call suspend prior if changing segments outside
// loop() context
void WS2812FX::resetSegments() {
  if (isServicing()) return;
  _segments.clear();          // destructs all Segment as part of clearing (including transitions)
  _segments.emplace_back(0, isMatrix ? Segment::maxWidth : _length, 0, isMatrix ? Segment::maxHeight : 1);
  _segments.shrink_to_fit();  // just in case ...
  _mainSegment = 0;
}

void WS2812FX::makeAutoSegments(bool forceReset) {
  if (isServicing()) return;

  // restart runtime so that every effect starts from beginning
  //for (Segment &seg : _segments) seg.markForReset().resetIfRequired();

  if (autoSegments) { //make one segment per bus
    unsigned segStarts[MAX_NUM_SEGMENTS] = {0};
    unsigned segStops [MAX_NUM_SEGMENTS] = {0};
    size_t s = 0;

    #ifndef WLED_DISABLE_2D
    // 2D segment is the 1st one using entire matrix
    if (isMatrix) {
      segStarts[0] = 0;
      segStops[0]  = Segment::maxWidth*Segment::maxHeight;
      s++;
    }
    #endif

    for (size_t i = s; i < BusManager::getNumBusses(); i++) {
      const Bus *bus = BusManager::getBus(i);
      if (!bus || !bus->isOk()) break;

      segStarts[s] = bus->getStart();
      segStops[s]  = segStarts[s] + bus->getLength();

      #ifndef WLED_DISABLE_2D
      if (isMatrix && segStops[s] <= Segment::maxWidth*Segment::maxHeight) continue; // ignore buses comprising matrix
      if (isMatrix && segStarts[s] < Segment::maxWidth*Segment::maxHeight) segStarts[s] = Segment::maxWidth*Segment::maxHeight;
      #endif

      //check for overlap with previous segments
      for (size_t j = 0; j < s; j++) {
        if (segStops[j] > segStarts[s] && segStarts[j] < segStops[s]) {
          //segments overlap, merge
          segStarts[j] = min(segStarts[s],segStarts[j]);
          segStops [j] = max(segStops [s],segStops [j]); segStops[s] = 0;
          s--;
        }
      }
      s++;
    }

    _segments.clear();    // calls destructor for each segment (which will also destroy transition)
    _segments.reserve(s); // prevent reallocations
    // there is always at least one segment (but we need to differentiate between 1D and 2D)
    #ifndef WLED_DISABLE_2D
    if (isMatrix)
      _segments.emplace_back(0, Segment::maxWidth, 0, Segment::maxHeight);
    else
    #endif
      _segments.emplace_back(segStarts[0], segStops[0]);
    for (size_t i = 1; i < s; i++) {
      _segments.emplace_back(segStarts[i], segStops[i]);
    }
    DEBUGFX_PRINTF_P(PSTR("%d auto segments created.\n"), _segments.size());

  } else {

    if (forceReset || getSegmentsNum() == 0) resetSegments();
    //expand the main seg to the entire length, but only if there are no other segments, or reset is forced
    else if (getActiveSegmentsNum() == 1) {
      size_t i = getLastActiveSegmentId();
      #ifndef WLED_DISABLE_2D
      _segments[i].setGeometry(0, Segment::maxWidth, 1, 0, 0, 0, Segment::maxHeight);
      #else
      _segments[i].setGeometry(0, _length);
      #endif
    }
  }
  _mainSegment = 0;

  fixInvalidSegments();
}

void WS2812FX::fixInvalidSegments() {
  if (isServicing()) return;
  //make sure no segment is longer than total (sanity check)
  for (size_t i = getSegmentsNum()-1; i > 0; i--) {
    if (isMatrix) {
    #ifndef WLED_DISABLE_2D
      uint16_t stop = _segments[i].stop, stopY = _segments[i].stopY; // save old values for comparison
      if (_segments[i].start >= Segment::maxWidth * Segment::maxHeight) {
        // 1D segment at the end of matrix
        if (_segments[i].start >= _length || _segments[i].startY > 0 || _segments[i].stopY > 1) { _segments.erase(_segments.begin()+i); continue; }
        if (_segments[i].stop  >  _length) { _segments[i].stop = _length; _segments[i].reallocatePixelBuffer(); }
        continue;
      }
      if (_segments[i].start >= Segment::maxWidth || _segments[i].startY >= Segment::maxHeight) { _segments.erase(_segments.begin()+i); continue; }
      if (_segments[i].stop  >  Segment::maxWidth)  _segments[i].stop  = Segment::maxWidth;
      if (_segments[i].stopY >  Segment::maxHeight) _segments[i].stopY = Segment::maxHeight;
      if (stop != _segments[i].stop || stopY != _segments[i].stopY) _segments[i].reallocatePixelBuffer();
    #endif
    } else {
      if (_segments[i].start >= _length) { _segments.erase(_segments.begin()+i); continue; }
      if (_segments[i].stop  >  _length) { _segments[i].stop = _length; _segments[i].reallocatePixelBuffer(); }
    }
  }
  // if any segments were deleted free memory
  purgeSegments();
  // this is always called as the last step after finalizeInit(), update covered bus types
  for (const Segment &seg : _segments)
    seg.refreshLightCapabilities();
}

//true if all segments align with a bus, or if a segment covers the total length
//irrelevant in 2D set-up
bool WS2812FX::checkSegmentAlignment() const {
  bool aligned = false;
  for (const Segment &seg : _segments) {
    for (unsigned b = 0; b<BusManager::getNumBusses(); b++) {
      const Bus *bus = BusManager::getBus(b);
      if (!bus || !bus->isOk()) break;
      if (seg.start == bus->getStart() && seg.stop == bus->getStart() + bus->getLength()) aligned = true;
    }
    if (seg.start == 0 && seg.stop == _length) aligned = true;
    if (!aligned) return false;
  }
  return true;
}

// used by analog clock overlay
void WS2812FX::setRange(uint16_t i, uint16_t i2, uint32_t col) {
  if (i2 < i) std::swap(i,i2);
  for (unsigned x = i; x <= i2; x++) setPixelColor(x, col);
}

#ifdef WLED_DEBUG_FX
void WS2812FX::printSize() {
  size_t size = 0;
  for (const Segment &seg : _segments) size += seg.getSize();
  DEBUGFX_PRINTF_P(PSTR("Segments: %d -> %u/%dB\n"), _segments.size(), size, Segment::getUsedSegmentData());
  for (const Segment &seg : _segments) DEBUGFX_PRINTF_P(PSTR("  Seg: %d,%d [A=%d, 2D=%d, RGB=%d, W=%d, CCT=%d]\n"), seg.width(), seg.height(), seg.isActive(), seg.is2D(), seg.hasRGB(), seg.hasWhite(), seg.isCCT());
  DEBUGFX_PRINTF_P(PSTR("Effects: %u Custom: %u [%uB]\n"), (unsigned)(getModeCount()-1), _mode.size(), (_mode.capacity()*sizeof(mode_data_t)));
  DEBUGFX_PRINTF_P(PSTR("Map: %d*%d=%uB\n"), sizeof(uint16_t), (int)customMappingSize, customMappingSize*sizeof(uint16_t));
}
#endif

// load custom mapping table from JSON file (called from finalizeInit() or deserializeState())
// if this is a matrix set-up and default ledmap.json file does not exist, create mapping table using setUpMatrix() from panel information
// WARNING: loading 2D ledmap may change "strip" geometry (length) so it may require rebuilding of pixels array (done externally)
bool WS2812FX::deserializeMap(unsigned n) {
  char fileName[32];
  strcpy_P(fileName, PSTR("/ledmap"));
  if (n) sprintf(fileName +7, "%d", n);
  strcat_P(fileName, PSTR(".json"));
  bool isFile = WLED_FS.exists(fileName);

  customMappingSize = 0; // prevent use of mapping if anything goes wrong
  d_free(customMappingTable);
  customMappingTable = nullptr;
  currentLedmap = 0;
  if (!isMatrix && Segment::maxHeight != 1) {
    // reset max segment dimensions (force 1D)
    Segment::maxWidth = _length;
    Segment::maxHeight = 1;
  }

  if (n == 0 || isFile) interfaceUpdateCallMode = CALL_MODE_WS_SEND; // schedule WS update (to inform UI)

  if (!isFile) {
    #ifndef WLED_DISABLE_2D
    if (n==0 && isMatrix) {
      // 2D panel support creates its own ledmap (on the fly) if a ledmap.json does not exist
      return setUpMatrix();
    }
    #endif
    return false;
  }

  // before accessing file system wait for buses to become idle
  BusManager::waitForIdle();

  File f = WLED_FS.open(fileName, "r");
  if (!f) {
    DEBUG_PRINTF_P(PSTR("ledmap %s failed to open.\n"), fileName);
    return false;
  }

  #ifndef WLED_DISABLE_2D
  if (n == 0) {
    StaticJsonDocument<64> filter;
    StaticJsonDocument<256> doc;
    filter[F("width")]  = true;
    filter[F("height")] = true;
    ReadBufferingStream bufferedFile(f, 256);
    if (deserializeJson(doc, bufferedFile, DeserializationOption::Filter(filter)) == DeserializationError::Ok) {
      // if we are loading default ledmap (at boot) set matrix width and height from the ledmap (compatible with WLED MM ledmaps)
      JsonObject root = doc.as<JsonObject>();
      if (!root[F("width")].isNull() || !root[F("height")].isNull()) {
        Segment::maxWidth  = min(max(root[F("width")].as<int>(), 1), 255);
        Segment::maxHeight = min(max(root[F("height")].as<int>(), 1), 255);
        isMatrix = true;
        DEBUG_PRINTF_P(PSTR("2D Ledmap: %d,%d\n"), (int)Segment::maxWidth, (int)Segment::maxHeight);
      } else {
        isMatrix = false;
        DEBUG_PRINTLN(F("Not a 2D ledmap."));
      }
    }
  }
  #endif

  f.seek(0);
  // look for "map":[ (which may include spaces/newlines in between tokens)
  if (!f.find("\"map\"") || !f.find(':') || !f.find('[')) { // stops after the "map":[
    DEBUG_PRINTF_P(PSTR("ERROR Invalid ledmap in %s: no map found\n"), fileName);
    f.close();
    return false;
  }

  customMappingTable = static_cast<uint16_t*>(allocate_buffer(sizeof(uint16_t)*getLengthTotal(), BFRALLOC_PREFER_PSRAM));
  if (customMappingTable) {
    DEBUG_PRINTF_P(PSTR("ledmap allocated: %uB @ %p\n"), sizeof(uint16_t)*getLengthTotal(), customMappingTable);
    // initialize mapping table with invalid entries (2D part)
    size_t minMappingSize = min(Segment::maxWidth * Segment::maxHeight, (int)getLengthTotal());
    for (size_t i = 0; i < minMappingSize; i++) customMappingTable[i] = isMatrix ? 0xFFFF : i;
    // pre-fill with direct mapping (1D part)
    for (size_t i = minMappingSize; i < getLengthTotal(); i++) customMappingTable[i] = i;

    char strRead[32]; // should be enough for "regular" coordinate; i.e. "[ 255 , 255 ]" including some extra whitespace
    #ifndef WLED_DISABLE_2D
    size_t arrPos = f.position();  // remember position after "map":[

    #ifdef WLED_DEBUG
    // count ledmap entries (treat sparse ledmaps as well; each subarray [x,y] counts as one entry)
    // NOTE: currently unnecessary (but useful for debugging)
    char token[32]; strcpy_P(token, PSTR(" \n\r\t,[]-0123456789")); // parsing tokens
    size_t entries = 0;
    size_t in = 0;  // subarray depth
    while (f.available()) {
      char c = f.read();
      if (strchr(token, c) == nullptr) break; // invalid character, stop
      if (c == '[') in++;                     // enter inner array
      if (c == ']') {
        if (in > 0) in--;                     // exit inner array
        else { entries++; break; }            // we reached the end of outer array
      }
      if (c == ',' && in == 0) entries++;     // only count outer entries
    }
    DEBUG_PRINTF_P(PSTR("Verified %u ledmap entries (%u strip size).\n"), (unsigned)entries, (unsigned)getLengthTotal());
    f.seek(arrPos);             // go back to beginning of array
    #endif

    bool read2D = f.find('[');  // we found the beginning of the first 2D entry "map":[[x,y],...
    f.seek(arrPos);             // go back to beginning of array
    if (isMatrix && read2D) {
      auto XY = [](unsigned x, unsigned y) { return (y * Segment::maxWidth) + x; };
      int index = 0;
      while (f.available()) {
        size_t i = f.readBytesUntil(']', strRead, sizeof(strRead)-1);
        if (i < sizeof(strRead)-1) {
          strRead[i] = ']'; // append closing bracket
          strRead[i+1] = 0; // terminate string
        } else break;       // something is wrong
        // process nested array as XY coordinate of a pixel with currently running index
        // we can do it the hard way by manually parsing "[","," and "]" and numbers in between but ArduinoJson makes it easy and we'll borrow its parser
        StaticJsonDocument<64> arrCoord;
        DeserializationError err = deserializeJson(arrCoord, strRead);  // strRead is supposed to contain "[xxx,yyy]" with spaces allowed
        if (err == DeserializationError::Ok) {
          JsonArray entry = arrCoord.as<JsonArray>();
          unsigned x = max(min(entry[0].as<int>(), Segment::maxWidth-1), 0);  // constrain to valid range (disallow negative values)
          unsigned y = max(min(entry[1].as<int>(), Segment::maxHeight-1), 0); // constrain to valid range (disallow negative values)
          #ifdef WLED_DEBUG
          // remove whitespace from buffer for cleaner debug output
          char *p = strRead;
          for (i=0; *p && i < sizeof(strRead); p++) if (!(*p == ' ' || *p == '\n' || *p == '\r' || *p =='\t')) strRead[i++] = *p;
          strRead[i] = 0;
          #endif
          DEBUG_PRINTF_P(PSTR("%d -> [%u,%u] (%s)\n"), index, x, y, strRead);
          customMappingTable[XY(x,y)] = index;
        } else {
          DEBUG_PRINTF_P(PSTR("ERROR Invalid XY coordinate in %s: %s\n"), fileName, strRead);
          int pos = strtol(strRead, nullptr, 10);
          if (pos < 0 || pos > MAX_LEDS) pos = 0xFFFF;
          customMappingTable[index] = pos; // fallback to direct mapping
        }
        index++;      // always increase index for 2D entries
        if (index >= getLengthTotal()) break;
        f.find(',');  // skip to next entry
      }
    } else
    #endif
    while (f.available() && customMappingSize < getLengthTotal()) { // f.position() < f.size() - 1
      size_t i = f.readBytesUntil(',', strRead, sizeof(strRead)-1);
      strRead[i] = '\0';
      int index = strtol(strRead, nullptr, 10);
      if (index < 0 || index > MAX_LEDS) index = 0xFFFF;
      customMappingTable[customMappingSize++] = index;
      if (i == sizeof(strRead)-1 || strchr(strRead, ']') != nullptr) break; // end of array or invalid entry (>31 characters between two commas)
    }
    currentLedmap = n;
    f.close();

    customMappingSize = max(minMappingSize, (size_t)getLengthTotal());

    #ifdef WLED_DEBUG
    DEBUG_PRINT(F("Loaded ledmap:"));
    for (unsigned i = 0; i < customMappingSize; i++) {
      DEBUG_PRINTF_P(PSTR("%c%4d,"), i%Segment::maxWidth ? ' ' : '\n', (int)(int16_t)customMappingTable[i]);
    }
    DEBUG_PRINTLN();
    #endif
  } else {
    DEBUG_PRINTLN(F("ERROR LED map allocation error."));
  }

  return (customMappingSize > 0);
}


const char JSON_mode_names[] PROGMEM = R"=====(["FX names moved"])=====";
const char JSON_palette_names[] PROGMEM = R"=====([
"Default","* Random Cycle","* Color 1","* Colors 1&2","* Color Gradient","* Colors Only","Party","Cloud","Lava","Ocean",
"Forest","Rainbow","Rainbow Bands","Sunset","Rivendell","Breeze","Red & Blue","Yellowout","Analogous","Splash",
"Pastel","Sunset 2","Beach","Vintage","Departure","Landscape","Beech","Sherbet","Hult","Hult 64",
"Drywet","Jul","Grintage","Rewhi","Tertiary","Fire","Icefire","Cyane","Light Pink","Autumn",
"Magenta","Magred","Yelmag","Yelblu","Orange & Teal","Tiamat","April Night","Orangery","C9","Sakura",
"Aurora","Atlantica","C9 2","C9 New","Temperature","Aurora 2","Retro Clown","Candy","Toxy Reaf","Fairy Reaf",
"Semi Blue","Pink Candy","Red Reaf","Aqua Flash","Yelblu Hot","Lite Light","Red Flash","Blink Red","Red Shift","Red Tide",
"Candy2","Traffic Light"
])=====";
