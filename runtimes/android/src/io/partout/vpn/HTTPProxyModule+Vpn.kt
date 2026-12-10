// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

package io.partout.vpn

import android.net.ProxyInfo
import android.net.VpnService
import android.os.Build
import io.partout.PartoutLog
import io.partout.extensions.asHostPort
import io.partout.extensions.hasProxyConflict
import io.partout.extensions.proxyEndpoint
import io.partout.models.HTTPProxyModule
import io.partout.sensitiveDescription

internal class HTTPProxyModuleApplying(
    private val module: HTTPProxyModule
): VpnServiceApplying {
    override fun apply(logTag: String, builder: VpnService.Builder, logsPrivateData: Boolean): Boolean {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
            PartoutLog.i(logTag, "HTTP Proxy: setHttpProxy is unavailable before API 29, skipping")
            return false
        }
        val endpoint = module.proxyEndpoint
        if (endpoint == null) {
            if (module.pacURL != null) {
                PartoutLog.i(logTag, "HTTP Proxy: PAC is not supported by VpnService.Builder, skipping")
            } else {
                PartoutLog.i(logTag, "HTTP Proxy: no proxy configured")
            }
            return false
        }

        if (module.hasProxyConflict) {
            PartoutLog.i(
                logTag,
                "HTTP Proxy: both HTTP and HTTPS proxies are set; Android can use only one proxy, preferring HTTP"
            )
        }
        val (host, port) = endpoint.asHostPort()
        val proxyInfo = ProxyInfo.buildDirectProxy(host, port, module.bypassDomains.toMutableList())
        val proxy = "$host:$port".sensitiveDescription(logsPrivateData)
        val bypass = module.bypassDomains.joinToString().sensitiveDescription(logsPrivateData)
        PartoutLog.i(logTag, "HTTP Proxy: proxy=$proxy bypass=$bypass")
        builder.setHttpProxy(proxyInfo)

        module.pacURL?.let {
            PartoutLog.i(logTag, "HTTP Proxy: PAC URL is ignored on Android VPNs: ${it.sensitiveDescription(logsPrivateData)}")
        }
        return true
    }
}
