#pragma once
#include <functional>
#include <string>

// The network part of zhuin_update.exe: plain HTTPS GET requests to the project's GitHub releases.
// No cookies, no identifiers and no version number are sent.

std::wstring UpdateBaseUrl();  // <repo>/releases, without the last slash

// GET into memory (at most `max` bytes). False when the server cannot be reached; else *status.
bool HttpGet(const std::wstring& url, size_t max, std::string* body, int* status);

// GET into `path`, continuing a file left by an interrupted download. `progress` gets the bytes so
// far. "" or an error code (net, disk). The caller checks size and checksum.
std::wstring HttpDownload(const std::wstring& url, const std::wstring& path, unsigned long long size,
                          const std::function<void(unsigned long long)>& progress);

bool NetworkMetered();  // Windows says the connection is paid for by use
