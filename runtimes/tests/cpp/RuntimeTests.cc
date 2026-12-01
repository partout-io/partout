// SPDX-FileCopyrightText: 2026 Davide De Rosa
// SPDX-License-Identifier: GPL-3.0
#include <partout/Runtime.h>
#include <partout/PartoutError.h>
#include <cassert>
#include <stdexcept>
#include <string>
#include <system_error>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>

int main(int argc, char **argv) try {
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
    assert(argc == 2);
    const auto fixtures = std::filesystem::path(argv[1]);
    std::ifstream key_file(fixtures / "tunnelbear.enc.1.key");
    assert(key_file);
    const std::string encrypted_key((std::istreambuf_iterator<char>(key_file)), {});
    const auto encrypted = "client\nremote vpn.example.com 1194 udp\n<ca>\n-----BEGIN CERTIFICATE-----\ntest\n-----END CERTIFICATE-----\n</ca>\n<key>\n" + encrypted_key + "\n</key>\n";
    for (const auto &passphrase : {std::optional<std::string>{}, std::optional<std::string>{"wrong"}}) {
        try {
            if (passphrase) {
                Partout::Models::ModuleImportContextOpenVpn context;
                context.passphrase = passphrase;
                Partout::Runtime::ImportModule(encrypted, context);
            } else {
                Partout::Runtime::ImportModule(encrypted);
            }
            assert(false);
        } catch (const Error &error) {
            assert(error.code.value == Code::parsing);
            assert(error.ParseInfo()->subCode == (passphrase ? "unableToDecrypt" : "passphraseRequired"));
        }
    }
    Partout::Models::ModuleImportContextOpenVpn context;
    context.passphrase = "foobar";
    const auto module = Partout::Runtime::ImportModule(encrypted, context);
    assert(std::holds_alternative<Partout::Models::TaggedModuleOpenVpn>(module));
    const auto module_json = Partout::Json(module).Encode();
    assert(module_json.find("ENCRYPTED") == std::string::npos);
    const auto profile = Partout::Runtime::ImportProfile(encrypted, "Decrypted", "00000000-0000-4000-8000-000000000001", context);
    assert(profile.id == "00000000-0000-4000-8000-000000000001" && profile.name == "Decrypted" && profile.modules.size() == 1);
    const auto decoded_profile = Partout::Runtime::ImportProfile(profile.ToJson().Encode());
    assert(decoded_profile.id == profile.id);
    assert(profile.ToJson().Encode().find("ENCRYPTED") == std::string::npos);
    const auto with_context = Partout::Runtime::ImportProfile(profile.ToJson().Encode(), {}, {}, context);
    assert(with_context.id == profile.id);
    assert(Partout::Runtime::ImportProfile(module_json, {}, {}, context).modules.size() == 1);
    for (const auto &passphrase : {std::optional<std::string>{}, std::optional<std::string>{"wrong"}}) {
        std::optional<Partout::Models::ModuleImportContext> options;
        if (passphrase) {
            Partout::Models::ModuleImportContextOpenVpn openvpn;
            openvpn.passphrase = passphrase;
            options = openvpn;
        }
        try {
            Partout::Runtime::ImportProfile(encrypted, "Encrypted", {}, options);
            assert(false);
        } catch (const Error &error) {
            assert(error.code.value == Code::parsing);
            assert(error.ParseInfo()->subCode == (passphrase ? "unableToDecrypt" : "passphraseRequired"));
        }
    }
    const std::string wireguard =
        "[Interface]\nPrivateKey = 4hBza7JtPKZFKwqtEmDR0iZyru1kqpQta/DRduMbHQw=\n"
        "Address = 10.0.0.2/32\n[Peer]\n"
        "PublicKey = muwialz9E36nXp9qgbGIxwMrH+5Ovr8d7cutH8JHdvE=\n"
        "AllowedIPs = 0.0.0.0/0\nEndpoint = wg.example.com:51820\n";
    assert(std::holds_alternative<Partout::Models::TaggedModuleWireGuard>(
        Partout::Runtime::ImportModule(wireguard)
    ));
    assert(std::holds_alternative<Partout::Models::TaggedModuleWireGuard>(
        Partout::Runtime::ImportModule(wireguard, Partout::Models::ModuleImportContextWireGuard{})
    ));
    assert(Partout::Runtime::ImportProfile(wireguard, "WireGuard", {}, Partout::Models::ModuleImportContextWireGuard{}).modules.size() == 1);
    context.type = "invalid";
    try {
        Partout::Runtime::ImportModule(encrypted, context);
        assert(false);
    } catch (const Error &error) {
        assert(error.code.value == Code::encoding && error.reason);
    }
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
    std::cerr << "Unexpected Partout error: " << error.code.ToString() << std::endl;
    if (const auto info = error.ParseInfo(); info && info->subCode)
        std::cerr << "Parser code: " << *info->subCode << std::endl;
    return 1;
}
