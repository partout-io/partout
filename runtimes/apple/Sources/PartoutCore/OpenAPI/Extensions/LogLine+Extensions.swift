// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

extension LogLine {
    public var timestamp: Date {
        Date(timeIntervalSince1970: Double(timestampMs) / 1000)
    }
}
