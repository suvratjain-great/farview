import AppKit
import Foundation

struct UpdateRelease: Equatable, Sendable {
    let version: String
    let notes: String
    let urls: [URL]
    let sha256: String
}

/// Farview does not update itself and contacts no update server. This keeps the
/// small surface the menus, window and local API expect; nothing here does any
/// network or file work. New versions are built from source (see macos/README.md).
@MainActor
final class AppUpdater {
    static let shared = AppUpdater()
    static let didChangeNotification = Notification.Name("FarviewAppUpdaterDidChange")

    enum State: Equatable {
        case idle
        case checking
        case available(UpdateRelease)
        case downloading(version: String, progress: Double)
        case verifying
        case installing
        case error(String)
    }

    let state: State = .idle
    var onStateChanged: (([String: Any]) -> Void)?

    var currentVersion: String {
        (Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String) ?? "dev"
    }

    func remoteStatusPayload() -> [String: Any] {
        ["current": currentVersion, "state": "idle"]
    }

    func installAvailableForRemote() -> Bool { false }
    func startAutomaticChecks() {}
    func checkIfStale(minInterval: TimeInterval = 5 * 60) {}
    func retryInstall() {}
    func presentAvailableUpdate(_ release: UpdateRelease) {}

    func checkForUpdates(
        manual: Bool,
        showAlerts: Bool = true,
        completion: (@MainActor (String?) -> Void)? = nil
    ) {
        completion?("Farview does not update itself. Build and install the new version from source.")
    }
}
