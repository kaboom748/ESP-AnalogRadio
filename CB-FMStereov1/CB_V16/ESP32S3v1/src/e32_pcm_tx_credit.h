/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

namespace pcm12 {
// Build the unchanged ASCII credit line without formatting ten digits in one
// RF cell. During PDM18, the producer on Core 0 owns the entire UART.
struct CreditLine {
    enum Phase : uint8_t { Idle, Digits, Bytes };
    char prefix[15] = "OK PCM CREDIT ";
    char digits[11] = {0,0,0,0,0,0,0,0,0,0,'\n'};
    uint32_t limit = 0, remaining = 0;
    uint8_t first = 10, position = 0;
    Phase phase = Idle;

    void begin(uint32_t value) {
        limit = remaining = value;
        first = 10;
        position = 0;
        phase = Digits;
    }
    void makeDigit() {
        const uint32_t quotient = remaining / 10u;
        digits[--first] = char('0' + (remaining - quotient * 10u));
        remaining = quotient;
        if (!quotient) phase = Bytes;
    }
    uint8_t byte() const {
        return position < 14 ? prefix[position] : digits[first + position - 14];
    }
    void written(uint8_t value) {
        ++position;
        if (value == '\n') phase = Idle;
    }
};
} // namespace pcm12
