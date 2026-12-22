// Public keys that may sign update information (ECDSA P-256, X || Y in hex).
// Written by tools/update/new-key.ps1; the private key never leaves the maintainer's computer.
// An id is the `key=` line of zhuin-update.txt. Keep a spare key here so that a lost or leaked
// key can be replaced: programs already installed only know the keys they were built with.
#pragma once

struct UpdateKey {
  int id;
  const char* xy;  // 128 hex digits
};

// An empty list accepts no update at all.
inline constexpr UpdateKey kUpdateKeys[] = {
    // ZHUIN-KEYS-BEGIN
    {0, ""},
    // ZHUIN-KEYS-END
};
