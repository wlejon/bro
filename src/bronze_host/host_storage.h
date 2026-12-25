#pragma once

#include <optional>
#include <string>

namespace bro::bronze_host {

void reloadHostStorage(const std::string& basePath);
void flushHostStorage();
// What is held of the storage in `folder` (Compartment::storageFolder, with /
// for separators) is dropped, unsaved: the folder is going.
void forgetHostStorage(const std::string& folder);

// Told of every change a document makes to its localStorage or sessionStorage,
// in its realm, as it makes it: no key for clear(), no old value for a new
// item, no value for one that is gone. One at a time; null: nobody.
using StorageWatcher = void (*)(bool session, const std::optional<std::string>& key,
                                const std::optional<std::string>& oldValue, const std::optional<std::string>& value);
void setStorageWatcher(StorageWatcher watcher);

}  // namespace bro::bronze_host
