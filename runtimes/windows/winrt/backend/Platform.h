// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

#pragma once
#include <partout.h>
#include <memory>

namespace Partout {
class Tun;

namespace WinRT {
partout_tun WrapTun(std::unique_ptr<Tun> tun) noexcept;
bool ConfigureSockets(
    void *ctx,
    const partout_reachability *reachability,
    const partout_socket_descriptor *sockets,
    size_t count
) noexcept;
} // namespace WinRT
} // namespace Partout
