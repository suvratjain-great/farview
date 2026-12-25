#pragma once
// For tests of the route handlers: the HTTP front in the test's own process.
// The product has no such path; there it runs only in the sandboxed process.
#include "TailHTTP.h"
#include "net/HttpFront.h"
#include <memory>

namespace tv::http {

class InProcessTransport final : public Transport {
public:
    int listen(const std::string& address, int port, bool privatePeersOnly, Dispatch dispatch) override {
        front_ = std::make_unique<HttpFront>(std::move(dispatch), privatePeersOnly);
        return front_->bind(address.c_str(), port);
    }
    void serve() override {
        if (front_) front_->run();
    }
    void stop() override {
        if (front_) front_->stop();
    }

private:
    std::unique_ptr<HttpFront> front_;
};

inline std::shared_ptr<Transport> inProcessTransport() { return std::make_shared<InProcessTransport>(); }

}  // namespace tv::http
