// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include "Tun.h"
#include "Channel.h"

namespace Partout::WinRT {
Tun::~Tun() noexcept {
    channel_.Detach(this);
}

int Tun::Write(const uint8_t *bytes, size_t length) noexcept {
    return channel_.Write(*this, bytes, length);
}
} // namespace Partout::WinRT
