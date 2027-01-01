// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0

package io.partout

import io.partout.extensions.isInteractive
import io.partout.extensions.withInteractiveLogin
import io.partout.models.OpenVPNConfiguration
import io.partout.models.OpenVPNCredentials
import io.partout.models.OpenVPNCredentialsOTPMethod
import io.partout.models.OpenVPNModule

object OpenVPNModuleTest {
    @JvmStatic
    fun main(args: Array<String>) {
        val configuration = OpenVPNConfiguration(authUserPass = true)
        val module = OpenVPNModule(id = "vpn", configuration = configuration)
        check(module.isInteractive)
        val saved = OpenVPNCredentials("", "secret", OpenVPNCredentialsOTPMethod.none)
        val partial = module.copy(credentials = saved)
        check(partial.isInteractive)
        check(!partial.copy(configuration = configuration.copy(authUserPass = false)).isInteractive)
        val prepared = partial.withInteractiveLogin("user", "", null)
        check(prepared.credentials == saved.copy(username = "user", password = ""))
        check(!prepared.isInteractive)
    }
}
