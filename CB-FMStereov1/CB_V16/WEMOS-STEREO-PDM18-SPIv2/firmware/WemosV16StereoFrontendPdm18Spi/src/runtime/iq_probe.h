#pragma once

// Diagnostic image only. The PCM input ring is idle for the duration of the capture.
static void captureIqBlock(uint32_t loHz, uint32_t rate, uint32_t aperture, unsigned action) {
  receiveSelected = false;
  if (!LivePlatform::armRx(loHz)) {
    text("ERR RX_RF\n");
    return;
  }
  LivePlatform::RxProbeControl control{};
  if (!LivePlatform::configureRxProbe(action, control)) {
    LivePlatform::stopRx(runningClock);
    text("ERR RXIQ_PBUS\n");
    return;
  }
  if (LIVE_PCM_RX_FAST && !LivePlatform::boostRx320(runningClock)) {
    LivePlatform::restoreRxProbe(control);
    LivePlatform::stopRx(runningClock);
    text("ERR RX_CLOCK\n");
    return;
  }

  auto* target = reinterpret_cast<uint8_t*>(&pcmTxFrames);
  constexpr uint32_t samples = sizeof(pcmTxFrames) / 4u;
  const uint32_t clockHz = runningClock.cpuKHz * 1000u;
  const uint32_t interval = clockHz / rate;
  const uint32_t remainder = clockHz % rate;
  const uint32_t config = (readRegister(iqCtrl) & (iqMask & ~iqDone)) |
      ((aperture - 1u) << 2) | iqMode1 | 1u;
  uint32_t fractional = 0, invalid = 0, total = 0, shortest = UINT32_MAX, longest = 0;
  writeRegister(iqCtrl, config);
  uint32_t deadline = cycles() + interval;
  for (uint32_t sample = 0; sample < samples; ++sample) {
    while (static_cast<int32_t>(cycles() - deadline) < 0) {}
    const uint32_t start = cycles();
    writeRegister(iqCtrl, config | 2u);
    int32_t i = 0, q = 0;
    if (readIqSums(start, interval, i, q)) {
      const uint32_t elapsed = cycles() - start;
      total += elapsed;
      if (elapsed < shortest) shortest = elapsed;
      if (elapsed > longest) longest = elapsed;
      i /= int32_t(4u * aperture);
      q /= int32_t(4u * aperture);
    } else {
      ++invalid;
    }
    writeRegister(iqCtrl, config);
    const uint16_t i16 = uint16_t(i), q16 = uint16_t(q);
    target[4u * sample] = uint8_t(i16);
    target[4u * sample + 1u] = uint8_t(i16 >> 8);
    target[4u * sample + 2u] = uint8_t(q16);
    target[4u * sample + 3u] = uint8_t(q16 >> 8);
    deadline += interval;
    fractional += remainder;
    if (fractional >= rate) {
      fractional -= rate;
      ++deadline;
    }
    if ((sample & 511u) == 0) LivePlatform::feed();
  }
  LivePlatform::restoreRxProbe(control);
  if (!LivePlatform::stopRx(runningClock)) {
    text("ERR RX_CLOCK\n");
    return;
  }
  text("OK RXIQ");
  field(" rate=",rate);field(" aperture=",aperture);field(" samples=",samples);
  field(" cpu_hz=",clockHz);field(" invalid=",invalid);
  field(" adc_min_cycles=",shortest);field(" adc_max_cycles=",longest);
  field(" adc_mean_cycles=",invalid == samples ? 0 : total / (samples - invalid));
  field(" rx_path=",control.rxPath);field(" pbus_selector=",control.selector);field(" pbus_bank=",control.bank);
  field(" pbus_old=",control.original);field(" pbus_new=",control.applied);
  writeByte('\n');
  for (uint32_t byte = 0; byte < 4u * samples; ++byte) writeByte(target[byte]);
}
