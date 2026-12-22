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
    {1, "af91849ec28f3e8273d8256f3a5346ee2d74ddeb19d007d0e43e05786738ac728d12156cda988d1589e9cf5986794a27dda9e14d2afce9a9b9b480718f0f1ad4"},
    // ZHUIN-KEYS-END
};
