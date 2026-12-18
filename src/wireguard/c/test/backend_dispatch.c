/* SPDX-FileCopyrightText: 2026 Davide De Rosa
 * SPDX-License-Identifier: GPL-3.0 */
#include <assert.h>
#include <string.h>
#include "portable/common.h"
#include "wireguard/backend.h"
#include "wg_go/wg_go.h"

static void test_logger(const char *profile, int level, const char *message) {
    (void)profile; (void)level; (void)message;
}
static const char *test_profile = "abcdef12-1111-1111-1111-111111111111";

static unsigned native_off, native_config;
static unsigned native_bump, roaming, keepalives;

void partout_log_append(int level, const partout_log_context *context, const char *message) {
    (void)level; (void)context; (void)message;
}
const char *wgVersion(void) { return "test"; }
#ifdef _WIN32
int wgTurnOn(const char *settings, const wg_active_io *io, logger_fn_t logger, const char *profile_id) { assert(io);
#else
int wgTurnOn(const char *settings, int32_t fd, logger_fn_t logger, const char *profile_id) { (void)fd;
#endif
    assert(logger == test_logger);
    assert(strcmp(profile_id, test_profile) == 0);
    return strcmp(settings, "fail") == 0 ? -1 : 7;
}
void wgTurnOff(int handle) { assert(handle == 7); ++native_off; }
int64_t wgSetConfig(int handle, const char *settings) {
    assert(handle == 7); (void)settings; ++native_config; return 0;
}
char *wgGetConfig(int handle) { assert(handle == 7); return "native"; }
void wgBumpSockets(int handle) { assert(handle == 7); ++native_bump; }
void wgBumpSocketsAndWait(int handle) { wgBumpSockets(handle); }
void wgDisableSomeRoamingForBrokenMobileSemantics(int handle) { assert(handle == 7); ++roaming; }
void wgSendKeepalives(int handle) { assert(handle == 7); ++keepalives; }
#ifdef __ANDROID__
int wgGetSocketV4(int handle) { assert(handle == 7); return 3; }
int wgGetSocketV6(int handle) { assert(handle == 7); return 4; }
#endif

static int start_native(const char *settings) {
#if PARTOUT_WINDOWS
    const wg_active_io io = {0};
    return pp_wg_turn_on(settings, &io, test_logger, test_profile);
#else
    return pp_wg_turn_on(settings, -1, test_logger, test_profile);
#endif
}

int main(void) {
    assert(start_native("fail") == -1);
    assert(start_native("") == 7);
    assert(strcmp(pp_wg_get_config(7), "native") == 0);
    assert(pp_wg_set_config(7, "") == 0);
    pp_wg_bump_sockets(7, false);
    pp_wg_bump_sockets(7, true);
    pp_wg_tweak_mobile_roaming(7);
    pp_wg_send_keepalives(7);
    pp_wg_turn_off(7);
    assert(native_off == 1 && native_config == 1 && native_bump == 2);
    assert(roaming == 1 && keepalives == 1);
    return 0;
}
