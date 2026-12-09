// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

const builtin = @import("builtin");
const std = @import("std");

const ffi = @import("../c/exports.zig");
const crypto_c = ffi.crypto;
const gen = @import("api_generated.zig");
const extensions = @import("api_extensions.zig");
const log = @import("logging.zig");
const manual = @import("api_manual.zig");
const util = @import("util.zig");
const uuid = @import("uuid.zig");

pub const profile_version: i32 = 3;

pub const ABIEnvelope = gen.ABIEnvelope;
pub const Address = manual.Address;
pub const ConnectionStatus = gen.ConnectionStatus;
pub const CryptoBackend = gen.CryptoBackend;
pub const DaemonFeatureFlag = gen.DaemonFeatureFlag;
pub const DataCount = gen.DataCount;
pub const DNSModule = gen.DNSModule;
pub const DNSModuleDomainPolicy = gen.DNSModuleDomainPolicy;
pub const DNSModuleProtocolType = gen.DNSModuleProtocolType;
pub const DNSModuleProtocolTypeCleartext = gen.DNSModuleProtocolTypeCleartext;
pub const DNSModuleProtocolTypeHttps = gen.DNSModuleProtocolTypeHttps;
pub const DNSModuleProtocolTypeTls = gen.DNSModuleProtocolTypeTls;
pub const DNSProtocol = gen.DNSProtocol;
pub const DecodeError = gen.DecodeError;
pub const EncodeError = gen.EncodeError;
pub const Endpoint = manual.Endpoint;
pub const EndpointProtocol = manual.EndpointProtocol;
pub const ExtendedEndpoint = manual.ExtendedEndpoint;
pub const HTTPProxyModule = gen.HTTPProxyModule;
pub const IPModule = gen.IPModule;
pub const IPSettings = gen.IPSettings;
pub const IPSocketType = gen.IPSocketType;
pub const JsonErrorInfo = gen.JsonErrorInfo;
pub const JSONValue = gen.JSONValue;
pub const LogContext = gen.LogContext;
pub const LogLevel = gen.LogLevel;
pub const LogLine = gen.LogLine;
pub const LogOptions = gen.LogOptions;
pub const ModuleImportContext = gen.ModuleImportContext;
pub const ModuleImportContextOpenVPN = gen.ModuleImportContextOpenVPN;
pub const ModuleImportContextWireGuard = gen.ModuleImportContextWireGuard;
pub const ModuleType = gen.ModuleType;
pub const OnDemandModule = gen.OnDemandModule;
pub const OnDemandModuleOtherNetwork = gen.OnDemandModuleOtherNetwork;
pub const OnDemandModulePolicy = gen.OnDemandModulePolicy;
pub const OpenVPNCipher = gen.OpenVPNCipher;
pub const OpenVPNCompressionAlgorithm = gen.OpenVPNCompressionAlgorithm;
pub const OpenVPNCompressionFraming = gen.OpenVPNCompressionFraming;
pub const OpenVPNConfiguration = gen.OpenVPNConfiguration;
pub const OpenVPNCredentials = gen.OpenVPNCredentials;
pub const OpenVPNCredentialsOTPMethod = gen.OpenVPNCredentialsOTPMethod;
pub const OpenVPNCryptoContainer = manual.OpenVPNCryptoContainer;
pub const OpenVPNDigest = gen.OpenVPNDigest;
pub const OpenVPNErrorCode = gen.OpenVPNErrorCode;
pub const OpenVPNModule = gen.OpenVPNModule;
pub const OpenVPNObfuscationMethod = gen.OpenVPNObfuscationMethod;
pub const OpenVPNObfuscationMethodObfuscate = gen.OpenVPNObfuscationMethodObfuscate;
pub const OpenVPNObfuscationMethodReverse = gen.OpenVPNObfuscationMethodReverse;
pub const OpenVPNObfuscationMethodXormask = gen.OpenVPNObfuscationMethodXormask;
pub const OpenVPNObfuscationMethodXorptrpos = gen.OpenVPNObfuscationMethodXorptrpos;
pub const OpenVPNPullMask = gen.OpenVPNPullMask;
pub const OpenVPNRoutingPolicy = gen.OpenVPNRoutingPolicy;
pub const OpenVPNStaticKey = gen.OpenVPNStaticKey;
pub const OpenVPNStaticKeyDirection = gen.OpenVPNStaticKeyDirection;
pub const OpenVPNTLSWrap = gen.OpenVPNTLSWrap;
pub const OpenVPNTLSWrapStrategy = gen.OpenVPNTLSWrapStrategy;
pub const ParseErrorInfo = gen.ParseErrorInfo;
pub const PartoutErrorCode = gen.PartoutErrorCode;
pub const PartoutErrorPair = gen.PartoutErrorPair;
pub const Profile = gen.Profile;
pub const ProfileBehavior = gen.ProfileBehavior;
pub const Route = gen.Route;
pub const SecureData = manual.SecureData;
pub const SocketType = gen.SocketType;
pub const Subnet = manual.Subnet;
pub const TaggedModule = gen.TaggedModule;
pub const TaggedModuleDNS = gen.TaggedModuleDNS;
pub const TaggedModuleHTTPProxy = gen.TaggedModuleHTTPProxy;
pub const TaggedModuleIP = gen.TaggedModuleIP;
pub const TaggedModuleOnDemand = gen.TaggedModuleOnDemand;
pub const TaggedModuleOpenVPN = gen.TaggedModuleOpenVPN;
pub const TaggedModuleWireGuard = gen.TaggedModuleWireGuard;
pub const TunnelControllerOptions = gen.TunnelControllerOptions;
pub const TunnelRemoteInfoWrapper = gen.TunnelRemoteInfoWrapper;
pub const TunnelSnapshot = gen.TunnelSnapshot;
pub const TunnelSnapshotEnvironment = gen.TunnelSnapshotEnvironment;
pub const TunnelStatus = gen.TunnelStatus;
pub const UUID = uuid.UUID;
pub const WireGuardConfiguration = gen.WireGuardConfiguration;
pub const WireGuardErrorCode = gen.WireGuardErrorCode;
pub const WireGuardKey = manual.WireGuardKey;
pub const WireGuardLocalInterface = gen.WireGuardLocalInterface;
pub const WireGuardModule = gen.WireGuardModule;
pub const WireGuardRemoteInterface = gen.WireGuardRemoteInterface;

pub const CryptoFunctionTableError = error{UnsupportedCryptoBackend};

const supports_native_crypto_backend = builtin.os.tag == .windows or builtin.os.tag.isDarwin();

pub fn errorPairFormatZ(allocator: std.mem.Allocator, err_pair: PartoutErrorPair) error{OutOfMemory}![:0]u8 {
    if (err_pair.sub_code) |sub_code| {
        return allocator.printSentinel("{s}.{s}", .{ err_pair.code.raw(), sub_code }, 0);
    }
    return allocator.dupeSentinel(u8, err_pair.code.raw(), 0);
}

pub fn openVPNErrorPair(code: OpenVPNErrorCode) PartoutErrorPair {
    return .{ .code = .openVPN, .sub_code = code.raw() };
}

pub fn wireGuardErrorPair(code: WireGuardErrorCode) PartoutErrorPair {
    return .{ .code = .wireGuard, .sub_code = code.raw() };
}

pub fn defaultCryptoBackend() CryptoBackend {
    if (@hasDecl(crypto_c, "PARTOUT_CRYPTO_OPENSSL")) return .openssl;
    if (@hasDecl(crypto_c, "PARTOUT_CRYPTO_MBEDTLS")) {
        return if (supports_native_crypto_backend) .native else .mbedtls;
    }
    if (builtin.is_test) return .mock;
    @compileError("no default crypto backend is available");
}

pub fn cryptoFunctionTable(backend: CryptoBackend) CryptoFunctionTableError!crypto_c.pp_crypto_fnt {
    if (cryptoFunctionTableIfAvailable(backend)) |functions| return functions;

    const fallback = defaultCryptoBackend();
    log.writef(
        .notice,
        "Crypto backend {s} is unavailable, falling back to {s}",
        .{ @tagName(backend), @tagName(fallback) },
    );
    return cryptoFunctionTableIfAvailable(fallback) orelse error.UnsupportedCryptoBackend;
}

fn cryptoFunctionTableIfAvailable(backend: CryptoBackend) ?crypto_c.pp_crypto_fnt {
    return switch (backend) {
        .openssl => if (@hasDecl(crypto_c, "PARTOUT_CRYPTO_OPENSSL"))
            crypto_c.pp_crypto_fnt_openssl()
        else
            null,
        .mbedtls => if (@hasDecl(crypto_c, "PARTOUT_CRYPTO_MBEDTLS"))
            crypto_c.pp_crypto_fnt_mbedtls()
        else
            null,
        .native => if (supports_native_crypto_backend and @hasDecl(crypto_c, "PARTOUT_CRYPTO_MBEDTLS"))
            crypto_c.pp_crypto_fnt_native()
        else
            null,
        .mock => if (builtin.is_test)
            crypto_c.pp_crypto_fnt_mock()
        else
            null,
    };
}

pub const containsDefaultRoute = extensions.containsDefaultRoute;
pub const encodeModule = extensions.encodeModule;
pub const encodeModuleZ = extensions.encodeModuleZ;
pub const encodeProfile = extensions.encodeProfile;
pub const encodeProfileZ = extensions.encodeProfileZ;
pub const errorPairEqual = extensions.errorPairEqual;
pub const findActiveConnectionModule = extensions.findActiveConnectionModule;
pub const hasConnection = extensions.hasConnection;
pub const isActiveProfileModule = extensions.isActiveProfileModule;
pub const moduleCacheFilename = extensions.moduleCacheFilename;
pub const moduleId = extensions.moduleId;
pub const moduleType = extensions.moduleType;
pub const parseModule = extensions.parseModule;
pub const routesDefaultThroughVPN = extensions.routesDefaultThroughVPN;
pub const typeBuildsConnection = extensions.typeBuildsConnection;
