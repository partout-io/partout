// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

#include <partout/Runtime.h>
#include <partout/PartoutError.h>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>

int main(int argc, char **argv) try {
    Partout::Runtime::InitializeLog({});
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
            assert(error.Code().value == Code::parsing);
            const auto info = error.ParseInfo();
            assert(info && info->subCode == (passphrase ? "unableToDecrypt" : "passphraseRequired"));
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
            assert(error.Code().value == Code::parsing);
            const auto info = error.ParseInfo();
            assert(info && info->subCode == (passphrase ? "unableToDecrypt" : "passphraseRequired"));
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
        assert(error.Code().value == Code::encoding && error.reason);
    }
} catch (const Partout::PartoutError &error) {
    std::cerr << "Unexpected Partout error: " << error.Code().ToString() << std::endl;
    if (const auto info = error.ParseInfo(); info && info->subCode)
        std::cerr << "Parser code: " << *info->subCode << std::endl;
    return 1;
}
