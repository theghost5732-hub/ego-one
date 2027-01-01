// ego_obd.cpp — see ego_obd.h for the rules this file follows.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include "ego_obd.h"

#include <stdio.h>
#include <string.h>

namespace ego {
namespace obd {
namespace {

const PidSpec kPids[] = {
    {0x04, "engine_load", "%", 1, 0.0f, 95.0f},
    {0x05, "coolant_temp", "C", 1, 60.0f, 110.0f},
    {0x06, "short_fuel_trim_b1", "%", 1, -20.0f, 20.0f},
    {0x07, "long_fuel_trim_b1", "%", 1, -20.0f, 20.0f},
    {0x0B, "intake_map", "kPa", 1, 10.0f, 120.0f},
    {0x0C, "rpm", "rpm", 2, 600.0f, 4000.0f},
    {0x0D, "speed", "km/h", 1, 0.0f, 160.0f},
    {0x0E, "timing_advance", "deg", 1, -20.0f, 45.0f},
    {0x0F, "intake_temp", "C", 1, -20.0f, 70.0f},
    {0x10, "maf", "g/s", 2, 1.0f, 90.0f},
    {0x11, "throttle", "%", 1, 0.0f, 95.0f},
    {0x1F, "run_time", "s", 2, 0.0f, 65535.0f},
    {0x21, "distance_with_mil", "km", 2, 0.0f, 65535.0f},
    {0x2F, "fuel_level", "%", 1, 0.0f, 100.0f},
    {0x33, "baro", "kPa", 1, 60.0f, 110.0f},
    {0x42, "battery", "V", 2, 11.8f, 14.8f},
    {0x46, "ambient_temp", "C", 1, -20.0f, 60.0f},
    {0x5C, "oil_temp", "C", 1, 40.0f, 130.0f},
};
constexpr size_t kPidCount = sizeof(kPids) / sizeof(kPids[0]);

struct DtcText {
  const char* code;
  const char* text;
};

const DtcText kDtcText[] = {
    {"P0100", "mass air flow circuit"},
    {"P0101", "mass air flow range/performance"},
    {"P0102", "mass air flow low input"},
    {"P0110", "intake air temperature circuit"},
    {"P0113", "intake air temperature high input"},
    {"P0117", "coolant temperature circuit low"},
    {"P0118", "coolant temperature circuit high"},
    {"P0120", "throttle position sensor circuit"},
    {"P0121", "throttle position range/performance"},
    {"P0128", "coolant below thermostat temperature"},
    {"P0130", "oxygen sensor circuit, bank 1 sensor 1"},
    {"P0133", "oxygen sensor slow response, bank 1 sensor 1"},
    {"P0135", "oxygen sensor heater, bank 1 sensor 1"},
    {"P0171", "system too lean, bank 1"},
    {"P0172", "system too rich, bank 1"},
    {"P0300", "random or multiple cylinder misfire"},
    {"P0301", "cylinder 1 misfire"},
    {"P0302", "cylinder 2 misfire"},
    {"P0303", "cylinder 3 misfire"},
    {"P0304", "cylinder 4 misfire"},
    {"P0325", "knock sensor circuit"},
    {"P0335", "crankshaft position sensor"},
    {"P0340", "camshaft position sensor"},
    {"P0401", "exhaust gas recirculation flow insufficient"},
    {"P0420", "catalyst efficiency below threshold, bank 1"},
    {"P0430", "catalyst efficiency below threshold, bank 2"},
    {"P0442", "evaporative emission small leak"},
    {"P0455", "evaporative emission large leak"},
    {"P0500", "vehicle speed sensor"},
    {"P0505", "idle control system"},
    {"P0562", "system voltage low"},
    {"P0563", "system voltage high"},
    {"P0700", "transmission control system"},
    {"U0100", "lost communication with engine control module"},
    {"U0121", "lost communication with ABS module"},
    {"B0001", "body code, manufacturer specific"},
    {"C0035", "wheel speed sensor, front left"},
};
constexpr size_t kDtcTextCount = sizeof(kDtcText) / sizeof(kDtcText[0]);

const char* const kSetupLines[] = {"ATZ",  "ATE0", "ATL0", "ATS0", "ATH0", "ATSP0"};
constexpr size_t kSetupCount = sizeof(kSetupLines) / sizeof(kSetupLines[0]);

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

bool containsIgnoreCase(const char* haystack, const char* needle) {
  if (haystack == nullptr || needle == nullptr) return false;
  const size_t needleLength = strlen(needle);
  if (needleLength == 0) return false;
  for (const char* p = haystack; *p != '\0'; ++p) {
    size_t i = 0;
    while (i < needleLength && p[i] != '\0' &&
           (p[i] == needle[i] ||
            (p[i] >= 'a' && p[i] <= 'z' ? p[i] - 32 : p[i]) == needle[i])) {
      ++i;
    }
    if (i == needleLength) return true;
  }
  return false;
}

// Turns one line of an ELM327 reply into bytes. Skips the ISO-TP "0:" style
// frame labels and anything that is not a hex pair. Returns the byte count.
size_t lineToBytes(const char* line, const char* end, uint8_t* out, size_t capacity) {
  size_t length = 0;
  const char* p = line;
  // Drop a leading "0:" / "1:" / "2:" frame label if there is one.
  if (end - p >= 2 && p[1] == ':') p += 2;
  // Bytes are whitespace-separated tokens of exactly two hex digits. A CAN
  // header is three ("7E8"), and pairing across the space after it would turn
  // 7E8 04 into 7E 80 4..., which is how a reply gets read as garbage.
  while (p < end && length < capacity) {
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    const char* start = p;
    while (p < end && *p != ' ' && *p != '\t') ++p;
    const size_t tokenLength = (size_t)(p - start);
    if (tokenLength == 2) {
      const int high = hexValue(start[0]);
      const int low = hexValue(start[1]);
      if (high >= 0 && low >= 0) out[length++] = (uint8_t)((high << 4) | low);
    }
  }
  return length;
}

void formatDtc(uint8_t first, uint8_t second, char* out) {
  static const char kSystems[] = "PCBU";
  const char system = kSystems[(first >> 6) & 0x03];
  const unsigned digits = (unsigned)(((first & 0x3Fu) << 8) | second);
  snprintf(out, kDtcCapacity, "%c%X%03X", system,
           (unsigned)((first >> 4) & 0x03), digits & 0xFFFu);
}

}  // namespace

const PidSpec* pidSpec(uint8_t pid) {
  for (size_t i = 0; i < kPidCount; ++i) {
    if (kPids[i].pid == pid) return &kPids[i];
  }
  return nullptr;
}

size_t pidCount() { return kPidCount; }

const PidSpec* pidAt(size_t index) {
  if (index >= kPidCount) return nullptr;
  return &kPids[index];
}

bool decodePid(uint8_t pid, const uint8_t* data, size_t length, float* out) {
  if (data == nullptr || out == nullptr) return false;
  const PidSpec* spec = pidSpec(pid);
  if (spec == nullptr || length < spec->bytes) return false;
  const uint8_t a = data[0];
  const uint8_t b = length > 1 ? data[1] : 0;
  switch (pid) {
    case 0x04: *out = (float)a * 100.0f / 255.0f; break;
    case 0x05: *out = (float)a - 40.0f; break;
    case 0x06:
    case 0x07: *out = ((float)a - 128.0f) * 100.0f / 128.0f; break;
    case 0x0B: *out = (float)a; break;
    case 0x0C: *out = ((float)a * 256.0f + (float)b) / 4.0f; break;
    case 0x0D: *out = (float)a; break;
    case 0x0E: *out = (float)a / 2.0f - 64.0f; break;
    case 0x0F: *out = (float)a - 40.0f; break;
    case 0x10: *out = ((float)a * 256.0f + (float)b) / 100.0f; break;
    case 0x11: *out = (float)a * 100.0f / 255.0f; break;
    case 0x1F:
    case 0x21: *out = (float)a * 256.0f + (float)b; break;
    case 0x2F: *out = (float)a * 100.0f / 255.0f; break;
    case 0x33: *out = (float)a; break;
    case 0x42: *out = ((float)a * 256.0f + (float)b) / 1000.0f; break;
    case 0x46:
    case 0x5C: *out = (float)a - 40.0f; break;
    default: return false;
  }
  return true;
}

const char* describeDtc(const char* dtc) {
  if (dtc == nullptr) return nullptr;
  for (size_t i = 0; i < kDtcTextCount; ++i) {
    if (strcmp(kDtcText[i].code, dtc) == 0) return kDtcText[i].text;
  }
  return nullptr;
}

bool isDataRequest(const char* command) {
  if (command == nullptr || *command == '\0') return false;
  if (command[0] == 'A' || command[0] == 'a') return false;
  return true;
}

bool isAllowedCommand(const char* command) {
  if (command == nullptr) return false;
  const size_t length = strlen(command);
  if (length == 0 || length > 15) return false;

  if (command[0] == 'A' && command[1] == 'T') {
    // The adapter has commands that write to the bus (ATWM, ATSW, ATMA floods
    // it, ATSH/ATPP change where the next frame goes). None of them belong in
    // this firmware, so the AT side is an explicit list, not a prefix match.
    static const char* const kAllowedAt[] = {
        "ATZ",  "ATWS", "ATE0", "ATE1", "ATL0", "ATL1", "ATS0", "ATS1",
        "ATH0", "ATH1", "ATSP0", "ATDP", "ATDPN", "ATI", "ATRV", "ATAT1",
        "ATAT2", "ATST"};
    for (size_t i = 0; i < sizeof(kAllowedAt) / sizeof(kAllowedAt[0]); ++i) {
      const size_t allowedLength = strlen(kAllowedAt[i]);
      if (length != allowedLength) continue;
      bool match = true;
      for (size_t j = 0; j < length; ++j) {
        char c = command[j];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c != kAllowedAt[i][j]) { match = false; break; }
      }
      if (match) return true;
    }
    return false;
  }

  // Data requests: hex only.
  for (size_t i = 0; i < length; ++i) {
    if (hexValue(command[i]) < 0) return false;
  }
  if (length < 2 || (length % 2) != 0) return false;
  const int mode = hexValue(command[0]) * 16 + hexValue(command[1]);
  switch (mode) {
    case 0x01:   // live data
    case 0x02:   // freeze frame
    case 0x09:   // vehicle information
      return length == 4;
    case 0x03:   // stored DTCs
    case 0x07:   // pending DTCs
    case 0x0A:   // permanent DTCs
      return length == 2;
    case 0x04:   // clear DTCs: allowed as a command, the class gates it
      return length == 2;
    default:
      return false;
  }
}

const char* carStateName(CarState state) {
  switch (state) {
    case CarState::Unknown: return "unknown";
    case CarState::Ok: return "ok";
    case CarState::Alert: return "alert";
    case CarState::Stale: return "stale";
    case CarState::Mil: return "mil";
    default: return "unknown";
  }
}

CarVerdict evaluate(const Sample* samples, size_t count, bool milKnown, bool mil,
                    uint32_t staleAfterMs) {
  CarVerdict verdict;
  verdict.state = CarState::Unknown;
  verdict.hasPid = false;
  verdict.pid = 0;
  verdict.value = 0.0f;
  if (samples == nullptr || count == 0) return verdict;

  size_t fresh = 0;
  const PidSpec* worst = nullptr;
  const Sample* worstSample = nullptr;
  for (size_t i = 0; i < count; ++i) {
    if (samples[i].ageMs > staleAfterMs) continue;
    const PidSpec* spec = pidSpec(samples[i].pid);
    if (spec == nullptr) continue;
    ++fresh;
    if (samples[i].value < spec->low || samples[i].value > spec->high) {
      if (worst == nullptr) {
        worst = spec;
        worstSample = &samples[i];
      }
    }
  }

  // Nothing fresh: the car is not answering, and that is not "fine".
  if (fresh == 0) {
    verdict.state = CarState::Stale;
    return verdict;
  }
  if (milKnown && mil) {
    verdict.state = CarState::Mil;
    return verdict;
  }
  if (worst != nullptr) {
    verdict.state = CarState::Alert;
    verdict.hasPid = true;
    verdict.pid = worstSample->pid;
    verdict.value = worstSample->value;
    return verdict;
  }
  verdict.state = CarState::Ok;
  return verdict;
}

const char* stateName(uint8_t state) {
  switch ((State)state) {
    case State::Off: return "off";
    case State::Init: return "init";
    case State::Ready: return "ready";
    case State::Awaiting: return "awaiting";
    case State::Backoff: return "backoff";
    case State::Failed: return "failed";
    default: return "unknown";
  }
}

size_t extractPidData(const char* reply, uint8_t mode, uint8_t pid,
                      uint8_t* out, size_t capacity, bool* noData, bool* isError) {
  if (noData != nullptr) *noData = false;
  if (isError != nullptr) *isError = false;
  if (reply == nullptr || out == nullptr || capacity == 0) return 0;

  const char* p = reply;
  while (*p != '\0') {
    const char* end = p;
    while (*end != '\0' && *end != '\r' && *end != '\n') ++end;
    if (end > p) {
      if (containsIgnoreCase(p, "NO DATA")) {
        if (noData != nullptr) *noData = true;
      } else if (containsIgnoreCase(p, "SEARCHING")) {
        // The adapter is still looking for a protocol; not an answer yet.
      } else if (containsIgnoreCase(p, "CAN ERROR") ||
                 containsIgnoreCase(p, "BUFFER FULL") ||
                 containsIgnoreCase(p, "BUS INIT") ||
                 containsIgnoreCase(p, "UNABLE TO CONNECT") ||
                 containsIgnoreCase(p, "STOPPED") || *p == '?') {
        if (isError != nullptr) *isError = true;
      } else {
        uint8_t bytes[32];
        const size_t count = lineToBytes(p, end, bytes, sizeof(bytes));
        if (count >= 2) {
          if (bytes[0] == 0x7F && bytes[1] == mode) {
            if (isError != nullptr) *isError = true;
          } else {
            for (size_t i = 0; i + 1 < count; ++i) {
              if (bytes[i] == (uint8_t)(mode | 0x40) && bytes[i + 1] == pid) {
                size_t available = count - (i + 2);
                if (available > capacity) available = capacity;
                memcpy(out, bytes + i + 2, available);
                return available;
              }
            }
          }
        }
      }
    }
    p = (*end == '\0') ? end : end + 1;
  }
  return 0;
}

size_t parseDtcs(const char* reply, char (*out)[kDtcCapacity], size_t capacity,
                 bool* noData, bool* isError) {
  if (noData != nullptr) *noData = false;
  if (isError != nullptr) *isError = false;
  if (reply == nullptr || out == nullptr || capacity == 0) return 0;

  size_t written = 0;
  const char* p = reply;
  while (*p != '\0' && written < capacity) {
    const char* end = p;
    while (*end != '\0' && *end != '\r' && *end != '\n') ++end;
    if (end > p) {
      if (containsIgnoreCase(p, "NO DATA")) {
        if (noData != nullptr) *noData = true;
      } else if (containsIgnoreCase(p, "CAN ERROR") ||
                 containsIgnoreCase(p, "BUFFER FULL") ||
                 containsIgnoreCase(p, "UNABLE TO CONNECT") ||
                 containsIgnoreCase(p, "STOPPED") || *p == '?') {
        if (isError != nullptr) *isError = true;
      } else {
        uint8_t bytes[32];
        const size_t count = lineToBytes(p, end, bytes, sizeof(bytes));
        for (size_t i = 0; i + 1 < count && written < capacity; ++i) {
          if (bytes[i] != 0x43 && bytes[i] != 0x47 && bytes[i] != 0x4A) continue;
          for (size_t j = i + 1; j + 1 < count && written < capacity; j += 2) {
            if (bytes[j] == 0x00 && bytes[j + 1] == 0x00) break;  // padding
            formatDtc(bytes[j], bytes[j + 1], out[written]);
            ++written;
          }
          break;
        }
      }
    }
    p = (*end == '\0') ? end : end + 1;
  }
  return written;
}

// ------------------------------------------------------------------ Elm327

Elm327::Elm327()
    : write_(nullptr), read_(nullptr), context_(nullptr), state_(State::Off),
      setupStep_(0), nextActionAt_(0), deadlineAt_(0), replyLength_(0),
      lastError_(""), timeouts_(0), answers_(0), clearAllowed_(false),
      pending_(false), hasReading_(false), dtcCount_(0), hasDtcs_(false),
      monitorMil_(false), monitorCount_(0), hasMonitor_(false), clearOk_(false),
      hasClear_(false) {
  command_[0] = '\0';
  reply_[0] = '\0';
  lastReply_[0] = '\0';
  reading_.pid = 0;
  reading_.value = 0.0f;
  reading_.valid = false;
  memset(dtcs_, 0, sizeof(dtcs_));
}

void Elm327::begin(WriteFn write, ReadFn read, void* context, uint32_t nowMs) {
  write_ = write;
  read_ = read;
  context_ = context;
  state_ = State::Init;
  setupStep_ = 0;
  nextActionAt_ = nowMs;
  deadlineAt_ = 0;
  replyLength_ = 0;
  reply_[0] = '\0';
  lastReply_[0] = '\0';
  command_[0] = '\0';
  lastError_ = "";
  timeouts_ = 0;
  answers_ = 0;
  clearAllowed_ = false;   // a new session always starts without write access
  pending_ = false;
  hasReading_ = false;
  hasDtcs_ = false;
  dtcCount_ = 0;
  hasMonitor_ = false;
  hasClear_ = false;
}

void Elm327::stop() {
  state_ = State::Off;
  pending_ = false;
  clearAllowed_ = false;
}

void Elm327::allowClear(bool allowed) { clearAllowed_ = allowed; }

void Elm327::fail(const char* reason) {
  state_ = State::Failed;
  pending_ = false;
  lastError_ = reason;
}

void Elm327::send(const char* command, uint32_t nowMs) {
  // `command` is usually command_ itself (the queued request), and snprintf to an
  // overlapping buffer is undefined: copy through a local one.
  char line[sizeof(command_)];
  snprintf(line, sizeof(line), "%s", command);
  const size_t length = strlen(line);
  snprintf(command_, sizeof(command_), "%s", line);
  replyLength_ = 0;
  reply_[0] = '\0';
  if (write_ != nullptr) {
    write_(line, length, context_);
    // The adapter wants CR; a bare command is what every terminal sends.
    write_("\r", 1, context_);
  }
  state_ = State::Awaiting;
  deadlineAt_ = nowMs + kDefaultTimeoutMs;
}

void Elm327::tick(uint32_t nowMs) {
  if (state_ == State::Off) return;

  if (read_ != nullptr) {
    char buffer[32];
    for (;;) {
      const size_t got = read_(buffer, sizeof(buffer), context_);
      if (got == 0) break;
      for (size_t i = 0; i < got; ++i) feed(buffer[i], nowMs);
      if (state_ != State::Awaiting) break;   // the reply completed inside feed()
    }
  }
  if (state_ == State::Awaiting) {
    if ((int32_t)(nowMs - deadlineAt_) >= 0) {
      ++timeouts_;
      lastError_ = "timeout";
      snprintf(lastReply_, sizeof(lastReply_), "%s", reply_);
      if (state_ == State::Awaiting && command_[0] == 'A' && command_[1] == 'T' &&
          setupStep_ < kSetupCount) {
        fail("adapter did not answer the AT setup");
        return;
      }
      pending_ = false;
      state_ = State::Backoff;
      nextActionAt_ = nowMs + kBackoffMs;
    }
    return;
  }

  if (state_ == State::Init) {
    if ((int32_t)(nowMs - nextActionAt_) >= 0) {
      if (setupStep_ >= kSetupCount) {
        state_ = State::Ready;
        nextActionAt_ = nowMs;
        return;
      }
      send(kSetupLines[setupStep_], nowMs);
    }
    return;
  }

  if (state_ == State::Backoff && (int32_t)(nowMs - nextActionAt_) < 0) return;
  if (state_ == State::Backoff) state_ = State::Ready;

  if (state_ == State::Ready && pending_ && (int32_t)(nowMs - nextActionAt_) >= 0) {
    send(command_, nowMs);
  }
}

void Elm327::feed(char byte, uint32_t nowMs) {
  if (state_ != State::Awaiting) return;
  if (byte == '>') {   // the prompt ends every ELM327 reply
    finish(nowMs);
    return;
  }
  if (byte == '\n') return;
  if (replyLength_ + 1 < sizeof(reply_)) {
    reply_[replyLength_++] = byte;
    reply_[replyLength_] = '\0';
  }
}

void Elm327::finish(uint32_t nowMs) {
  ++answers_;
  snprintf(lastReply_, sizeof(lastReply_), "%s", reply_);
  replyLength_ = 0;
  reply_[0] = '\0';

  if (command_[0] == 'A' && command_[1] == 'T') {
    ++setupStep_;
    state_ = (setupStep_ >= kSetupCount) ? State::Ready : State::Init;
    nextActionAt_ = nowMs + kInitSpacingMs;
    return;
  }

  bool noData = false;
  bool isError = false;
  const int mode = hexValue(command_[0]) * 16 + hexValue(command_[1]);
  const int pid = (strlen(command_) >= 4)
                      ? hexValue(command_[2]) * 16 + hexValue(command_[3])
                      : 0;

  if (mode == 0x04) {
    clearOk_ = !isError && containsIgnoreCase(lastReply_, "44");
    hasClear_ = true;
  } else if (mode == 0x03 || mode == 0x07 || mode == 0x0A) {
    dtcCount_ = parseDtcs(lastReply_, dtcs_, kMaxDtcs, &noData, &isError);
    hasDtcs_ = true;
    if (isError) lastError_ = "adapter error";
  } else if (mode == 0x01 && pid == 0x01) {
    uint8_t data[8];
    const size_t count =
        extractPidData(lastReply_, 0x01, 0x01, data, sizeof(data), &noData, &isError);
    if (count >= 1) {
      monitorMil_ = (data[0] & 0x80u) != 0;
      monitorCount_ = (uint8_t)(data[0] & 0x7Fu);
      hasMonitor_ = true;
    }
    if (isError) lastError_ = "adapter error";
  } else if (mode == 0x01) {
    uint8_t data[8];
    const size_t count = extractPidData(lastReply_, 0x01, (uint8_t)pid, data,
                                        sizeof(data), &noData, &isError);
    if (count > 0) {
      float value = 0.0f;
      if (decodePid((uint8_t)pid, data, count, &value)) {
        reading_.pid = (uint8_t)pid;
        reading_.value = value;
        reading_.valid = true;
        hasReading_ = true;
      } else {
        lastError_ = "pid not decodable";
      }
    }
    if (isError) lastError_ = "adapter error";
  }

  pending_ = false;
  state_ = State::Ready;
  nextActionAt_ = nowMs + kBackoffMs;
}

bool Elm327::requestPid(uint8_t pid) {
  if (state_ != State::Ready || pending_) return false;
  if (pidSpec(pid) == nullptr) return false;
  snprintf(command_, sizeof(command_), "01%02X", pid);
  pending_ = true;
  nextActionAt_ = 0;
  return true;
}

bool Elm327::requestDtcs(uint8_t mode) {
  if (state_ != State::Ready || pending_) return false;
  if (mode != 0x03 && mode != 0x07 && mode != 0x0A) return false;
  snprintf(command_, sizeof(command_), "%02X", mode);
  pending_ = true;
  nextActionAt_ = 0;
  return true;
}

bool Elm327::requestMonitorStatus() {
  if (state_ != State::Ready || pending_) return false;
  snprintf(command_, sizeof(command_), "0101");
  pending_ = true;
  nextActionAt_ = 0;
  return true;
}

bool Elm327::requestClearDtcs() {
  if (state_ != State::Ready || pending_) return false;
  if (!clearAllowed_) {
    lastError_ = "clear not allowed";
    return false;
  }
  snprintf(command_, sizeof(command_), "04");
  pending_ = true;
  nextActionAt_ = 0;
  return true;
}

bool Elm327::takeReading(Reading* out) {
  if (!hasReading_ || out == nullptr) return false;
  *out = reading_;
  hasReading_ = false;
  return true;
}

size_t Elm327::takeDtcs(char (*out)[kDtcCapacity], size_t capacity) {
  if (!hasDtcs_ || out == nullptr || capacity == 0) return 0;
  size_t count = dtcCount_;
  if (count > capacity) count = capacity;
  for (size_t i = 0; i < count; ++i) {
    memcpy(out[i], dtcs_[i], kDtcCapacity);
  }
  hasDtcs_ = false;
  dtcCount_ = 0;
  return count;
}

bool Elm327::takeMonitorStatus(bool* milOn, uint8_t* dtcCount) {
  if (!hasMonitor_) return false;
  if (milOn != nullptr) *milOn = monitorMil_;
  if (dtcCount != nullptr) *dtcCount = monitorCount_;
  hasMonitor_ = false;
  return true;
}

bool Elm327::tookClear(bool* ok) {
  if (!hasClear_) return false;
  if (ok != nullptr) *ok = clearOk_;
  hasClear_ = false;
  return true;
}

}  // namespace obd
}  // namespace ego
