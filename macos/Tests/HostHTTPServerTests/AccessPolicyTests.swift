import Foundation
import XCTest
@testable import Farview

final class AccessPolicyTests: XCTestCase {
    func testLocalKeyManagesTheHostButCannotReachTheDesktop() {
        for (method, path) in [
            ("GET", "/"), ("GET", "/api/status"), ("GET", "/api/peers"), ("POST", "/api/direct"),
            ("POST", "/api/wake"), ("POST", "/api/displays"), ("DELETE", "/api/displays/1"),
            ("POST", "/api/update/check"), ("POST", "/api/update/install"),
        ] {
            XCTAssertTrue(HostAccessPolicy.localKeyMayUse(method, path), "\(method) \(path)")
        }
        for (method, path) in [
            ("POST", "/api/offer"), ("GET", "/api/clipboard"), ("POST", "/api/clipboard"),
            ("GET", "/api/files/download"), ("POST", "/api/files/upload"), ("POST", "/api/drop-target"),
            ("GET", "/api/sessions/x/stats"), ("POST", "/api/displays/virtual/mode"),
        ] {
            XCTAssertFalse(HostAccessPolicy.localKeyMayUse(method, path), "\(method) \(path)")
        }
    }

    func testThisMachineMayOnlyLookAtStatus() {
        for (method, path) in [("GET", "/"), ("GET", "/api/status"), ("GET", "/api/displays"), ("POST", "/api/wake")] {
            XCTAssertTrue(HostAccessPolicy.thisMachineMayUse(method, path), "\(method) \(path)")
        }
        for (method, path) in [
            ("POST", "/api/offer"), ("GET", "/api/clipboard"), ("POST", "/api/direct"),
            ("GET", "/api/files/download"), ("POST", "/api/files/upload"),
        ] {
            XCTAssertFalse(HostAccessPolicy.thisMachineMayUse(method, path), "\(method) \(path)")
        }
    }

    func testPrivateAndOwnAddresses() {
        for ip in [
            "127.0.0.1", "::1", "10.1.2.3", "172.16.0.1", "172.31.255.255", "192.168.1.1", "100.64.0.1",
            "100.127.255.255", "169.254.1.1", "fe80::1%en0", "fd7a:115c:a1e0::1", "::ffff:192.168.1.1",
        ] {
            XCTAssertTrue(NetAddress.isPrivate(ip), ip)
        }
        for ip in ["8.8.8.8", "172.32.0.1", "100.128.0.1", "100.63.255.255", "2001:db8::1", "host.example", ""] {
            XCTAssertFalse(NetAddress.isPrivate(ip), ip)
        }
        XCTAssertTrue(NetAddress.isThisMachine("127.0.0.1"))
        XCTAssertTrue(NetAddress.isThisMachine("::1"))
        XCTAssertTrue(NetAddress.isThisMachine("not an address"))
        XCTAssertFalse(NetAddress.isThisMachine("203.0.113.7"))
        for interface in DirectNetwork.interfaces() {
            XCTAssertTrue(NetAddress.isThisMachine(interface.address), interface.address)
        }
    }

    func testFullConnectionTableEvictsTheOldestIdleConnection() throws {
        var slots = ConnectionSlots()
        var ids: [UInt64] = []
        for _ in 0..<ConnectionSlots.capacity {
            ids.append(try XCTUnwrap(slots.admit(source: "")).id)
        }
        slots.running(ids[0])
        let next = try XCTUnwrap(slots.admit(source: ""))
        XCTAssertEqual(next.evict, ids[1])
    }

    func testAuthorizedConnectionsAreNeverEvicted() throws {
        var slots = ConnectionSlots()
        for _ in 0..<ConnectionSlots.capacity {
            let id = try XCTUnwrap(slots.admit(source: "")).id
            XCTAssertTrue(slots.authorize(id, client: ""))
        }
        XCTAssertNil(slots.admit(source: ""))
    }

    func testPerSourceAndPerClientCaps() throws {
        var slots = ConnectionSlots()
        var ids: [UInt64] = []
        for _ in 0..<ConnectionSlots.perSource {
            ids.append(try XCTUnwrap(slots.admit(source: "192.168.1.5")).id)
        }
        XCTAssertEqual(try XCTUnwrap(slots.admit(source: "192.168.1.5")).evict, ids[0])
        XCTAssertNil(try XCTUnwrap(slots.admit(source: "192.168.1.6")).evict)

        for index in 1...ConnectionSlots.perClient {
            XCTAssertTrue(slots.authorize(ids[index], client: "a"))
        }
        XCTAssertFalse(slots.authorize(ids[ConnectionSlots.perClient + 1], client: "a"))
        XCTAssertTrue(slots.authorize(ids[ConnectionSlots.perClient + 1], client: "b"))
    }

    func testSignInLimitsPerSourceAndAcrossSources() {
        var limiter = DirectAuthLimiter()
        let now = Date()
        limiter.recordSuccess("192.168.1.2")
        for _ in 0..<4 { limiter.recordFailure("192.168.1.3", now: now) }
        XCTAssertNil(limiter.retryAfter("192.168.1.3", tokenAttempt: true, now: now))
        limiter.recordFailure("192.168.1.3", now: now)
        XCTAssertEqual(limiter.retryAfter("192.168.1.3", tokenAttempt: true, now: now), 60)

        for index in 0..<30 { limiter.recordFailure("10.0.0.\(index)", now: now) }
        XCTAssertNotNil(limiter.retryAfter("10.0.1.1", tokenAttempt: true, now: now))
        // Cookies are not subject to the global budget, nor is a source that has signed in.
        XCTAssertNil(limiter.retryAfter("10.0.1.1", tokenAttempt: false, now: now))
        XCTAssertNil(limiter.retryAfter("192.168.1.2", tokenAttempt: true, now: now))
        XCTAssertNil(limiter.retryAfter("10.0.1.1", tokenAttempt: true, now: now.addingTimeInterval(61)))
    }

    func testServerRefusesControlFromThisMacAndServesLanguagePacks() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("Farview-policy-\(UUID())")
        defer { try? FileManager.default.removeItem(at: root) }
        let webRoot = root.appendingPathComponent("web")
        try FileManager.default.createDirectory(
            at: webRoot.appendingPathComponent("i18n"), withIntermediateDirectories: true)
        try Data("<!doctype html>".utf8).write(to: webRoot.appendingPathComponent("index.html"))
        try Data("<!doctype html>".utf8).write(to: webRoot.appendingPathComponent("about.html"))
        try Data("{}".utf8).write(to: webRoot.appendingPathComponent("i18n/zh-Hans.json"))

        let server = HostHTTPServer(
            webRoot: webRoot,
            port: 0,
            handler: { _ in try .json(["ok": true]) },
            createUpload: { _, _, _, _, _, _ in throw PlatformError("unused", status: 500) },
            downloadLookup: { _ in nil },
            tailscaleProxyVerifier: { _, _, _ in true },
            accessPolicy: HostAccessPolicy(isOwnAddress: { $0 == "100.64.0.10" })
        )
        let task = Task { try await server.run() }
        defer { task.cancel() }
        try await server.waitUntilListening()
        let boundPort = await server.listeningPort
        let port = try XCTUnwrap(boundPort)
        await server.setRemoteURL(URL(string: "https://mac.ts.net:7443"))

        func send(_ method: String, _ path: String, from address: String) throws -> Int {
            let client = try TCPClient(port: port)
            try client.write("\(method) \(path) HTTP/1.1\r\nHost: mac.ts.net:7443\r\n"
                + "X-Forwarded-For: \(address)\r\nOrigin: https://mac.ts.net:7443\r\nContent-Length: 0\r\n\r\n")
            return try client.response().status
        }

        XCTAssertEqual(try send("GET", "/api/status", from: "100.64.0.10"), 200)
        XCTAssertEqual(try send("POST", "/api/offer", from: "100.64.0.10"), 403)
        XCTAssertEqual(try send("GET", "/api/clipboard", from: "100.64.0.10"), 403)
        XCTAssertEqual(try send("POST", "/api/offer", from: "100.64.0.99"), 200)

        XCTAssertEqual(try send("GET", "/about.html", from: "100.64.0.99"), 200)
        XCTAssertEqual(try send("GET", "/i18n/zh-Hans.json", from: "100.64.0.99"), 200)
        XCTAssertEqual(try send("GET", "/i18n/../index.html", from: "100.64.0.99"), 404)

        await server.stop()
        _ = await task.result
    }

    func testCookieKeySurvivesARestart() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("Farview-cookie-\(UUID())")
        defer { try? FileManager.default.removeItem(at: root) }
        let keyURL = root.appendingPathComponent("cfg/direct.key")
        func make(_ url: URL?) -> HostHTTPServer {
            HostHTTPServer(
                webRoot: root,
                port: 0,
                handler: { _ in try .json(["ok": true]) },
                createUpload: { _, _, _, _, _, _ in throw PlatformError("unused", status: 500) },
                downloadLookup: { _ in nil },
                cookieKeyURL: url
            )
        }
        let token = "0123456789abcdef0123456789abcdef"
        let first = await make(keyURL).directCookieValue(for: token)
        let second = await make(keyURL).directCookieValue(for: token)
        let unrelated = await make(nil).directCookieValue(for: token)
        XCTAssertEqual(first.count, 64)
        XCTAssertEqual(first, second)
        XCTAssertNotEqual(first, unrelated)
    }
}
