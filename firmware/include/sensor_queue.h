#pragma once

#include "sensor_uart.h"

#include <cstddef>
#include <cstdint>

class SensorQueueStorage {
public:
  static constexpr size_t sectorSize = 4096;

  virtual ~SensorQueueStorage() = default;
  virtual size_t size() const = 0;
  virtual bool read(size_t offset, void* data, size_t length) = 0;
  virtual bool write(size_t offset, const void* data, size_t length) = 0;
  virtual bool eraseSector(size_t offset) = 0;
};

struct SensorReading {
  uint64_t sequence;
  int64_t capturedAt;  // Unix seconds, or 0 if the clock is not synchronized.
  float value;
  SensorKind sensor;
  uint8_t nodeId;     // 0 = gateway; older Flash records read as 0 because this byte was padding.
  uint16_t reserved;  // Always 0; keeps the record at 24 bytes without hidden padding.
};

enum class QueueAppend { Stored, DroppedOldest, Failed };

// Access to a queue shared between tasks must be serialized by the caller.
class SensorQueue {
public:
  explicit SensorQueue(SensorQueueStorage& storage) : flash(storage) {}

  bool begin(uint64_t freshSequenceSeed = 0) {
    ready = false;
    if (flash.size() < 2 * sectorSize || flash.size() % sectorSize != 0) return false;
    slotCount = flash.size() / sizeof(Slot);
    uint64_t newest = 0;
    Slot page[16];
    for (size_t offset = 0; offset < flash.size(); offset += sizeof(page)) {
      if (!flash.read(offset, page, sizeof(page))) return false;
      for (size_t i = 0; i < sizeof(page) / sizeof(page[0]); ++i) {
        const Slot& slot = page[i];
        if (valid(slot) && slot.reading.sequence > newest &&
            slotOffset(slot.reading.sequence) == offset + i * sizeof(Slot)) {
          newest = slot.reading.sequence;
        }
      }
    }
    if (newest == 0) {
      // Start at a sector boundary so the first append can erase any torn data.
      // Leave the upper half of the sequence range available for later appends.
      constexpr uint64_t slotsPerSector = sectorSize / sizeof(Slot);
      nextSequence = (freshSequenceSeed & (UINT64_MAX / 2) & ~(slotsPerSector - 1)) + 1;
      head = nextSequence;
    } else {
      nextSequence = newest + 1;
      head = oldestRetained();
    }
    ready = true;
    return true;
  }

  QueueAppend append(SensorKind sensor, float value, int64_t capturedAt, uint8_t nodeId = gatewayNodeId) {
    if (!ready || !validSensorValue(sensor, value)) return QueueAppend::Failed;
    const uint64_t previousFloor = oldestRetained();
    for (uint64_t candidate = nextSequence;; ++candidate) {
      const size_t offset = slotOffset(candidate);
      if (offset % sectorSize == 0) {
        // One sector is kept outside logical capacity so erasing it never
        // destroys any reading that is still part of the queue.
        if (!flash.eraseSector(offset)) return QueueAppend::Failed;
      } else {
        Slot slot;
        if (!flash.read(offset, &slot, sizeof(slot))) return QueueAppend::Failed;
        if (!erased(slot)) {
          // A write interrupted by a restart can leave a partially written slot.
          continue;
        }
      }

      const SensorReading reading{candidate, capturedAt, value, sensor, nodeId, 0};
      const Slot slot{reading, checksum(reading), erasedWord};
      if (!flash.write(offset, &slot, offsetof(Slot, acknowledged))) return QueueAppend::Failed;
      nextSequence = candidate + 1;
      break;
    }

    bool dropped = false;
    const uint64_t floor = oldestRetained();
    for (uint64_t sequence = head > previousFloor ? head : previousFloor; sequence < floor; ++sequence) {
      Slot old;
      if (readSlot(sequence, old) && old.acknowledged != 0) dropped = true;
    }
    if (head < floor) head = floor;
    return dropped ? QueueAppend::DroppedOldest : QueueAppend::Stored;
  }

  bool peek(SensorReading& reading) {
    return peekBatch(&reading, 1) == 1;
  }

  size_t peekBatch(SensorReading* readings, size_t limit) {
    if (!ready) return 0;
    if (head < oldestRetained()) head = oldestRetained();
    size_t count = 0;
    for (uint64_t sequence = head; sequence < nextSequence && count < limit; ++sequence) {
      Slot slot;
      if (!flash.read(slotOffset(sequence), &slot, sizeof(slot))) break;
      if (slot.reading.sequence == sequence && valid(slot) && slot.acknowledged != 0) {
        readings[count++] = slot.reading;
      } else if (count == 0) {
        ++head;
      }
    }
    return count;
  }

  bool acknowledge(uint64_t sequence) {
    if (!ready) return false;
    if (sequence < oldestRetained()) return true;  // May expire while its POST is in flight.
    SensorReading first;
    if (!peek(first) || sequence != first.sequence) return false;
    Slot slot;
    if (!readSlot(sequence, slot)) return false;
    const uint32_t acknowledged = 0;
    const size_t offset = slotOffset(sequence) + offsetof(Slot, acknowledged);
    if (!flash.write(offset, &acknowledged, sizeof(acknowledged))) return false;
    ++head;
    return true;
  }

private:
  struct Slot {
    SensorReading reading;
    uint32_t crc;
    uint32_t acknowledged;
  };
  static_assert(sizeof(SensorReading) == 24 && sizeof(Slot) == 32,
                "The flash record layout must remain stable");
  static constexpr uint32_t erasedWord = UINT32_MAX;
  static constexpr size_t sectorSize = SensorQueueStorage::sectorSize;

  static uint32_t checksum(const SensorReading& reading) {
    uint32_t crc = 0xffffffff;
    const auto* bytes = reinterpret_cast<const uint8_t*>(&reading);
    for (size_t i = 0; i < sizeof(reading); ++i) {
      crc ^= bytes[i];
      for (int bit = 0; bit < 8; ++bit) {
        crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
      }
    }
    return ~crc;
  }

  static bool erased(const Slot& slot) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(&slot);
    for (size_t i = 0; i < sizeof(slot); ++i) {
      if (bytes[i] != 0xff) return false;
    }
    return true;
  }

  static bool valid(const Slot& slot) {
    return slot.reading.sequence != 0 && slot.reading.sequence != UINT64_MAX &&
           validSensorValue(slot.reading.sensor, slot.reading.value) &&
           slot.crc == checksum(slot.reading);
  }

  bool readSlot(uint64_t sequence, Slot& slot) {
    return flash.read(slotOffset(sequence), &slot, sizeof(slot)) &&
           slot.reading.sequence == sequence && valid(slot);
  }

  size_t slotOffset(uint64_t sequence) const {
    return ((sequence - 1) % slotCount) * sizeof(Slot);
  }

  uint64_t oldestRetained() const {
    const size_t capacity = slotCount - sectorSize / sizeof(Slot);
    return nextSequence > capacity ? nextSequence - capacity : 1;
  }

  SensorQueueStorage& flash;
  size_t slotCount = 0;
  uint64_t nextSequence = 1;
  uint64_t head = 1;
  bool ready = false;
};
