#include "level_edge.h"

#include <cassert>

int main() {
  LevelEdgeDebouncer debouncer(50);
  debouncer.reset(false);
  bool level = false;

  // No edge, no event, even when the raw level differs.
  assert(!debouncer.poll(1000, true, level));

  // A real rise is reported only after the pin has been quiet for 50 ms.
  assert(!debouncer.hasPendingEdge());
  debouncer.onEdge(1000);
  assert(debouncer.hasPendingEdge());
  assert(!debouncer.poll(999, true, level));  // The ISR ran after loop() captured its time.
  assert(!debouncer.poll(1020, true, level));
  assert(debouncer.poll(1050, true, level) && level);
  assert(!debouncer.hasPendingEdge());
  assert(!debouncer.poll(1100, true, level));  // Reported once.

  // A bouncing probe: edges keep restarting the settle time.
  debouncer.onEdge(2000);
  debouncer.onEdge(2030);
  debouncer.onEdge(2060);
  assert(!debouncer.poll(2100, false, level));
  assert(debouncer.poll(2110, false, level) && !level);

  // A splash that returns to the old level produces no event.
  debouncer.onEdge(3000);
  debouncer.onEdge(3010);
  assert(!debouncer.poll(3100, false, level));
  assert(!debouncer.poll(3200, false, level));

  // An edge after reset() is still seen, and reset() drops edges that came before it.
  debouncer.onEdge(4000);
  debouncer.reset(false);
  assert(!debouncer.poll(4100, true, level));
  debouncer.onEdge(5000);
  assert(debouncer.poll(5050, true, level) && level);

  // millis() wrap-around does not break the settle check.
  debouncer.onEdge(0xFFFFFFF0u);
  assert(!debouncer.poll(10, false, level));
  assert(debouncer.poll(0x40, false, level) && !level);
  return 0;
}
