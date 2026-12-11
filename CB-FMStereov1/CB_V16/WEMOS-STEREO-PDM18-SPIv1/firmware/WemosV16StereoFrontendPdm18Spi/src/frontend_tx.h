#pragma once

struct TxStats {
    Clock clock;
    uint32_t millis, underruns, late, missed, peakLate, samples, blocks;
    unsigned cellsPerSample;
    bool paced, damped;
};

struct TxSession {
    TxStats stats;
    StereoPredistortion predistortion;
    uint32_t nextMillisecond, lastInput, lastBytes;
    uint8_t payload[FrontendLink::BytesPerBlock];
    unsigned sampleCount;
    uint8_t sequence;
};

static TxStats previousTx{};
static unsigned requestedCellsPerSample = FrontendLink::DefaultCellsPerSample;
static bool requestedPaced = true;
static bool requestedDamped = true;

template<bool Prefill>
inline __attribute__((always_inline)) void serviceHost(TxSession& session) {
    if (int32_t(counter() - session.nextMillisecond) >= 0) {
        ++session.stats.millis;
        session.nextMillisecond += session.stats.clock.cpuKHz;
        if (session.lastBytes != pcmTxRuntimeBytes) {
            session.lastBytes = pcmTxRuntimeBytes;
            session.lastInput = session.stats.millis;
        }
        LivePlatform::feed();
        if (!pcmStopRequested) (void)pcmUartErrorStep();
    }
    if (!pcmStopRequested) (void)pcmUartRuntimeStep();
    (void)pcmCreditStep<Prefill>(session.stats.millis);
}

enum class PrefillResult : uint8_t { Play, Cancelled, Fault };

static IRAM_ATTR PrefillResult prefillLink(TxSession& session) {
    constexpr unsigned SettlingMs = 250;
    constexpr unsigned NoInputMs = 750;
    constexpr unsigned ReadyBytes = 512 + 4;
    const unsigned needed = (pcmTxFlow ? PcmTxFlowPrefillFrames : PcmTxLegacyPrefillFrames) * PcmTxMpxPerFrame;
    unsigned readyRemaining = ReadyBytes;
    uint32_t readyAt = 0;
    uint32_t firstReadyAt = 0;
    bool announcedReady = false;
    for (;;) {
        #if LIVE_ENABLE_RX
        // RX may already have read a STOP following TXFLOW. Replay it before
        // consulting the FIFO, without consuming anything after STOP.
        uint8_t queued;
        if (!pcmStopRequested && !pcmRxFinishPending && !pcmRxBytePending && pcmRxCommands.pop(queued)) {
            ++pcmTxRuntimeBytes;
            pcmAcceptByteSlice(queued);
        } else
        #endif
        {
            serviceHost<true>(session);
        }
        if (!readyRemaining && !pcmTxRuntimeBytes && session.stats.millis - readyAt >= 25u &&
            pcmCreditStage == PcmCreditStage::Idle) {
            readyRemaining = ReadyBytes;
            pcmTxFlowReady = false;
        }
        if (readyRemaining && uartSend(readyRemaining > 4u ? 0 : 0xefu) && --readyRemaining == 0u) {
            readyAt = session.stats.millis;
            if (!announcedReady) firstReadyAt = readyAt;
            announcedReady = true;
            pcmTxFlowReady = pcmTxFlow;
        }
        if (pcmTxProtocolError) return PrefillResult::Fault;
        if (head == tail && pcmStopRequested) return PrefillResult::Cancelled;
        // The stock HTML releases PTT without sending STOP. With a completed
        // READY and no host bytes, close the empty session and resume receive.
        if (announcedReady && !pcmTxRuntimeBytes && session.stats.millis - firstReadyAt >= NoInputMs) {
            return PrefillResult::Cancelled;
        }
        const bool shortBurst = head != tail && (pcmStopRequested ||
            session.stats.millis - session.lastInput >= PcmTxShortPrefillQuietMs);
        if (session.stats.millis >= SettlingMs && (head - tail >= needed || shortBurst)) {
            pcmTxLastCreditPoll = UINT32_MAX;
            return PrefillResult::Play;
        }
        if (session.stats.millis >= 1800u) return PrefillResult::Fault;
    }
}

static IRAM_ATTR __attribute__((noinline)) int16_t renderLinkMpx(TxSession& session) {
    const bool source = c6StageSample();
    if (!source && c6Dsp.phase >= 10u) {
        c6StagedPair.left /= 2;
        c6StagedPair.right /= 2;
    }
    c6StartStagedFir();
    if (source) c6EnvelopeStep();
    else c6RdsInterpolated = c6RdsStep = c6RdsCurrent = 0;
    if(session.stats.cellsPerSample==18u) c6FirPdm18();
    else {
        c6FirPart<0, 3>();
        c6FirPart<3, 3>();
    }
    c6StagePredistortion(session.predistortion, c6FirLeft >> 10, c6FirRight >> 10);
    if (source) {
        c6PublishSample();
        ++tail;
        txPcmTailUnderruns = 0;
    } else {
        ++session.stats.underruns;
        ++txPcmTailUnderruns;
    }
    return int16_t(c6PredistortMpx(session.predistortion, session.stats.damped,
                                  session.stats.cellsPerSample));
}

inline __attribute__((always_inline)) bool sendLinkBlock(TxSession& session, bool final) {
    if (!FrontendLink::push(session.sequence, final, session.sampleCount, session.payload)) return false;
    ++session.sequence;
    ++session.stats.blocks;
    session.sampleCount = 0;
    return true;
}

static IRAM_ATTR __attribute__((noinline)) bool sendLinkSample(TxSession& session, int16_t mpx) {
    // Hold the full block until the next sample decides whether it is final.
    if (session.sampleCount == FrontendLink::SamplesPerBlock && !sendLinkBlock(session, false)) return false;
    const unsigned index = session.sampleCount * 2u;
    const uint16_t bits = uint16_t(mpx);
    session.payload[index] = uint8_t(bits);
    session.payload[index + 1u] = uint8_t(bits >> 8);
    ++session.sampleCount;
    ++session.stats.samples;
    return true;
}

static IRAM_ATTR const char* playLink(TxSession& session) {
    // Use the V2's crystal-derived nominal cadence. The RTC check qualifies
    // the clock but its estimate is too coarse to set the FM pilot rate.
    constexpr uint32_t periodQ16 = uint32_t((uint64_t(cpuHz) * 65536u + mpxHz / 2u) / mpxHz);
    constexpr uint32_t period = periodQ16 >> 16;
    uint32_t phase = 0;
    uint32_t deadline = counter() + period;
    for (;;) {
        uint32_t now;
        do {
            serviceHost<false>(session);
            if (!FrontendLink::service()) return "TX_LINK_ACK";
            now = counter();
        } while (int32_t(now - deadline) < 0);
        if (pcmTxProtocolError) return pcmTxProtocolError;
        if (head == tail && (pcmStopRequested || session.stats.millis - session.lastInput >= PcmTxEndQuietMs)) {
            return nullptr;
        }
        const uint32_t late = now - deadline;
        if (late > session.stats.peakLate) session.stats.peakLate = late;
        if (late >= period) {
            ++session.stats.missed;
            return "TX_LINK_TIMING";
        }
        if (late > period / 8u) ++session.stats.late;
        if (!sendLinkSample(session, renderLinkMpx(session))) return "TX_LINK_STALL";
        phase += periodQ16;
        deadline += phase >> 16;
        phase &= 65535u;
    }
}

static IRAM_ATTR bool finishLink(TxSession& session, bool linkStarted) {
    bool sent = true;
    if (linkStarted) {
        for (unsigned index = session.sampleCount * 2u; index < FrontendLink::BytesPerBlock; ++index) {
            session.payload[index] = 0;
        }
        sent = FrontendLink::drain() && sendLinkBlock(session, true);
    }
    const bool finished = FrontendLink::finish();
    return sent && finished;
}

static IRAM_ATTR void sessionDiagnostics(const TxStats& stats) {
    text("OK LIVE320");
    field(" cpu_khz=", stats.clock.cpuKHz);field(" bus_khz=", stats.clock.busKHz);
    field(" pdm=", stats.cellsPerSample);field(" mpx_samples=", stats.samples);
    field(" paced=", stats.paced);field(" damped=", stats.damped);
    field(" ms=", stats.millis);field(" link_blocks=", stats.blocks);
    field(" late=", stats.late);field(" missed=", stats.missed);field(" peak_late=", stats.peakLate);
    field(" concealed=", stats.underruns);
    field(" grants=", pcmCreditLines);field(" max_gap_ms=", pcmCreditMaxGapMs);
    field(" bad_marker_bytes=", pcmTxDesyncBytes);field(" lost_input_frames=", pcmTxLostFrames);
    field(" last_grant=", pcmTxGranted);
    const auto link = FrontendLink::diagnostics();
    field(" spi_ack=", link.acknowledged);field(" spi_bad_status=", link.badStatus);
    field(" spi_status=", link.lastStatus);field(" spi_peak_ack_cycles=", link.peakAckCycles);
    field(" spi_peak_write_cycles=", link.peakWriteCycles);writeByte('\n');
    if (link.badStatus) {
        text("OK SPI DIAG");
        field(" bad_data=", link.badDataStatus);field(" first_bad_data=", link.firstBadDataStatus);
        field(" last_bad=", link.lastBadStatus);field(" read_w0=", link.badReadWord0);
        field(" read_w1=", link.badReadWord1);writeByte('\n');
    }
}

LIVE_REALTIME_ENTRY void transmit(uint8_t power, bool flow) {
    if (!receiveSelected) { text("ERR SELECT_RX\n");return; }
    head = tail = 0;
    resetPcmTx(flow);
    if (!LivePlatform::boostFrontendClock(runningClock)) { text("ERR CLOCK320\n");return; }
    TxSession session{};
    session.stats.clock = runningClock;
    session.stats.cellsPerSample = requestedCellsPerSample;
    session.stats.paced = requestedPaced;
    session.stats.damped = requestedCellsPerSample > 17u ||
        (requestedDamped && (requestedCellsPerSample == 14u || requestedCellsPerSample == 17u));
    const char* fault = nullptr;
    const bool linkStarted = FrontendLink::begin(runningClock) &&
        FrontendLink::start(requestedCarrier, power, session.stats.cellsPerSample, session.stats.paced,
                            session.stats.damped);
    if (!linkStarted) {
        fault = "TX_LINK_START";
    } else {
        session.nextMillisecond = counter() + runningClock.cpuKHz;
        const auto prefill = prefillLink(session);
        if (prefill == PrefillResult::Play) {
            fault = playLink(session);
        }
        else if (prefill == PrefillResult::Fault) fault = pcmTxProtocolError ? pcmTxProtocolError : "TX_ARM_TIMEOUT";
    }
    // Finish a partially transmitted credit line before writing completion.
    if (pcmCreditStage == PcmCreditStage::Send) {
        const uint32_t until = counter() + runningClock.cpuKHz * 3u;
        while (pcmCreditStage == PcmCreditStage::Send && int32_t(counter() - until) < 0) {
            (void)pcmCreditStep(session.stats.millis);
            LivePlatform::feed();
        }
    }
    if (!finishLink(session, linkStarted) && !fault) fault = "TX_LINK_END";
    LivePlatform::restoreFrontendClock(runningClock);
    // A control line already queued after STOP belongs to the command loop.
    if (pcmTxProtocolError && !pcmStopRequested) uartFlushRx();

    previousTx = session.stats;
    if (fault) {text("ERR ");text(fault);writeByte('\n');}
    const uint32_t underrun = session.stats.underruns - txPcmTailUnderruns;
    text("OK PCM TX");
    field(" frames=", pcmTxFrameRead);field(" input=", pcmTxFrameWrite);field(" peak=", pcmTxPeakFrames);
    field(" missed=", session.stats.missed);field(" underrun=", underrun);
    field(" fifo=", pcmTxFifoErrors);field(" protocol=", pcmTxProtocolError ? 1u : 0u);writeByte('\n');
    if (flow) {
        // The V16 direct-file player expects this legacy completion tag, even in a PDM17 build.
        text("OK PDM10_END");
        field(" n=", pcmTxFrameRead * PcmTxMpxPerFrame);
        field(" u=", underrun);
        field(" f=", pcmTxFifoErrors + session.stats.missed + uint32_t(fault != nullptr));
        writeByte('\n');
    }
    sessionDiagnostics(session.stats);
    if (pcmStopRequested) text("OK STOP\n");
    receiveSelected = !pcmStopRequested;
}
