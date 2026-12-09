// SPDX-FileCopyrightText: 2025 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

import PartoutRuntime
import SwiftUI

@main
struct DemoApp: App {
    init() {
        var backend: (any LoggingBackend)?
        do {
            backend = try NativeLoggingBackend(
                url: Demo.Log.appURL,
                options: .init(
                    format: "%t - %m",
                    maxLevel: Demo.Log.maxLevel,
                    maxSize: Demo.Log.maxSize,
                    maxBufferedLines: Demo.Log.maxBufferedLines
                ),
                privateData: true
            )
        } catch {
            NSLog("Unable to initialize native logging: \(error)")
        }
        PartoutLogger.register(PartoutLogger(backend: backend, maxLevel: Demo.Log.maxLevel, logsPrivateData: true))
    }

    var body: some Scene {
        WindowGroup {
            NavigationStack {
                ContentView()
            }
        }
    }
}
