#pragma once

#include <cstdint>
#include <cstdio>

inline void formatHydrationEventId(uint64_t mac, uint64_t bootNonce, uint32_t sequence,
                                   char (&id)[49]) {
  std::snprintf(id, sizeof(id), "%012llx-%016llx-%08lx",
                static_cast<unsigned long long>(mac),
                static_cast<unsigned long long>(bootNonce),
                static_cast<unsigned long>(sequence));
}
