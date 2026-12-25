#pragma once

// What a client's side and a service worker's own share (host_service_worker.cpp).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_worker_msg.h"

#include <memory>
#include <span>
#include <string>

namespace bro::bronze_host {

// The natives js/service_worker.js calls wherever it runs: on, update,
// unregister, post.
void addServiceWorkerNatives(ObjectBuilder& natives);

// (args[at], args[at + 1] the transfer list) as a message. Throws what cannot
// be cloned into the program.
std::shared_ptr<Message> messageOfArgs(std::span<const Value> args, size_t at);

// A buffer's bytes, and back: null for none.
std::shared_ptr<const std::string> serviceWorkerBytes(Value v);
Value serviceWorkerBuffer(const std::shared_ptr<const std::string>& bytes);

}  // namespace bro::bronze_host
