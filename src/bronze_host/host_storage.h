#pragma once

#include <string>

namespace bro::bronze_host {

void reloadHostStorage(const std::string& basePath);
void flushHostStorage();
// What is held of the storage in `folder` (Compartment::storageFolder, with /
// for separators) is dropped, unsaved: the folder is going.
void forgetHostStorage(const std::string& folder);

}  // namespace bro::bronze_host
