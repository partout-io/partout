// SPDX-FileCopyrightText: 2025 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

import PartoutRuntime
import SwiftUI

@main
struct DemoApp: App {
    init() {
        var loggerBuilder = PartoutLogger.Builder()
        loggerBuilder.logsModules = true
        loggerBuilder.maxLevel = Demo.Log.maxLevel
        do {
            loggerBuilder.backend = try NativeLoggingBackend(
                url: Demo.Log.appURL,
                options: .init(
                    maxLevel: Demo.Log.maxLevel,
                    maxSize: Demo.Log.maxSize,
                    maxBufferedLines: Demo.Log.maxBufferedLines
                )
            )
        } catch {
            NSLog("Unable to initialize native logging: \(error)")
        }
        loggerBuilder.localMapper = Demo.Log.formattedLine
        PartoutLogger.register(loggerBuilder.build())
    }

    var body: some Scene {
        WindowGroup {
            NavigationStack {
                ContentView()
            }
        }
    }
}
