// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/Runtime.h>
#include <partout/PartoutError.h>
#include <cassert>
#include <stdexcept>
#include <string>

int main() {
    Partout::Runtime::Initialize({});
    assert(!Partout::Runtime::WireGuardPublicKey("invalid-key"));
    bool rejected = false;
    try {
        Partout::Runtime::ImportProfile("invalid configuration containing PRIVATE_SECRET");
    } catch (const std::runtime_error &error) {
        rejected = true;
        assert(std::string(error.what()) == "Partout operation failed");
    }
    assert(rejected);
    using Error = Partout::PartoutError;
    using Code = Partout::Models::PartoutErrorCode;
    const auto pair = Error::ParseCode("openVPN.tlsFailure");
    assert(pair && pair->code.value == Code::openVPN && pair->subCode == "tlsFailure");
    assert(!Error::ParseCode("openVPN."));
    assert(!Error::ParseCode("futureError"));
    assert(Error::ParseCode("openVPN.futureSubcode")->subCode == "futureSubcode");
    for (const auto *invalid : {"{", "{}", R"({"code":42})", R"({"payload":null})"}) {
        try {
            Error::DecodeEnvelope(invalid);
            assert(false);
        } catch (const Error &error) {
            assert(error.code.value == Code::decoding);
        }
    }
    try {
        Error::DecodeEnvelope(R"({"code":"parsing","payload":{"recognizedType":"OpenVPN","subCode":"unableToDecrypt","line":"PRIVATE_SECRET","arguments":[]}})");
        assert(false);
    } catch (const Error &error) {
        assert(error.code.value == Code::parsing);
        assert(error.RequiresPassphrase());
        assert(error.ParseInfo()->line == "PRIVATE_SECRET");
        assert(std::string(error.what()).find("PRIVATE_SECRET") == std::string::npos);
    }
    Error malformed({Code::parsing}, Partout::Json("PRIVATE_SECRET"));
    assert(!malformed.ParseInfo() && !malformed.RequiresPassphrase());
    Error protocol({Code::openVPN}, Partout::Json{{"subCode", "tlsFailure"}});
    assert(protocol.OpenVPNCode()->value == Partout::Models::OpenVPNErrorCode::tlsFailure);

}
