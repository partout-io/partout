// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

package io.partout.vpn

import android.net.VpnService
import android.os.Build
import io.partout.PartoutLog
import java.net.Inet6Address
import io.partout.extensions.VpnSubnet
import io.partout.extensions.excludesHostRoute
import io.partout.extensions.unsupportedProtocolName
import io.partout.models.IPModule
import io.partout.models.DNSModule
import io.partout.asSensitive

internal class DNSModuleApplying(
    private val module: DNSModule
): VpnServiceApplying {
    override fun apply(logTag: String, builder: VpnService.Builder): Boolean {
        if (!module.applyServers(logTag, builder)) {
            return false
        }
        module.addSearchDomains(logTag, builder)
        return true
    }
}

private fun DNSModule.applyServers(
    logTag: String,
    builder: VpnService.Builder
): Boolean {
    val protocolName = unsupportedProtocolName
    if (protocolName != null) {
        PartoutLog.i(
            logTag,
            "DNS: $protocolName is not supported by VpnService.Builder, using numeric servers only"
        )
        return addServers(logTag, builder)
    }
    if (servers.isEmpty()) {
        PartoutLog.i(logTag, "DNS: cleartext DNS without servers is ignored")
        return false
    }
    return addServers(logTag, builder)
}

private fun DNSModule.addSearchDomains(
    logTag: String,
    builder: VpnService.Builder
) {
    domainName?.takeIf { it.isNotBlank() }?.let {
        PartoutLog.i(logTag, "DNS: Search domain (domainName): ${it.asSensitive()}")
        builder.addSearchDomain(it)
    }
    searchDomains.orEmpty().forEach { domain ->
        if (domain.isNotBlank()) {
            PartoutLog.i(logTag, "DNS: Search domain: ${domain.asSensitive()}")
            builder.addSearchDomain(domain)
        }
    }
}

private fun DNSModule.addServers(
    logTag: String,
    builder: VpnService.Builder
): Boolean {
    var addedServers = false
    servers.forEach { server ->
        val route = VpnSubnet.parse(server)
        if (route == null) {
            PartoutLog.w(logTag, "DNS: Ignoring invalid server '${server.asSensitive()}'")
            return@forEach
        }
        PartoutLog.i(logTag, "DNS: Server: ${route.cidr.asSensitive()}")
        builder.addDnsServer(route)
        addedServers = true

    }
    return addedServers
}

internal fun List<String>.addDNSServers(
    logTag: String,
    builder: VpnService.Builder
) {
    forEach { server ->
        val route = VpnSubnet.parse(server)
        if (route == null) {
            PartoutLog.w(logTag, "DNS: Ignoring invalid fallback server '${server.asSensitive()}'")
            return@forEach
        }
        PartoutLog.i(logTag, "DNS: Fallback server: ${route.cidr.asSensitive()}")
        builder.addDnsServer(route)
    }
}

// Apply routing policies to the committed servers, including fallback DNS.
internal fun applyDNSServerRoutes(
    logTag: String,
    builder: VpnService.Builder,
    servers: List<String>,
    ip: IPModule?,
    routed: Boolean
) {
    servers.forEach { server ->
        val subnet = VpnSubnet.parse(server) ?: return@forEach
        val isIPv6 = subnet.address is Inet6Address
        if (isIPv6 && ip?.ipv6 == null || !isIPv6 && ip?.ipv4 == null) return@forEach
        val hostRoute = subnet.copy(prefixLength = if (isIPv6) 128 else 32)
        // Android addRoute would replace an existing exclusion for this host.
        if (routed && ip?.excludesHostRoute(
                hostRoute,
                supportsExclusions = Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU
            ) == true) {
            return@forEach
        }
        val failure = if (routed) {
            runCatching { builder.addRoute(hostRoute) }.exceptionOrNull()
        } else {
            builder.tryExcludeRoute(hostRoute)
        }
        if (failure != null) {
            PartoutLog.i(logTag, "DNS: Unable to apply server route", failure)
        }
    }
}
