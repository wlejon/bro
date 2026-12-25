#pragma once

// caches: CacheStorage and Cache (js/cache_storage.js) over files in the
// app's storage folder, `.caches/`:
//
//   .caches/index.json     the caches in the order they were made: number -> name
//   .caches/<number>/<id>  one entry: a header line of JSON (the request's URL,
//                          method and headers, the response's status and
//                          headers), a newline, and the body
//
// An entry is written beside its name and renamed over it, so a file there is
// whole. What the entries are is read once per process, from their headers;
// bodies are read when a match asks for them. Every document and worker of
// the app shares the one table, under a mutex.

namespace bro::bronze_host {

void installCacheStorageModule();

}  // namespace bro::bronze_host
