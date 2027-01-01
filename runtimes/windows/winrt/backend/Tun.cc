// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <winsock2.h>
#include "NetworkMonitor.h"
#include "Tun.h"
#include "Channel.h"

namespace Partout::WinRT {
namespace {
const partout_tun_callbacks TunCallbacks{
    .read = [](void *ctx, uint8_t *dst, size_t len) {
        return static_cast<Tun *>(ctx)->Read(dst, len);
    },
    .write = [](void *ctx, const uint8_t *src, size_t len) {
        return static_cast<Tun *>(ctx)->Write(src, len);
    },
    .close = [](void *ctx) {
        delete static_cast<Tun *>(ctx);
    },
    .watch = [](void *ctx) {
        return reinterpret_cast<intptr_t>(static_cast<Tun *>(ctx)->Handle());
    },
    .physical_interfaces = NetworkMonitor::PhysicalInterfaces,
};
} // namespace

partout_tun WrapTun(std::unique_ptr<Tun> tun) noexcept {
    if (!tun) return nullptr;
    const auto wrapped = partout_tun_wrap_callbacks(tun.get(), &TunCallbacks);
    if (wrapped) tun.release();
    return wrapped;
}

Tun::~Tun() noexcept {
    channel_.Detach(this);
}

int Tun::Write(const uint8_t *bytes, size_t length) noexcept {
    return channel_.Write(*this, bytes, length);
}
} // namespace Partout::WinRT
