#pragma once

#include <functional>
#include <string>
#include <vector>

namespace bro::platform::desktop {

/// Requests single-instance lock for the given identifier.
/// If an instance is already running, forwards currentArgs to it and returns false.
/// If this is the first instance, starts IPC listener and returns true.
/// When subsequent instances forward their arguments, onInstanceCallback is invoked.
/// With `forward` false, an owner elsewhere is left alone: nothing is sent and
/// the answer is false at once. That is a running instance taking the channel
/// back (bro.app.claimInstance), which has nothing to hand over.
bool requestSingleInstance(
    const std::string& name,
    const std::vector<std::string>& currentArgs,
    std::function<void(const std::vector<std::string>& args)> onInstanceCallback,
    bool forward = true
);

/// The first half of shutdownSingleInstance, for an instance that begins to
/// close: launches are answered no more, and wait for the name to be free.
void stopAnsweringInstances();

/// Shuts down single-instance IPC server and releases lock.
void shutdownSingleInstance();

/// Dispatches any pending single-instance forwarded arguments on the main thread.
void pumpSingleInstanceEvents();

/// Test simulation helper: forwards args as if another instance just launched.
bool simulateSingleInstanceMessage(const std::string& name, const std::vector<std::string>& args);

} // namespace bro::platform::desktop
