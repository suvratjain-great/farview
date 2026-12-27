import Foundation
import Network

final class HTTPStream: NWProtocolFramerImplementation {
    static let label = "Farview.HTTPStream"
    static let definition = NWProtocolFramer.Definition(implementation: HTTPStream.self)

    private let message: NWProtocolFramer.Message

    required init(framer: NWProtocolFramer.Instance) { message = NWProtocolFramer.Message(instance: framer) }
    func start(framer: NWProtocolFramer.Instance) -> NWProtocolFramer.StartResult {
        framer.passThroughOutput()
        return .ready
    }
    func handleInput(framer: NWProtocolFramer.Instance) -> Int {
        while true {
            var count = 0
            var complete = false
            _ = framer.parseInput(minimumIncompleteLength: 1, maximumLength: 65536) { buffer, end in
                count = buffer?.count ?? 0
                complete = end
                return 0
            }
            guard count > 0 else {
                if complete { _ = framer.deliverInputNoCopy(length: 0, message: message, isComplete: true) }
                return 1
            }
            guard framer.deliverInputNoCopy(length: count, message: message, isComplete: false) else { return 0 }
        }
    }
    func handleOutput(framer: NWProtocolFramer.Instance, message: NWProtocolFramer.Message, messageLength: Int, isComplete: Bool) {}
    func wakeup(framer: NWProtocolFramer.Instance) {}
    func stop(framer: NWProtocolFramer.Instance) -> Bool { true }
    func cleanup(framer: NWProtocolFramer.Instance) {}
}


// Which signal tells a server that a peer reset while a send is blocked on a full window?
func run(_ variant: String, port: UInt16) {
    let start = Date()
    func log(_ m: String) { print("[\(variant)] \(String(format: "%.2f", Date().timeIntervalSince(start))) \(m)"); fflush(stdout) }
    let queue = DispatchQueue(label: variant)
    let parameters = NWParameters.tcp
    if variant.hasPrefix("framer") {
        parameters.defaultProtocolStack.applicationProtocols.insert(NWProtocolFramer.Options(definition: HTTPStream.definition), at: 0)
    }
    parameters.requiredLocalEndpoint = .hostPort(host: "127.0.0.1", port: NWEndpoint.Port(rawValue: port)!)
    let listener = try! NWListener(using: parameters)
    var server: NWConnection?
    var sent = 0
    func pump(_ c: NWConnection) {
        c.send(content: Data(count: 65536), completion: .contentProcessed { error in
            if let error { log("send failed: \(error) after \(sent) bytes"); return }
            sent += 65536
            if sent < 64 << 20 { pump(c) } else { log("all sent") }
        })
    }
    listener.newConnectionHandler = { c in
        server = c
        c.stateUpdateHandler = { log("state \($0)") }
        c.viabilityUpdateHandler = { log("viable \($0)") }
        c.start(queue: queue)
        c.receive(minimumIncompleteLength: 1, maximumLength: 65536) { data, _, complete, error in
            log("request \(data?.count ?? 0) bytes")
            pump(c)
            if variant.hasSuffix("receive-while-sending") {
                c.receive(minimumIncompleteLength: 1, maximumLength: 65536) { data, _, complete, error in
                    log("second receive: \(data?.count ?? 0) bytes, complete \(complete), error \(String(describing: error))")
                }
            }
        }
    }
    listener.start(queue: queue)
    Thread.sleep(forTimeInterval: 0.5)
    let fd = socket(AF_INET, SOCK_STREAM, 0)
    var address = sockaddr_in()
    address.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
    address.sin_family = sa_family_t(AF_INET)
    address.sin_port = port.bigEndian
    address.sin_addr.s_addr = inet_addr("127.0.0.1")
    let connected = withUnsafePointer(to: &address) {
        $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) }
    }
    log("connect \(connected)")
    _ = write(fd, "x", 1)
    Thread.sleep(forTimeInterval: 1)
    var linger = linger(l_onoff: 1, l_linger: 0)
    setsockopt(fd, SOL_SOCKET, SO_LINGER, &linger, socklen_t(MemoryLayout.size(ofValue: linger)))
    log("resetting after \(sent) bytes queued")
    close(fd)
    Thread.sleep(forTimeInterval: 15)
    log("end; state \(String(describing: server?.state))")
    server?.cancel()
    listener.cancel()
    Thread.sleep(forTimeInterval: 0.5)
}
run("framer-send-only", port: 47813)
run("framer-receive-while-sending", port: 47814)
