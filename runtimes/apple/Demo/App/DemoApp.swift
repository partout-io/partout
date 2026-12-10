// SPDX-FileCopyrightText: 2025 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

import PartoutRuntime
import SwiftUI

@main
struct DemoApp: App {
    init() {
        PartoutLoggingBackend.configure(
            url: Demo.Log.appURL,
            options: .withDefaults(
                format: "%t - %m",
                maxLevel: Demo.Log.maxLevel,
                maxSize: Demo.Log.maxSize,
                maxHistoryLines: Demo.Log.maxHistoryLines
            ),
            privateData: true
        )
    }

    var body: some Scene {
        WindowGroup {
            NavigationStack {
                ContentView()
            }
        }
    }
}
