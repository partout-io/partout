// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <portable/dns.h>
#include <portable/mux.h>
#include <portable/socket.h>
#include <portable/tun.h>
#include <portable/tun_ctrl.h>
#if PARTOUT_WINDOWS && !PARTOUT_WINRT
#include <winerror.h>
#endif
#include <partout_io.h>
