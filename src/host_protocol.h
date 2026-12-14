#pragma once
// Host serial protocol: framing, CRC and message types. Plain C++ (no Arduino) so it can be tested on a PC.
// Frame: A5 5A | type u8 | len u8 | payload[len] | crc16 u16 LE
// crc16 is CRC-16/CCITT-FALSE over type, len and payload. Payload layouts: docs/host_protocol.md
#include <cstddef>
#include <cstdint>

namespace host_protocol {

constexpr uint8_t version = 1;
constexpr uint8_t magic_1 = 0xA5;
constexpr uint8_t magic_2 = 0x5A;
constexpr size_t max_payload = 255;
constexpr size_t frame_overhead = 6;
constexpr size_t max_frame = max_payload + frame_overhead;

enum class MessageType : uint8_t {
  ping = 0x01,
  command = 0x02,
  read_register = 0x03,
  write_register = 0x04,
  configure_failsafe = 0x05,
  info = 0x81,
  state = 0x82,
  register_value = 0x83,
  register_written = 0x84,
  failsafe_configured = 0x85,
  error = 0x7F,
};

enum class ErrorCode : uint8_t {
  bad_length = 1,
  unknown_type = 2,
  too_many_servos = 3,
};

// Reported per servo in `info`. Positions: STS 0-4095, SCS 0-1023. Register byte order: STS little-endian, SCS big-endian.
enum class ServoFamily : uint8_t { sts = 0, scs = 1 };

constexpr uint8_t command_flag_torque = 0x01;
constexpr uint8_t command_flag_clear_failsafe = 0x02;
constexpr uint8_t state_flag_failsafe = 0x01;
constexpr uint8_t max_servos = 10;
constexpr size_t state_bytes_per_servo = 11;

inline uint16_t crc16(const uint8_t* data, size_t count, uint16_t crc = 0xFFFF) {
  for (size_t i = 0; i < count; i++) {
    crc ^= uint16_t(data[i]) << 8;
    for (int bit = 0; bit < 8; bit++) {
      crc = (crc & 0x8000) ? uint16_t((crc << 1) ^ 0x1021) : uint16_t(crc << 1);
    }
  }
  return crc;
}

inline void put_u16(uint8_t* out, uint16_t value) {
  out[0] = value & 0xFF;
  out[1] = value >> 8;
}

inline uint16_t get_u16(const uint8_t* in) { return uint16_t(in[0] | (in[1] << 8)); }

// Writes a frame to out, which must hold len + frame_overhead bytes. Returns the frame size.
inline size_t encode(MessageType type, const uint8_t* payload, uint8_t len, uint8_t* out) {
  out[0] = magic_1;
  out[1] = magic_2;
  out[2] = static_cast<uint8_t>(type);
  out[3] = len;
  for (size_t i = 0; i < len; i++) out[4 + i] = payload[i];
  put_u16(&out[4 + len], crc16(&out[2], 2 + len));
  return len + frame_overhead;
}

// Feed received bytes one at a time; push() returns true when a complete, valid frame is ready.
// Bytes outside frames (e.g. debug text) are skipped.
class Parser {
 public:
  bool push(uint8_t byte) {
    switch (state_) {
      case State::magic_1:
        if (byte == magic_1) state_ = State::magic_2;
        return false;
      case State::magic_2:
        state_ = (byte == magic_2) ? State::type : (byte == magic_1 ? State::magic_2 : State::magic_1);
        return false;
      case State::type:
        body_[0] = byte;
        state_ = State::len;
        return false;
      case State::len:
        body_[1] = byte;
        received_ = 0;
        state_ = (byte == 0) ? State::crc_low : State::payload;
        return false;
      case State::payload:
        body_[2 + received_++] = byte;
        if (received_ == body_[1]) state_ = State::crc_low;
        return false;
      case State::crc_low:
        crc_low_ = byte;
        state_ = State::crc_high;
        return false;
      case State::crc_high: {
        state_ = State::magic_1;
        uint16_t expected = crc16(body_, 2 + body_[1]);
        if (expected == uint16_t(crc_low_ | (byte << 8))) return true;
        crc_errors_++;
        return false;
      }
    }
    return false;
  }

  MessageType type() const { return static_cast<MessageType>(body_[0]); }
  uint8_t len() const { return body_[1]; }
  const uint8_t* payload() const { return &body_[2]; }
  uint32_t crc_errors() const { return crc_errors_; }

 private:
  enum class State { magic_1, magic_2, type, len, payload, crc_low, crc_high };
  State state_ = State::magic_1;
  uint8_t body_[2 + max_payload] = {};
  size_t received_ = 0;
  uint8_t crc_low_ = 0;
  uint32_t crc_errors_ = 0;
};

}  // namespace host_protocol
