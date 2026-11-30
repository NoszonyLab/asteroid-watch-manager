// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

using Digest = std::array<uint8_t, 32>;

class Sha256 {
public:
    Sha256() { reset(); }
    void reset();
    void update(const void *data, size_t size);
    Digest finish();

private:
    void block(const uint8_t *data);
    uint32_t state[8];
    uint64_t total;
    uint8_t buffer[64];
};
