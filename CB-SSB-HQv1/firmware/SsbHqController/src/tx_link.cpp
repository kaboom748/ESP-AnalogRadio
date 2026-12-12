#include <Arduino.h>
#include <esp8266_peri.h>
#include "ssb_tx_ingest.h"
#include "ssb_wire.h"
#include "tx_link.h"

namespace TxLink {
namespace {

constexpr unsigned ChipSelect = 5;
constexpr uint32_t CsMask = 1u << ChipSelect;
constexpr uint32_t CyclesPerUs = 160;
constexpr unsigned WriteBytes = 2 + SsbWire::PacketSize;
constexpr unsigned WriteWords = (WriteBytes + 3) / 4;
constexpr unsigned StatusBytes = 5;
static_assert(WriteWords <= 16, "HSPI master buffer capacity");
constexpr unsigned QueueSize = 256;
constexpr unsigned HostWindow = 16;
constexpr unsigned HostSampleRate = 36000;
constexpr unsigned HostFrameSamples = 108;
constexpr unsigned HostPayloadBytes = 3 * (HostFrameSamples / 2);
constexpr unsigned RadioSamplesPerFrame = HostFrameSamples;
static_assert(SsbWire::AudioSampleRate == HostSampleRate, "The PCM render path is one sample per radio record");
constexpr unsigned CreditStep = 4;
constexpr uint32_t CreditRepeatCycles = 25000UL * CyclesPerUs;
constexpr uint32_t StaleHostCycles = 250000UL * CyclesPerUs;
constexpr uint32_t SpiBusyCycles = 300UL * CyclesPerUs;
constexpr uint32_t SpiStatusExpiry = 14000UL * CyclesPerUs;
constexpr uint32_t ControlExpiry = 700000UL * CyclesPerUs;
constexpr uint32_t ActiveWriteGuardUs = 45;
constexpr uint32_t ActiveStatusGuardUs = 7;
constexpr uint32_t ActiveStatusPollUs = 32;
constexpr uint32_t FilterBudgetCycles = 870;
constexpr uint32_t PolarBudgetCycles = 335;
constexpr uint32_t RenderGuardCycles = 40;
constexpr uint32_t UartErrors = (1u << UIOF) | (1u << UIFR) | (1u << UIPE);
constexpr uint32_t ClockDivider = 10;  // 8 MHz on the 80 MHz APB.
constexpr uint32_t SpiClock = ((ClockDivider - 1u) << 12) |
                              ((ClockDivider / 2u - 1u) << 6) | (ClockDivider - 1u);

enum class Phase : uint8_t { Poll, Reading, Write, Writing, Finished };
enum class Reason : uint8_t {
  None, Cancelled, HostFrame, HostUart, Credit, HostTimeout, SpiStart, SpiStatus,
  SpiAck, SpiDeadline, SpiBusy, Radio
};
enum class HostPart : uint8_t { Marker, Index, Audio, Stop, Abort };

uint32_t samples[QueueSize];
uint32_t head, tail;
uint8_t hostFrames[HostWindow][HostPayloadBytes];
uint8_t* hostDestination;
uint32_t hostFramesReceived, hostFramesRead, hostSampleIndex, nextSampleIndex;
uint32_t ackedFrames;
RenderTimes renderTiming;
LinkStats linkTiming;
uint32_t audioPreparedAt;
bool polarPending;
uint16_t hostOffset, renderPosition;
uint8_t ackedRemainder;
int16_t renderNext;
HostPart hostPart;
uint32_t packet[WriteWords];
uint32_t readyAt, deadline, lastHost, lastAck, earliestWrite, wireDeadline;
uint32_t nextPoll, lastStatusRead, nextReport, nextCreditReport, creditTotal;
uint32_t candidateFaultStatus, candidateFaultSince;
uint16_t sequence, requestedSequence;
uint16_t crcTable[256];
uint8_t textHead, textTail;
uint8_t peerFree, peerState, sideband, apwr, session, pending, pendingSamples;
Phase phase;
Reason failure;
bool headerValid, ready, lastHostFrame, closing, remittingAbort;
bool reportPending, reportLocked;
int32_t correctionMilliHz, reportError, pendingTrim, acceptedTrim;
char text[80];

inline __attribute__((always_inline)) bool due(uint32_t now, uint32_t time) {
  return static_cast<int32_t>(now - time) >= 0;
}

inline __attribute__((always_inline)) void barrier() {
  asm volatile("memw" ::: "memory");
}

inline __attribute__((always_inline)) void beginTransfer(unsigned bytes, uint32_t now) {
  const uint32_t lastBit = bytes * 8u - 1u;
  SPI1U1 = (lastBit << SPILMOSI) | (lastBit << SPILMISO);
  GPOC = CsMask;
  barrier();
  SPI1CMD = SPIBUSY;
  wireDeadline = now + SpiBusyCycles;
}

inline __attribute__((always_inline)) void deselect() {
  GPOS = CsMask;
  barrier();
}

inline __attribute__((always_inline)) void append(char c) {
  text[textHead++] = c;
}

void IRAM_ATTR unsignedNumber(uint32_t magnitude) {
  char digits[10];
  unsigned count = 0;
  do {
    digits[count++] = static_cast<char>('0' + magnitude % 10u);
    magnitude /= 10u;
  } while (magnitude);
  while (count) append(digits[--count]);
}

void IRAM_ATTR number(int32_t value) {
  const uint32_t bits = static_cast<uint32_t>(value);
  if (value < 0) append('-');
  unsignedNumber(value < 0 ? 0u - bits : bits);
}

void IRAM_ATTR pumpText(uint32_t now) {
  if (textHead == textTail) {
    textHead = textTail = 0;
    const bool streaming = ready && !lastHostFrame && !closing;
    const uint32_t availableCredit = ackedFrames + HostWindow;
    const uint32_t advance = availableCredit - creditTotal;
    const bool grant = advance >= CreditStep ||
        (advance && creditTotal - hostFramesReceived <= CreditStep);
    if (streaming && (grant || due(now, nextCreditReport))) {
      creditTotal = availableCredit;
      append('O'); append('K'); append(' '); append('P'); append('C'); append('M'); append(' ');
      append('C'); append('R'); append('E'); append('D'); append('I'); append('T'); append(' ');
      unsignedNumber(creditTotal);
      append('\n');
      nextCreditReport = now + CreditRepeatCycles;
    } else if (ready && reportPending && due(now, nextReport) && !closing) {
      append('F'); append('R'); append('E'); append('Q'); append(' ');
      number(reportError);
      append(' ');
      number(acceptedTrim);
      append(' ');
      append(reportLocked ? '1' : '0');
      append('\n');
      reportPending = false;
      nextReport = now + 250000UL * CyclesPerUs;
    }
  }
  if (textTail == textHead) return;
  if (((USS(0) >> USTXC) & 0xffu) < 120) {
    USF(0) = text[textTail++];
    if (textTail < textHead) USF(0) = text[textTail++];
  }
}

inline __attribute__((always_inline)) uint16_t updateCrc(uint16_t crc, uint8_t value) {
  return (crc << 8) ^ crcTable[(crc >> 8) ^ value];
}

void IRAM_ATTR fail(Reason reason) {
  if (failure == Reason::None) {
    failure = reason;
    linkTiming.faultPacket = pending;
  }
  if (!closing || (phase != Phase::Writing && phase != Phase::Reading)) {
    pending = 0;
    remittingAbort = false;
  }
  closing = true;
}

void IRAM_ATTR consumeHost(uint8_t value, uint32_t now) {
  lastHost = now;
  switch (hostPart) {
    case HostPart::Marker:
      if (!hostOffset && value == 'A') {
        hostPart = HostPart::Abort;
      } else if (lastHostFrame) {
        return;
      } else if (!hostOffset && value == 'S') {
        hostPart = HostPart::Stop;
      } else if (value != static_cast<uint8_t>(0x544d4350u >> (hostOffset * 8u))) {
        fail(Reason::HostFrame);
      } else if (++hostOffset == 4) {
        if (hostFramesReceived == creditTotal || hostFramesReceived - hostFramesRead >= HostWindow) {
          fail(Reason::Credit);
          return;
        }
        hostDestination = hostFrames[hostFramesReceived & (HostWindow - 1u)];
        hostSampleIndex = 0;
        hostOffset = 0;
        hostPart = HostPart::Index;
      }
      return;
    case HostPart::Index:
      hostSampleIndex |= uint32_t(value) << (hostOffset * 8u);
      if (++hostOffset == 4) {
        if (hostSampleIndex != nextSampleIndex) {
          fail(Reason::HostFrame);
          return;
        }
        hostOffset = 0;
        hostPart = HostPart::Audio;
      }
      return;
    case HostPart::Audio:
      hostDestination[hostOffset++] = value;
      if (hostOffset == HostPayloadBytes) {
        ++hostFramesReceived;
        nextSampleIndex += HostFrameSamples;
        hostOffset = 0;
        hostPart = HostPart::Marker;
      }
      return;
    case HostPart::Stop:
    case HostPart::Abort: {
      const bool abort = hostPart == HostPart::Abort;
      const unsigned count = abort ? 4u : 3u;
      const uint32_t command = abort ? 0x54524f42u : 0x00504f54u;
      if (hostOffset == count) {
        if (value == '\r') return;
        if (value == '\n') {
          if (abort) fail(Reason::Cancelled);
          else lastHostFrame = true;
          hostOffset = 0;
          hostPart = HostPart::Marker;
          return;
        }
      } else if (value == static_cast<uint8_t>(command >> (hostOffset * 8u))) {
        ++hostOffset;
        return;
      }
      fail(Reason::HostFrame);
      return;
    }
  }
}

void IRAM_ATTR prepare(uint8_t kind, unsigned count, uint32_t now) {
  for (uint32_t& word : packet) word = 0;
  uint8_t* bytes = reinterpret_cast<uint8_t*>(packet);
  bytes[0] = SsbWire::WriteBuffer;
  uint8_t* data = bytes + 2;
  data[0] = SsbWire::Magic;
  data[1] = kind;
  SsbWire::writeU16(data + 2, sequence);
  SsbWire::writeI32(data + 4, correctionMilliHz);
  data[SsbWire::CountOffset] = count;
  data[SsbWire::SessionOffset] = session;
  if (kind == SsbWire::Start) {
    data[8] = sideband;
    data[9] = apwr;
    data[10] = SsbWire::AudioProfile;
  } else if (kind == SsbWire::Audio) {
    audioPreparedAt = now;
    for (unsigned index = 0; index < count; ++index) {
      const uint32_t sample = samples[(tail + index) & (QueueSize - 1)];
      SsbWire::writeU16(data + SsbWire::SampleOffset + index * 4, sample);
      SsbWire::writeU16(data + SsbWire::SampleOffset + index * 4 + 2, sample >> 16);
    }
  }
  uint16_t crc = 0xffffu;
  for (unsigned index = 0; index < SsbWire::ChecksumOffset; ++index) crc = updateCrc(crc, data[index]);
  SsbWire::writeU16(data + SsbWire::ChecksumOffset, crc);
  pending = kind;
  pendingSamples = count;
  requestedSequence = sequence;
  earliestWrite = now;
  deadline = now + ((kind == SsbWire::Audio) ? SpiStatusExpiry : ControlExpiry);
  phase = Phase::Write;
  pendingTrim = correctionMilliHz;
}

void IRAM_ATTR acceptAck(uint32_t now) {
  const uint8_t acknowledged = pending;
  pending = 0;
  ++sequence;
  acceptedTrim = pendingTrim;
  if (acknowledged == SsbWire::Audio) {
    tail += pendingSamples;
    const uint32_t duration = now - audioPreparedAt;
    if (duration > linkTiming.peakPendingCycles) linkTiming.peakPendingCycles = duration;
    ackedRemainder += pendingSamples;
    if (ackedRemainder >= RadioSamplesPerFrame) {
      ackedRemainder -= RadioSamplesPerFrame;
      ++ackedFrames;
    }
  } else if (acknowledged == SsbWire::Start) {
    ready = true;
    append('T'); append('X'); append('R'); append('E'); append('A'); append('D'); append('Y');
    append('\n');
    append('O'); append('K'); append(' '); append('P'); append('C'); append('M'); append(' ');
    append('F'); append('L'); append('O'); append('W'); append('\n');
  } else if (acknowledged == SsbWire::End || acknowledged == SsbWire::Abort) {
    phase = Phase::Finished;
  }
}

void IRAM_ATTR parseStatus(uint32_t status, uint32_t now) {
  ++linkTiming.statusReads;
  const unsigned radioState = (status >> 24) & 0x0fu;
  if (((status >> 24) & 0xf0u) != SsbWire::StatusSignature || radioState > SsbWire::Fault) {
    ++linkTiming.invalidStatusReads;
    return;
  }
  if (radioState == SsbWire::Fault && ready && pending != SsbWire::Abort) {
    // The status reply has no CRC. Its last accepted sequence must belong
    // to the live exchange, and the same fault must survive fresh polls.
    const uint16_t last = static_cast<uint16_t>(sequence - 1);
    const uint16_t observed = static_cast<uint16_t>(status);
    if (observed != last && (!pending || observed != requestedSequence)) {
      ++linkTiming.invalidStatusReads;
      candidateFaultStatus = 0;
      return;
    }
    if (status != candidateFaultStatus) {
      candidateFaultStatus = status;
      candidateFaultSince = now;
    } else if (now - candidateFaultSince >= 180u * CyclesPerUs) {
      fail(Reason::Radio);
    }
    return;
  }
  candidateFaultStatus = 0;
  candidateFaultSince = 0;
  peerState = radioState;
  peerFree = status >> 16;
  lastStatusRead = now;
  headerValid = true;
  if (pending == SsbWire::Abort) {
    if (radioState == SsbWire::Idle || radioState == SsbWire::Done || radioState == SsbWire::Fault) {
      acceptAck(now);
    }
    return;
  }
  if (static_cast<uint16_t>(status) != requestedSequence) {
    if (pending == SsbWire::Audio) ++linkTiming.pendingPolls;
    return;
  }
  if ((pending == SsbWire::Start || pending == SsbWire::Audio) &&
      (radioState == SsbWire::Buffering || radioState == SsbWire::Playing)) {
    acceptAck(now);
    lastAck = now;
  } else if (pending == SsbWire::End && radioState == SsbWire::Done) {
    acceptAck(now);
  }
}

void IRAM_ATTR nextOperation(uint32_t now) {
  if (closing) {
    if (!remittingAbort) {
      prepare(SsbWire::Abort, 0, now);
      remittingAbort = true;
      deadline = now + 30000UL * CyclesPerUs;
    }
    return;
  }
  if (pending) return;
  if (!ready) {
    if (headerValid && peerState != SsbWire::Buffering && peerState != SsbWire::Playing) {
      prepare(SsbWire::Start, 0, now);
    } else if (due(now, deadline)) {
      fail(Reason::SpiStart);
    }
    return;
  }
  const bool drained = lastHostFrame && hostFramesRead == hostFramesReceived;
  if (head != tail) {
    unsigned count = head - tail;
    if (count >= SsbWire::SamplesPerPacket) count = SsbWire::SamplesPerPacket;
    else if (!drained) {
      if (peerState == SsbWire::Playing) ++linkTiming.emptyPolls;
      return;
    }
    if (count <= peerFree) prepare(SsbWire::Audio, count, now);
  } else if (drained) {
    prepare(SsbWire::End, 0, now);
  } else if (peerState == SsbWire::Playing) {
    ++linkTiming.emptyPolls;
  }
}

}  // namespace

void begin(uint8_t side, uint8_t power, unsigned bandwidthHz, uint8_t pilotMask) {
  sideband = side;
  apwr = power;
  if (++session == 0) ++session;
  head = tail = 0;
  hostFramesReceived = hostFramesRead = nextSampleIndex = hostSampleIndex = 0;
  creditTotal = ackedFrames = 0;
  candidateFaultStatus = 0;
  renderTiming = {};
  linkTiming = {};
  polarPending = false;
  sequence = requestedSequence = hostOffset = renderPosition = 0;
  pending = pendingSamples = peerFree = ackedRemainder = textHead = textTail = 0;
  hostPart = HostPart::Marker;
  peerState = SsbWire::Idle;
  failure = Reason::None;
  headerValid = ready = lastHostFrame = closing = remittingAbort = false;
  reportPending = reportLocked = false;
  correctionMilliHz = reportError = pendingTrim = acceptedTrim = 0;
  SsbTxIngest::reset(bandwidthHz, pilotMask);
  for (unsigned index = 0; index < 256; ++index) {
    uint16_t crc = index << 8;
    for (unsigned bit = 0; bit < 8; ++bit) crc = (crc << 1) ^ ((crc & 0x8000u) ? 0x1021u : 0);
    crcTable[index] = crc;
  }

  pinMode(14, SPECIAL);
  pinMode(12, SPECIAL);
  pinMode(13, SPECIAL);
  pinMode(ChipSelect, INPUT);
  GPOS = CsMask;
  GPES = CsMask;
  SPI1S = 0;
  SPI1C = 0;
  SPI1C1 = 0;
  SPI1C2 = 0;
  GPMUX &= ~(1u << 9);
  SPI1CLK = SpiClock;
  SPI1U = SPIUMOSI | SPIUDUPLEX | SPIUSSE;
  SPI1P &= ~(1u << 29);
  USIC(0) = UartErrors;
  barrier();
  const uint32_t now = ESP.getCycleCount();
  deadline = now + ControlExpiry;
  readyAt = nextPoll = now + 25u * CyclesPerUs;
  lastHost = lastAck = lastStatusRead = nextReport = nextCreditReport = now;
  phase = Phase::Poll;
}

void close() {
  GPOC = CsMask;
  GPEC = CsMask;
  barrier();
  pinMode(14, INPUT);
  pinMode(12, INPUT);
  pinMode(13, INPUT);
  phase = Phase::Finished;
}

bool IRAM_ATTR active() {
  return phase != Phase::Finished;
}

bool IRAM_ATTR playing() {
  return ready && !closing && peerState == SsbWire::Playing;
}

const char* error() {
  switch (failure) {
    case Reason::None: return nullptr;
    case Reason::Cancelled: return "ABORT";
    case Reason::HostFrame: return "HOST_FRAME";
    case Reason::HostUart: return "HOST_UART";
    case Reason::Credit: return "CREDIT";
    case Reason::HostTimeout: return "HOST_TIMEOUT";
    case Reason::SpiStart: return "SPI_START";
    case Reason::SpiStatus: return "SPI_STATUS";
    case Reason::SpiAck: return "SPI_ACK";
    case Reason::SpiDeadline: return "SPI_DEADLINE";
    case Reason::SpiBusy: return "SPI_BUSY";
    case Reason::Radio: return "RADIO";
  }
  return "SPI";
}

void IRAM_ATTR correction(int32_t rawMilliHz, int32_t trimMilliHz, bool locked) {
  correctionMilliHz = trimMilliHz;
  reportError = rawMilliHz;
  reportLocked = locked;
  reportPending = true;
}

void IRAM_ATTR renderUntil(uint32_t cycleDeadline) {
  if (closing) return;
  for (unsigned stages = 0; stages < 2; ++stages) {
    if (hostFramesRead == hostFramesReceived || head - tail == QueueSize) return;
    const uint32_t start = ESP.getCycleCount();
    const uint32_t budget = polarPending
        ? max(PolarBudgetCycles, renderTiming.polarPeak + RenderGuardCycles)
        : max(FilterBudgetCycles, renderTiming.filterPeak + RenderGuardCycles);
    if (static_cast<int32_t>(cycleDeadline - start) < static_cast<int32_t>(budget)) return;

    if (polarPending) {
      samples[head++ & (QueueSize - 1u)] = SsbTxIngest::endSample();
      const uint32_t queued = head - tail;
      if (queued > linkTiming.peakQueuedSamples) linkTiming.peakQueuedSamples = queued;
      if (++renderPosition == HostFrameSamples) {
        renderPosition = 0;
        ++hostFramesRead;
      }
      polarPending = false;
      ++renderTiming.samples;
      const uint32_t duration = ESP.getCycleCount() - start;
      if (duration > renderTiming.polarPeak) renderTiming.polarPeak = duration;
      continue;
    }

    int16_t pcm;
    if (renderPosition & 1u) {
      pcm = renderNext;
    } else {
      const uint8_t* pair = hostFrames[hostFramesRead & (HostWindow - 1u)] + (renderPosition >> 1u) * 3u;
      const uint16_t first = uint16_t(pair[0]) | (uint16_t(pair[1] & 15u) << 8u);
      const uint16_t second = (uint16_t(pair[2]) << 4u) | (pair[1] >> 4u);
      pcm = int32_t(first ^ 0x800u) - 0x800;
      renderNext = int32_t(second ^ 0x800u) - 0x800;
    }
    SsbTxIngest::beginSample(pcm);
    polarPending = true;
    const uint32_t duration = ESP.getCycleCount() - start;
    if (duration > renderTiming.filterPeak) renderTiming.filterPeak = duration;
  }
}

uint32_t renderWorstCycles() {
  return max(renderTiming.filterPeak, renderTiming.polarPeak);
}

RenderTimes renderTimes() {
  return renderTiming;
}

LinkStats linkStats() {
  linkTiming.acceptedSamples = tail;
  return linkTiming;
}

void IRAM_ATTR service(uint32_t now) {
  if (phase == Phase::Finished) return;
  if (ready && !closing) {
    // The Arduino interrupt UART driver is paused during timed capture.
    // Read the hardware FIFO directly and budget the work per ADC slot.
    if (const uint32_t errors = USIR(0) & UartErrors) {
      USIC(0) = errors;
      fail(Reason::HostUart);
    }
    unsigned available = (USS(0) >> USRXC) & 0xffu;
    if (available > 4) available = 4;
    while (available-- && !closing) consumeHost(USF(0), now);
    if (!lastHostFrame && due(now, lastHost + StaleHostCycles)) fail(Reason::HostTimeout);
    if (due(now, lastStatusRead + SpiStatusExpiry)) fail(Reason::SpiStatus);
    if (head != tail && due(now, lastAck + 4u * SpiStatusExpiry)) fail(Reason::SpiAck);
  }
  pumpText(now);
  if (phase == Phase::Reading || phase == Phase::Writing) {
    if (SPI1CMD & SPIBUSY) {
      if (due(now, wireDeadline)) {
        deselect();
        fail(Reason::SpiBusy);
        phase = Phase::Finished;
      }
      return;
    }
    deselect();
    if (phase == Phase::Writing) {
      phase = Phase::Poll;
      const uint32_t guardUs = peerState == SsbWire::Playing ? ActiveWriteGuardUs : 30u;
      readyAt = nextPoll = now + guardUs * CyclesPerUs;
      const uint32_t retryUs = pending == SsbWire::Start ? 20000 : 350;
      earliestWrite = now + retryUs * CyclesPerUs;
      return;
    }
    const uint32_t status = (SPI1W0 >> 8) | (SPI1W1 << 24);
    phase = Phase::Poll;
    parseStatus(status, now);
    const bool playing = peerState == SsbWire::Playing;
    readyAt = now + (playing ? ActiveStatusGuardUs : 15u) * CyclesPerUs;
    const unsigned pollDelayUs = !pending && head == tail ? 350u :
        (pending && playing ? ActiveStatusPollUs : 52u);
    nextPoll = now + pollDelayUs * CyclesPerUs;
    return;
  }

  if (!due(now, readyAt)) return;
  if (pending && due(now, deadline)) {
    if (remittingAbort) {
      phase = Phase::Finished;
      return;
    }
    fail(Reason::SpiDeadline);
  }
  nextOperation(now);
  if (pending && (phase == Phase::Write || due(now, earliestWrite)) && !(SPI1CMD & SPIBUSY)) {
    if (pending == SsbWire::Audio) {
      ++linkTiming.audioWrites;
      if (phase != Phase::Write) ++linkTiming.retransmits;
    }
    for (unsigned index = 0; index < sizeof(packet) / sizeof(packet[0]); ++index) {
      (&SPI1W0)[index] = packet[index];
    }
    beginTransfer(WriteBytes, now);
    phase = Phase::Writing;
  } else if (due(now, nextPoll) && !(SPI1CMD & SPIBUSY)) {
    SPI1W0 = SsbWire::ReadStatus;
    SPI1W1 = 0;
    beginTransfer(StatusBytes, now);
    phase = Phase::Reading;
  }
}

}  // namespace TxLink
