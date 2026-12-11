#pragma once

struct RxCommands {
  // Replay these control bytes before reading UART at the restored clock.
  uint8_t bytes[96];
  uint8_t used;
  uint8_t consumed;

#if !LIVE_RX_MPX3
  bool applyLiveBlend() const {
    if (used < 6 || bytes[0] != 'B' || bytes[1] != 'L' || bytes[2] != 'E' ||
        bytes[3] != 'N' || bytes[4] != 'D') return false;
    unsigned at = 5;
    if (bytes[at] != ' ' && bytes[at] != '\t') return bytes[at] == '\n' || bytes[at] == '\r';
    while (at < used && (bytes[at] == ' ' || bytes[at] == '\t')) ++at;
    if (at == used || bytes[at] < '0' || bytes[at] > '9') return true;
    unsigned percent = 0;
    while (at < used && bytes[at] >= '0' && bytes[at] <= '9') {
      percent = percent * 10u + (bytes[at++] - '0');
      if (percent > 100) return true;
    }
    while (at < used && (bytes[at] == ' ' || bytes[at] == '\t' || bytes[at] == '\r')) ++at;
    if (at + 1 == used && bytes[at] == '\n') pcmReceiver.setBlend(int(percent));
    return true;
  }
#endif

  bool poll() {
    uint8_t byte;
    if (!LivePlatform::readUart(byte)) return false;
    if (!used && (byte == '\n' || byte == '\r')) return false;
    if (used < sizeof(bytes)) bytes[used++] = byte;
#if !LIVE_RX_MPX3
    if (byte == '\n' && applyLiveBlend()) {
      used = 0;
      return false;
    }
#endif
    return byte == '\n' || used == sizeof(bytes);
  }

  void collectTail(uint32_t clockHz) {
    const uint32_t start = cycles();
    uint32_t lastByte = start;
    while (used < sizeof(bytes) && cycles() - lastByte < clockHz / 10000 &&
           cycles() - start < clockHz / 1000) {
      uint8_t byte;
      if (LivePlatform::readUart(byte)) {
        bytes[used++] = byte;
        lastByte = cycles();
      }
    }
  }

  bool pop(uint8_t& byte) {
    if (consumed == used) return false;
    byte = bytes[consumed++];
    if (consumed == used) consumed = used = 0;
    return true;
  }
};

static RxCommands pcmRxCommands;
