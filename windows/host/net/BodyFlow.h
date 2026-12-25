#pragma once
// Flow control for HTTP bodies that cross between the host and its network
// process. No Windows headers: unit-tested on any platform
// (windows/tests/test_body_flow.cpp).
//
// The sender (the host for a response, the network process for a request body)
// has a few chunks on their way before it waits for the receiver's one-byte
// acknowledgements. Waiting after every chunk made each of them cost a round
// trip between the two processes, with neither working while the other did.

namespace tv::net {

// Response chunks on their way. Small: they are past the host's transfer pacer,
// so they are what still goes out after it slows a download for the video.
inline constexpr unsigned kResponseWindow = 2;
// Request body chunks on their way.
inline constexpr unsigned kRequestWindow = 4;

enum class Ack { Accepted, Refused, Broken };

class SendWindow {
public:
    explicit SendWindow(unsigned size) : size_(size) {}
    // Call before each chunk; waits while the window is full. False once a chunk
    // was refused or the pipe broke: send nothing more.
    template <class Read>
    bool open(Read&& read) {
        while (!stopped_ && outstanding_ >= size_) take(read);
        if (stopped_) return false;
        ++outstanding_;
        return true;
    }
    // Call after the last chunk, so that no acknowledgement is left to be taken
    // for the next message. False if any chunk was refused.
    template <class Read>
    bool drain(Read&& read) {
        while (outstanding_) take(read);
        return !stopped_;
    }

private:
    template <class Read>
    void take(Read& read) {
        const Ack ack = read();
        if (ack == Ack::Broken) {
            outstanding_ = 0;
            stopped_ = true;
            return;
        }
        --outstanding_;
        if (ack == Ack::Refused) stopped_ = true;
    }
    const unsigned size_;
    unsigned outstanding_ = 0;
    bool stopped_ = false;
};

// The receiving end. A sender that keeps to its window can have at most
// size - 1 more chunks on their way when one is refused; more breaks the
// protocol.
class ReceiveWindow {
public:
    explicit ReceiveWindow(unsigned size) : late_(size - 1) {}
    // Call for each chunk that arrives. False if it is one too many.
    bool arrived() {
        if (!refused_) return true;
        if (!late_) return false;
        --late_;
        return true;
    }
    void refuse() { refused_ = true; }
    bool refused() const { return refused_; }

private:
    unsigned late_;
    bool refused_ = false;
};

}  // namespace tv::net
