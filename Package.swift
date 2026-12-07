// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "AirPlayTabMac",
    platforms: [
        .macOS(.v14)
    ],
    products: [
        .executable(name: "AirPlayTabMac", targets: ["AirPlayTabMac"])
    ],
    targets: [
        .target(
            name: "CUxPlay",
            path: "Sources/CUxPlay",
            exclude: ["src/mdnsd", "LICENSES"],
            sources: ["src"],
            publicHeadersPath: "include",
            cSettings: [
                .define("EXTERNAL_DNS_SD"),
                .define("UXPLAY_HAVE_APPLE_P2P"),
                .define("NOHOLD"),
                .define("PLIST_210"),
                .define("PLIST_230"),
                .define("OPENSSL_API_COMPAT", to: "0x10101000L"),
                .headerSearchPath("src"),
                .headerSearchPath("src/playfair"),
                .headerSearchPath("src/fairplay_v2"),
                .headerSearchPath("src/llhttp"),
                .headerSearchPath("src/dns_sd"),
                .unsafeFlags([
                    "-I/opt/homebrew/opt/openssl@3/include",
                    "-I/opt/homebrew/opt/libplist/include",
                    "-Wno-deprecated-declarations"
                ])
            ],
            linkerSettings: [
                .unsafeFlags([
                    "/opt/homebrew/opt/openssl@3/lib/libcrypto.a",
                    "/opt/homebrew/opt/libplist/lib/libplist-2.0.a"
                ])
            ]
        ),
        .executableTarget(
            name: "AirPlayTabMac",
            dependencies: ["CUxPlay"],
            path: "Sources/AirPlayTabMac",
            swiftSettings: [
                .swiftLanguageMode(.v5)
            ],
            linkerSettings: [
                .linkedFramework("AppKit"),
                .linkedFramework("SwiftUI"),
                .linkedFramework("AVFoundation"),
                .linkedFramework("CoreMedia"),
                .linkedFramework("VideoToolbox"),
                .linkedFramework("AudioToolbox"),
                .linkedFramework("QuartzCore")
            ]
        )
    ]
)
