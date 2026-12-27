// Who may connect and what they may do. These mirror the rules of the Windows
// host (HostPolicy.h, ConnectionSlots.h) and the Linux host (tr_direct_auth.c).
import Darwin
import Foundation

enum NetAddress {
    /// The address without brackets or an interface zone ("fe80::1%en0").
    static func strip(_ text: String) -> String {
        var value = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if value.hasPrefix("["), value.hasSuffix("]") {
            value = String(value.dropFirst().dropLast())
        }
        if let zone = value.firstIndex(of: "%") {
            value = String(value[..<zone])
        }
        return value
    }

    /// 4 bytes for IPv4 (also when IPv4-mapped), 16 for IPv6, nil if it is not an address.
    static func bytes(_ text: String) -> [UInt8]? {
        let value = strip(text)
        var v4 = in_addr()
        if inet_pton(AF_INET, value, &v4) == 1 {
            return withUnsafeBytes(of: v4) { Array($0) }
        }
        var v6 = in6_addr()
        guard inet_pton(AF_INET6, value, &v6) == 1 else { return nil }
        let raw: [UInt8] = withUnsafeBytes(of: v6) { Array($0) }
        if raw[0..<10].allSatisfy({ $0 == 0 }), raw[10] == 0xFF, raw[11] == 0xFF {
            return Array(raw[12..<16])
        }
        return raw
    }

    static func isLoopback(_ text: String) -> Bool {
        guard let b = bytes(text) else { return false }
        if b.count == 4 { return b[0] == 127 }
        return b[0..<15].allSatisfy({ $0 == 0 }) && b[15] == 1
    }

    /// Loopback, RFC 1918, CGNAT, link-local and IPv6 unique local addresses.
    static func isPrivate(_ text: String) -> Bool {
        guard let b = bytes(text) else { return false }
        if isLoopback(text) { return true }
        if b.count == 4 {
            if b[0] == 10 { return true }
            if b[0] == 172 && (b[1] & 0xF0) == 16 { return true }
            if b[0] == 192 && b[1] == 168 { return true }
            if b[0] == 100 && (b[1] & 0xC0) == 64 { return true }
            return b[0] == 169 && b[1] == 254
        }
        return (b[0] & 0xFE) == 0xFC || (b[0] == 0xFE && (b[1] & 0xC0) == 0x80)
    }

    /// Whether `text` is loopback or an address of one of this Mac's interfaces.
    /// Anything that cannot be determined counts as this Mac: the answer only
    /// ever takes rights away.
    static func isThisMachine(_ text: String) -> Bool {
        guard let wanted = bytes(text) else { return true }
        if isLoopback(text) { return true }
        var pointer: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&pointer) == 0, let first = pointer else { return true }
        defer { freeifaddrs(first) }
        var cursor: UnsafeMutablePointer<ifaddrs>? = first
        while let current = cursor {
            cursor = current.pointee.ifa_next
            guard let addr = current.pointee.ifa_addr,
                  addr.pointee.sa_family == UInt8(AF_INET) || addr.pointee.sa_family == UInt8(AF_INET6) else { continue }
            var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            guard getnameinfo(addr, socklen_t(addr.pointee.sa_len),
                              &host, socklen_t(host.count),
                              nil, 0, NI_NUMERICHOST) == 0 else { continue }
            if bytes(String(cString: host)) == wanted { return true }
        }
        return false
    }
}

/// A program running as the user here can read the local management key and
/// can reach the host through this Mac's own addresses, without holding the
/// Screen Recording or Accessibility permission itself. Neither may reach the
/// desktop.
struct HostAccessPolicy: Sendable {
    var restrictsThisMachine = true
    var isOwnAddress: @Sendable (String) -> Bool = { NetAddress.isThisMachine($0) }

    static let standard = HostAccessPolicy()
    /// For tests of the file and session machinery, which all run on one machine.
    static let unrestricted = HostAccessPolicy(restrictsThisMachine: false)

    /// The local management key manages this host; it cannot view or control it.
    static func localKeyMayUse(_ method: String, _ path: String) -> Bool {
        let read = method == "GET" || method == "HEAD"
        if !path.hasPrefix("/api/") { return read }
        if read {
            return ["/api/status", "/api/device", "/api/peers", "/api/control-state", "/api/displays"].contains(path)
                || path.hasPrefix("/api/displays/")
        }
        if method == "POST" {
            return ["/api/direct", "/api/wake", "/api/displays", "/api/update/check", "/api/update/install"].contains(path)
        }
        return method == "DELETE" && path.hasPrefix("/api/displays/")
    }

    /// What a request from one of this Mac's own addresses may do.
    static func thisMachineMayUse(_ method: String, _ path: String) -> Bool {
        let read = method == "GET" || method == "HEAD"
        if !path.hasPrefix("/api/") { return read }
        if method == "POST" { return path == "/api/wake" }
        return read && ["/api/status", "/api/device", "/api/peers", "/api/control-state", "/api/displays"].contains(path)
    }
}

/// Which HTTP connections may stay open, and which one gives way when they run
/// out. A connection is idle (waiting for, or sending, a request), unverified
/// (running a request nobody has authenticated) or authorized. When the table
/// is full the oldest connection in the lowest state is closed to admit the
/// newcomer. Authorized requests are never closed, so long transfers are not
/// interrupted; each client may only run a bounded number of them at once.
struct ConnectionSlots {
    enum State: Int {
        case idle = 0
        case unverified = 1
        case authorized = 2
    }

    static let capacity = 64
    /// From one remote address. Loopback (Tailscale Serve) is not capped by address.
    static let perSource = 32
    /// Authorized requests running for one client.
    static let perClient = 24
    /// Extra entries while closed connections unwind.
    static let closingSlack = 16

    private struct Entry {
        let id: UInt64
        var since: UInt64
        var state: State
        var closing: Bool
        let source: String
        var client: String
    }

    private var sequence: UInt64 = 0
    private var entries: [Entry] = []

    /// `source` is empty for loopback peers. Returns nil to refuse the new
    /// connection; `evict` names a connection the caller has to close.
    mutating func admit(source: String) -> (id: UInt64, evict: UInt64?)? {
        guard entries.count < Self.capacity + Self.closingSlack else { return nil }
        var live = 0
        var fromSource = 0
        for entry in entries where !entry.closing {
            live += 1
            if !source.isEmpty && entry.source == source { fromSource += 1 }
        }
        let sourceFull = !source.isEmpty && fromSource >= Self.perSource
        var evict: UInt64?
        if sourceFull || live >= Self.capacity {
            var victim: Int?
            for index in entries.indices {
                let entry = entries[index]
                if entry.closing || entry.state == .authorized { continue }
                if sourceFull && entry.source != source { continue }
                if let best = victim,
                   (entries[best].state.rawValue, entries[best].since) <= (entry.state.rawValue, entry.since) {
                    continue
                }
                victim = index
            }
            guard let victim else { return nil }
            entries[victim].closing = true
            evict = entries[victim].id
        }
        sequence += 1
        entries.append(Entry(id: sequence, since: sequence, state: .idle, closing: false, source: source, client: ""))
        return (sequence, evict)
    }

    mutating func running(_ id: UInt64) {
        move(id, to: .unverified)
    }

    mutating func idle(_ id: UInt64) {
        move(id, to: .idle)
        if let index = entries.firstIndex(where: { $0.id == id }) {
            entries[index].client = ""
        }
    }

    /// False if `client` already has its share of authorized requests running.
    /// An empty client (the local command line) is not capped.
    mutating func authorize(_ id: UInt64, client: String) -> Bool {
        guard entries.contains(where: { $0.id == id }) else { return false }
        if !client.isEmpty {
            let busy = entries.filter { $0.id != id && !$0.closing && $0.state == .authorized && $0.client == client }.count
            if busy >= Self.perClient { return false }
        }
        move(id, to: .authorized)
        if let index = entries.firstIndex(where: { $0.id == id }) {
            entries[index].client = client
        }
        return true
    }

    mutating func remove(_ id: UInt64) {
        entries.removeAll { $0.id == id }
    }

    private mutating func move(_ id: UInt64, to state: State) {
        guard let index = entries.firstIndex(where: { $0.id == id }), entries[index].state != state else { return }
        sequence += 1
        entries[index].state = state
        entries[index].since = sequence
    }
}

/// Failed Direct Network sign-ins, limited per source address and across all
/// addresses that have never signed in, so that changing or flooding source
/// addresses does not help.
struct DirectAuthLimiter {
    static let maxFailures = 5
    static let globalMaxFailures = 30
    static let window: TimeInterval = 60
    static let maxTracked = 128
    static let maxTrusted = 16

    private struct Source {
        var failures: Int
        var start: Date
    }

    private var sources: [String: Source] = [:]
    private var trusted: [String] = []
    private var globalFailures = 0
    private var globalStart = Date.distantPast

    /// Seconds to wait before this source may try again, or nil. Only attempts
    /// with a token (not a cookie) are subject to the global budget.
    func retryAfter(_ ip: String, tokenAttempt: Bool, now: Date = Date()) -> Int? {
        if let source = sources[ip], source.failures >= Self.maxFailures,
           now.timeIntervalSince(source.start) < Self.window {
            return Self.wait(since: source.start, now: now)
        }
        if tokenAttempt, globalFailures >= Self.globalMaxFailures,
           now.timeIntervalSince(globalStart) < Self.window, !trusted.contains(ip) {
            return Self.wait(since: globalStart, now: now)
        }
        return nil
    }

    private static func wait(since start: Date, now: Date) -> Int {
        let remaining = Int(ceil(window - now.timeIntervalSince(start)))
        return max(1, min(Int(window), remaining))
    }

    mutating func recordFailure(_ ip: String, now: Date = Date()) {
        if globalFailures == 0 || now.timeIntervalSince(globalStart) >= Self.window {
            globalStart = now
            globalFailures = 0
        }
        let overBudget = globalFailures >= Self.globalMaxFailures
        if !overBudget { globalFailures += 1 }
        if var source = sources[ip], now.timeIntervalSince(source.start) < Self.window {
            source.failures += 1
            sources[ip] = source
            return
        }
        // Past the global budget new sources are refused anyway: do not let
        // them push tracked sources out of the table.
        if overBudget && !trusted.contains(ip) { return }
        if sources[ip] == nil && sources.count >= Self.maxTracked {
            sources = sources.filter { now.timeIntervalSince($0.value.start) < Self.window }
            if sources.count >= Self.maxTracked,
               let oldest = sources.min(by: { $0.value.start < $1.value.start })?.key {
                sources[oldest] = nil
            }
        }
        sources[ip] = Source(failures: 1, start: now)
    }

    mutating func recordSuccess(_ ip: String) {
        sources[ip] = nil
        if !trusted.contains(ip) {
            trusted.append(ip)
            if trusted.count > Self.maxTrusted { trusted.removeFirst() }
        }
    }
}
