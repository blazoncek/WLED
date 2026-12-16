#include "wled.h"

#ifdef WLED_DEBUG_HOST

size_t NetworkDebugPrinter::write(uint8_t c) {
  write(&c, 1);
}

size_t NetworkDebugPrinter::write(const uint8_t *buf, size_t size) {
  if (!WLED_CONNECTED || buf == nullptr || !netDebugEnabled) return 0;

  if (debugPrintHostIP == (uint32_t)0) debugPrintHostIP = resolveHostname(netDebugPrintHost);
  if (debugPrintHostIP == (uint32_t)0) return 0;

  return sendUDPPacket(debugUdp, debugPrintHostIP, netDebugPrintPort, buf, size);
}

NetworkDebugPrinter NetDebug;

#endif
