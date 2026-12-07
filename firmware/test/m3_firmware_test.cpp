#include "sensor_queue.h"
#include "sensor_uart.h"
#include "tds.h"

#include <cassert>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

class TestFlash : public SensorQueueStorage {
public:
  explicit TestFlash(size_t sectors) : bytes(sectors * sectorSize, 0xff) {}

  size_t size() const override { return bytes.size(); }

  bool read(size_t offset, void* data, size_t length) override {
    assert(offset + length <= size());
    std::memcpy(data, bytes.data() + offset, length);
    return true;
  }

  bool write(size_t offset, const void* data, size_t length) override {
    assert(offset + length <= size());
    const auto* input = static_cast<const uint8_t*>(data);
    const size_t limit = interruptWrite ? length / 2 : length;
    for (size_t i = 0; i < limit; ++i) {
      assert((bytes[offset + i] & input[i]) == input[i]);
      bytes[offset + i] = input[i];
    }
    const bool complete = !interruptWrite;
    interruptWrite = false;
    return complete;
  }

  bool eraseSector(size_t offset) override {
    assert(offset % sectorSize == 0 && offset + sectorSize <= size());
    std::memset(bytes.data() + offset, 0xff, sectorSize);
    return true;
  }

  bool interruptWrite = false;

private:
  std::vector<uint8_t> bytes;
};

void replaysOnlyUnacknowledgedReadingsAfterRestart() {
  TestFlash flash(2);
  SensorQueue queue(flash);
  assert(queue.begin());
  assert(queue.append(SensorKind::Tds, 410, 1800000000) == QueueAppend::Stored);
  assert(queue.append(SensorKind::Weight, 25, 1800000001) == QueueAppend::Stored);
  SensorReading reading{};
  assert(queue.peek(reading) && reading.value == 410);
  assert(queue.acknowledge(reading.sequence));

  SensorQueue recovered(flash);
  assert(recovered.begin());
  assert(recovered.peek(reading) && reading.sensor == SensorKind::Weight);
  assert(reading.value == 25 && reading.capturedAt == 1800000001);
  assert(recovered.acknowledge(reading.sequence));
  assert(!recovered.peek(reading));
}

void flashEraseStartsANewSequenceButRestartKeepsPendingIds() {
  TestFlash flash(2);
  SensorQueue original(flash);
  assert(original.begin((uint64_t{1} << 62) + 135));
  assert(original.append(SensorKind::Weight, 25, 0) == QueueAppend::Stored);
  SensorReading first{};
  assert(original.peek(first));

  SensorQueue restarted(flash);
  assert(restarted.begin((uint64_t{1} << 62) + 512));
  SensorReading replay{};
  assert(restarted.peek(replay) && replay.sequence == first.sequence);
  assert(restarted.acknowledge(replay.sequence));

  SensorQueue drained(flash);
  assert(drained.begin((uint64_t{1} << 62) + 512));
  assert(drained.append(SensorKind::Weight, 27, 0) == QueueAppend::Stored);
  assert(drained.peek(replay) && replay.sequence == first.sequence + 1);

  for (size_t offset = 0; offset < flash.size(); offset += TestFlash::sectorSize) {
    assert(flash.eraseSector(offset));
  }
  SensorQueue erased(flash);
  assert(erased.begin((uint64_t{1} << 62) + 512));
  assert(erased.append(SensorKind::Weight, 26, 0) == QueueAppend::Stored);
  SensorReading replacement{};
  assert(erased.peek(replacement) && replacement.sequence > replay.sequence);
}

void retainsLatestReadingsWhenFullAcrossFlashWrapAndRestart() {
  TestFlash flash(2);
  SensorQueue queue(flash);
  assert(queue.begin());
  for (int value = 1; value <= 128; ++value) {
    assert(queue.append(SensorKind::Weight, value, 0) == QueueAppend::Stored);
  }
  SensorReading inFlight{};
  assert(queue.peek(inFlight) && inFlight.value == 1);
  for (int value = 129; value <= 300; ++value) {
    assert(queue.append(SensorKind::Weight, value, 0) == QueueAppend::DroppedOldest);
  }
  assert(queue.acknowledge(inFlight.sequence));

  SensorQueue recovered(flash);
  assert(recovered.begin());
  for (int value = 173; value <= 300; ++value) {
    SensorReading reading{};
    assert(recovered.peek(reading) && reading.value == value);
    assert(recovered.acknowledge(reading.sequence));
  }
  SensorReading reading{};
  assert(!recovered.peek(reading));
}

void skipsTornRecordAndKeepsEarlierReadings() {
  TestFlash flash(2);
  SensorQueue queue(flash);
  assert(queue.begin());
  assert(queue.append(SensorKind::WaterLevel, 1, 0) == QueueAppend::Stored);
  flash.interruptWrite = true;
  assert(queue.append(SensorKind::Tds, 999, 0) == QueueAppend::Failed);

  SensorQueue recovered(flash);
  assert(recovered.begin());
  assert(recovered.append(SensorKind::Temperature, 27, 0) == QueueAppend::Stored);
  SensorReading batch[2]{};
  assert(recovered.peekBatch(batch, 2) == 2);
  assert(batch[0].value == 1 && batch[1].value == 27);
  assert(recovered.acknowledge(batch[0].sequence));
  assert(recovered.acknowledge(batch[1].sequence));
  SensorReading reading{};
  assert(!recovered.peek(reading));
}

void failedAppendCannotExpireAnExistingReading() {
  TestFlash flash(2);
  SensorQueue queue(flash);
  assert(queue.begin());
  for (int value = 1; value <= 128; ++value) {
    assert(queue.append(SensorKind::Weight, value, 0) == QueueAppend::Stored);
  }
  flash.interruptWrite = true;
  assert(queue.append(SensorKind::Weight, 129, 0) == QueueAppend::Failed);
  // The next attempt erases the same boundary slot, so interrupt the second
  // write within the sector after one new record has been committed.
  assert(queue.append(SensorKind::Weight, 129, 0) == QueueAppend::DroppedOldest);
  flash.interruptWrite = true;
  assert(queue.append(SensorKind::Weight, 130, 0) == QueueAppend::Failed);
  flash.interruptWrite = true;
  assert(queue.append(SensorKind::Weight, 131, 0) == QueueAppend::Failed);
  SensorReading reading{};
  assert(queue.peek(reading) && reading.value == 2);
}

void resumesAConfirmedBatchIfRestartInterruptsFlashAcknowledgements() {
  TestFlash flash(2);
  SensorQueue queue(flash);
  assert(queue.begin());
  assert(queue.append(SensorKind::Tds, 410, 0) == QueueAppend::Stored);
  assert(queue.append(SensorKind::Temperature, 26, 0) == QueueAppend::Stored);
  SensorReading sent[2]{};
  assert(queue.peekBatch(sent, 2) == 2);
  assert(queue.append(SensorKind::Weight, 25, 0) == QueueAppend::Stored);
  assert(queue.acknowledge(sent[0].sequence));

  SensorQueue recovered(flash);
  assert(recovered.begin());
  SensorReading pending[2]{};
  assert(recovered.peekBatch(pending, 2) == 2);
  assert(pending[0].sequence == sent[1].sequence);
  assert(pending[1].sensor == SensorKind::Weight && pending[1].value == 25);
}

void recoversTenMinutesOfReadingsBeforeReplay() {
  TestFlash flash(64);
  SensorQueue queue(flash);
  assert(queue.begin());
  for (int second = 0; second < 600; ++second) {
    assert(queue.append(SensorKind::Tds, 420, 0) == QueueAppend::Stored);
    assert(queue.append(SensorKind::Temperature, 26, 0) == QueueAppend::Stored);
    assert(queue.append(SensorKind::WaterLevel, 1, 0) == QueueAppend::Stored);
    assert(queue.append(SensorKind::Weight, second, 0) == QueueAppend::Stored);
    assert(queue.append(SensorKind::Weight, second, 0) == QueueAppend::Stored);
  }
  SensorQueue recovered(flash);
  assert(recovered.begin());
  SensorReading batch[64]{};
  SensorReading reading{};
  uint64_t sequence = 1;
  for (size_t count; (count = recovered.peekBatch(batch, 64)) != 0;) {
    // Taking a snapshot alone must not remove data if the POST or its reply is lost.
    assert(recovered.peek(reading) && reading.sequence == sequence);
    for (size_t i = 0; i < count; ++i) {
      assert(batch[i].sequence == sequence++);
      assert(recovered.acknowledge(batch[i].sequence));
    }
  }
  assert(sequence == 3001);
  assert(!recovered.peek(reading));
}

void parsesCompleteUartFramesAndResynchronizes() {
  SensorUartReader parser;
  SensorKind kind{};
  float value = 0;
  for (char byte : "boot noise\nK1,T,420.125") {
    if (byte != '\0') assert(!parser.push(byte, kind, value));
  }
  assert(parser.push('\n', kind, value));
  assert(kind == SensorKind::Tds && value == 420.125f);
  for (int i = 0; i < 120; ++i) assert(!parser.push('x', kind, value));
  assert(!parser.push('\n', kind, value));
  for (char byte : "K1,L,2") {
    if (byte != '\0') assert(!parser.push(byte, kind, value));
  }
  assert(!parser.push('\n', kind, value));
  for (char byte : "K1,L,1\r") {
    if (byte != '\0') assert(!parser.push(byte, kind, value));
  }
  assert(parser.push('\n', kind, value));
  assert(kind == SensorKind::WaterLevel && value == 1);
  for (char byte : "K1,W,12.500\n") {
    if (byte != '\0') parser.push(byte, kind, value);
  }
  assert(kind == SensorKind::Weight && value == 12.5f);
  for (char byte : "K1,V,1.250\n") {
    if (byte != '\0') parser.push(byte, kind, value);
  }
  assert(kind == SensorKind::TdsVoltage && value == 1.25f);
  kind = SensorKind::Tds;
  for (char byte : "K1,C,25.000\n") {
    if (byte != '\0') assert(!parser.push(byte, kind, value));  // temperature is read locally by the gateway
  }
}

void convertsTdsVoltageWithGatewayTemperature() {
  assert(std::fabs(tdsPpmFromVoltage(1.0f, 25.0f) - 367.475f) < 0.01f);
  assert(tdsPpmFromVoltage(1.0f, 35.0f) < tdsPpmFromVoltage(1.0f, 25.0f));
  assert(tdsPpmFromVoltage(0.0f, 25.0f) == 0.0f);
}

void feed(SensorUartReader& parser, const char* frame, uint8_t& node, SensorKind& kind, float& value, bool& parsed) {
  parsed = false;
  for (const char* c = frame; *c; ++c) parsed = parser.push(*c, node, kind, value);
}

void carriesNodeIdsInUartFrames() {
  SensorUartReader parser;
  uint8_t node = 0;
  SensorKind kind{};
  float value = 0;
  bool parsed = false;

  char frame[48];
  snprintf(frame, sizeof(frame), sensorUartFormat, 7u, static_cast<int>(SensorKind::Weight), 12.5f);
  assert(std::strcmp(frame, "K2,7,W,12.500\n") == 0);
  feed(parser, frame, node, kind, value, parsed);
  assert(parsed && node == 7 && kind == SensorKind::Weight && value == 12.5f);

  feed(parser, "K2,250,L,1\n", node, kind, value, parsed);
  assert(parsed && node == 250 && kind == SensorKind::WaterLevel && value == 1);

  // Old K1 frames from firmware without an ID are treated as the original node.
  node = 99;
  feed(parser, "K1,V,1.250\n", node, kind, value, parsed);
  assert(parsed && node == legacyNodeId && kind == SensorKind::TdsVoltage);

  // The gateway (0), out-of-range, missing and malformed IDs are rejected.
  for (const char* bad : {"K2,0,T,1\n", "K2,251,T,1\n", "K2,-1,T,1\n", "K2,,T,1\n", "K2,x,T,1\n",
                          "K2,3T,1\n", "K2,3,\n", "K2,3,T\n", "K2,3,C,25\n", "K2,3,L,2\n"}) {
    node = 42;
    feed(parser, bad, node, kind, value, parsed);
    assert(!parsed && node == 42);
  }
}

void retriesLostAcksWithoutProcessingDuplicateReadings() {
  SensorUartReader gateway;
  SensorUartReader node;
  SensorUartDedup received;
  SensorUartDelivery pending;
  uint8_t id = 0;
  uint32_t sequence = 0;
  SensorKind kind{};
  float value = 0;
  for (char c : std::string("K3,7,4294967295,L,0\n")) {
    if (gateway.push(c, id, kind, value, sequence)) {
      assert(id == 7 && sequence == UINT32_MAX && kind == SensorKind::WaterLevel && value == 0);
    }
  }
  assert(sequence == UINT32_MAX);
  assert(received.accept(id, kind, sequence));
  assert(!received.accept(id, kind, sequence));
  assert(received.accept(8, kind, sequence));
  assert(received.accept(id, SensorKind::Weight, sequence));

  pending.start(UINT32_MAX, 0, UINT32_MAX - 10);
  assert(pending.transmitDue(UINT32_MAX - 10));
  assert(!pending.transmitDue(13));
  assert(pending.transmitDue(14));
  for (char c : std::string("A3,7,4294967296\nA3,8,4294967295\nA3,7,4294967294\n")) {
    if (node.pushAck(c, 7, sequence)) pending.acknowledge(sequence);
  }
  assert(pending.pending());
  for (char c : std::string("A3,7,4294967295\r\n")) {
    if (node.pushAck(c, 7, sequence)) pending.acknowledge(sequence);
  }
  assert(!pending.pending());

  pending.start(1, 0, 100);
  assert(pending.transmitDue(100));
  pending.start(2, 1, 110);
  pending.acknowledge(1);
  assert(pending.sequence == 2 && pending.value == 1);
  assert(pending.transmitDue(110));
  assert(pending.transmitDue(135));
  assert(pending.transmitDue(160));
  assert(!pending.transmitDue(185) && !pending.pending());
}

void keepsNodeIdsInTheFlashQueueAndReadsOldRecordsAsGateway() {
  TestFlash flash(2);
  SensorQueue queue(flash);
  assert(queue.begin());
  assert(queue.append(SensorKind::Tds, 410, 1800000000, 3) == QueueAppend::Stored);
  assert(queue.append(SensorKind::Temperature, 24, 1800000001) == QueueAppend::Stored);
  SensorReading batch[2]{};
  assert(queue.peekBatch(batch, 2) == 2);
  assert(batch[0].nodeId == 3 && batch[1].nodeId == gatewayNodeId);

  SensorQueue recovered(flash);
  assert(recovered.begin());
  assert(recovered.peekBatch(batch, 2) == 2);
  assert(batch[0].nodeId == 3 && batch[0].sensor == SensorKind::Tds && batch[1].nodeId == gatewayNodeId);
}

int main() {
  carriesNodeIdsInUartFrames();
  retriesLostAcksWithoutProcessingDuplicateReadings();
  keepsNodeIdsInTheFlashQueueAndReadsOldRecordsAsGateway();
  replaysOnlyUnacknowledgedReadingsAfterRestart();
  flashEraseStartsANewSequenceButRestartKeepsPendingIds();
  retainsLatestReadingsWhenFullAcrossFlashWrapAndRestart();
  skipsTornRecordAndKeepsEarlierReadings();
  failedAppendCannotExpireAnExistingReading();
  resumesAConfirmedBatchIfRestartInterruptsFlashAcknowledgements();
  recoversTenMinutesOfReadingsBeforeReplay();
  parsesCompleteUartFramesAndResynchronizes();
  convertsTdsVoltageWithGatewayTemperature();
}
