// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/shared/Runtime.h>
#include <partout/shared/PartoutError.h>
#include <cassert>
#include <stdexcept>
#include <string>
#include <system_error>
#include <iostream>

int main() try {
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
    const auto cause = std::make_exception_ptr(std::runtime_error("PRIVATE_SECRET"));
    const auto normalized = Error::FromException(cause);
    assert(normalized.Code().value == Code::unhandled && normalized.reason == cause);
    assert(std::string(normalized.what()).find("PRIVATE_SECRET") == std::string::npos);
    for (const auto condition : {std::errc::timed_out, std::errc::operation_canceled, std::errc::permission_denied}) {
        const auto native = std::make_exception_ptr(std::system_error(std::make_error_code(condition)));
        const auto error = Error::FromException(native);
        const auto expected = condition == std::errc::timed_out ? Code::timeout :
            condition == std::errc::operation_canceled ? Code::operationCancelled : Code::ioFailure;
        assert(error.Code().value == expected && error.reason == native);
    }
    assert(Error::FromException(std::make_exception_ptr(std::bad_alloc())).Code().value == Code::outOfMemory);
    assert(Error::FromException(std::make_exception_ptr(std::invalid_argument("secret"))).Code().value == Code::invalidValue);
    Partout::Models::PartoutErrorPair protocol_pair;
    protocol_pair.code = {Code::openVPN};
    protocol_pair.subCode = Partout::Models::OpenVPNErrorCode{Partout::Models::OpenVPNErrorCode::tlsFailure}.ToString();
    auto original = Error::FromPair(protocol_pair);
    original.reason = cause;
    const auto preserved = Error::FromException(std::make_exception_ptr(original));
    assert(preserved.OpenVPNCode() && preserved.reason == cause);
    const auto pair = Error::ParseCode("openVPN.tlsFailure");
    assert(pair && pair->code.value == Code::openVPN && pair->subCode == "tlsFailure");
    assert(!Error::ParseCode("openVPN."));
    assert(!Error::ParseCode("futureError"));
    const auto conflict = Error::ParseCode("conflict");
    assert(conflict && conflict->code.value == Code::conflict && !conflict->subCode);
    assert(Error::FromPair(*conflict).Code().ToString() == "conflict");
    assert(Error::ParseCode("openVPN.futureSubcode")->subCode == "futureSubcode");
    for (const auto *invalid : {"{", "{}", R"({"code":42})", R"({"payload":null})"}) {
        try {
            Error::DecodeEnvelope(invalid);
            assert(false);
        } catch (const Error &error) {
            assert(error.Code().value == Code::decoding);
        }
    }
    try {
        Error::DecodeEnvelope(R"({"code":"parsing","payload":{"recognizedType":"OpenVPN","subCode":"unableToDecrypt","line":"PRIVATE_SECRET","arguments":[]}})");
        assert(false);
    } catch (const Error &error) {
        assert(error.Code().value == Code::parsing);
        assert(error.RequiresPassphrase());
        assert(error.ParseInfo()->line == "PRIVATE_SECRET");
        assert(std::string(error.what()).find("PRIVATE_SECRET") == std::string::npos);
    }
    for (const auto *invalid : {R"("PRIVATE_SECRET")", R"({"subCode":42})", "[]", "null"}) {
        try {
            Error::DecodeEnvelope(std::string(R"({"code":"parsing","payload":)") + invalid + "}");
            assert(false);
        } catch (const Error &error) {
            assert(error.Code().value == Code::parsing);
            assert(!error.ParseInfo() && !error.RequiresPassphrase());
        }
    }
    const auto code_only_pair = *Error::ParseCode("openVPN");
    assert(Error::FromPair(code_only_pair).ErrorPair() == code_only_pair);
    Partout::Models::ParseErrorInfo info;
    info.recognizedType = {Partout::Models::ModuleType::OpenVPN};
    info.subCode = "unableToDecrypt";
    info.arguments = {"argument"};
    info.line = "PRIVATE_SECRET";
    const Error typed_parse({Code::parsing}, info, cause);
    const auto copied_parse = Error::FromException(std::make_exception_ptr(typed_parse));
    assert(copied_parse.ParseInfo() == info && copied_parse.reason == cause);
    assert(copied_parse.RequiresPassphrase());
    assert(copied_parse.ErrorPair().subCode == info.subCode);
    const auto protocol = Error::FromPair(protocol_pair);
    assert(protocol.OpenVPNCode()->value == Partout::Models::OpenVPNErrorCode::tlsFailure);
    assert(Error::FromPair(protocol.ErrorPair()).ErrorPair() == protocol.ErrorPair());
    const auto future = Error::FromPair(*Error::ParseCode("openVPN.futureSubcode"));
    assert(future.ErrorPair().subCode == "futureSubcode" && !future.OpenVPNCode());
    for (const auto *invalid : {R"({"subCode":42})", "[]", "null"}) {
        try {
            Error::DecodeEnvelope(std::string(R"({"code":"openVPN","payload":)") + invalid + "}");
            assert(false);
        } catch (const Error &error) {
            assert(error.Code().value == Code::openVPN);
            assert(!error.ErrorPair().subCode && !error.OpenVPNCode());
        }
    }

} catch (const Partout::PartoutError &error) {
    std::cerr << "Unexpected Partout error: " << error.Code().ToString() << std::endl;
    if (const auto info = error.ParseInfo(); info && info->subCode)
        std::cerr << "Parser code: " << *info->subCode << std::endl;
    return 1;
}
