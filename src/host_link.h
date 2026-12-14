#pragma once
// Binary command link to a host computer (e.g. a ROS 2 driver) over the USB serial port.
// Protocol: docs/host_protocol.md. Works with STS and SCS servos, using each servo's detected type.
#include "host_protocol.h"

using ServoType = ServoBusApi::ServoType;

static constexpr uint32_t host_active_timeout_ms = 500;  // web UI polling pauses while the host is active
static constexpr uint8_t state_start = 56;               // present position (same address on STS and SCS)
static constexpr uint8_t state_len = 10;                 // pos, speed, load, voltage, temp, async flag, status
static constexpr uint32_t host_register_write_timeout_ms = 20;  // EEPROM writes are slow
static constexpr uint8_t torque_enable_addr = 40;
static constexpr uint8_t sts_torque_limit_addr = 48;     // RAM, 0-1000. On SCS, 48 is the EEPROM lock.
static constexpr uint16_t sts_torque_limit_max = 1000;

TaskHandle_t host_link_handle;
volatile uint32_t host_last_command_ms = 0;

enum class TorqueState : int8_t { unknown = -1, off = 0, on = 1 };
TorqueState host_torque_state[253];

// Link-loss failsafe: hold lightly instead of going limp (docs/host_protocol.md).
struct FailsafeConfig {
  uint16_t timeout_ms = 250;
  uint16_t hold_torque_limit = 400;        // of 1000: holds the arm's weight, yields when pressing on something
  std::vector<uint8_t> full_torque_ids;    // e.g. the gripper, so a held can does not drop
};
FailsafeConfig failsafe;
bool failsafe_latched = false;
bool watchdog_armed = false;               // set by each command, cleared once the watchdog has acted
std::vector<uint8_t> host_ids;             // servos named in the last command
uint16_t saved_torque_limit[253];
bool torque_limit_saved[253];

bool host_is_active() {
  return host_last_command_ms != 0 && millis() - host_last_command_ms < host_active_timeout_ms;
}

ServoType type_of(uint8_t id) { return servo_for_id(id)->type(); }

uint16_t decode_u16(const uint8_t* bytes, ServoType type) {
  return type == ServoType::STS ? uint16_t(bytes[0] | (bytes[1] << 8)) : uint16_t((bytes[0] << 8) | bytes[1]);
}

// Speed and load are sign-magnitude on both families
int16_t sign_magnitude(uint16_t raw, int sign_bit) {
  int16_t magnitude = raw & ((1 << sign_bit) - 1);
  return (raw & (1 << sign_bit)) ? -magnitude : magnitude;
}

// The functions below expect the bus mutex to be held.

// One sync write per servo family, at full speed (time and speed 0)
void write_goals(const std::vector<uint8_t>& ids, const std::vector<uint16_t>& goals,
                 const std::vector<ServoType>& types) {
  for (ServoType type : {ServoType::STS, ServoType::SC}) {
    std::vector<uint8_t> group_ids;
    std::vector<uint16_t> group_goals;
    for (size_t i = 0; i < ids.size(); i++) {
      if (types[i] != type) continue;
      group_ids.push_back(ids[i]);
      group_goals.push_back(goals[i]);
    }
    if (group_ids.empty()) continue;
    std::vector<uint16_t> zeros(group_ids.size(), 0);
    servo_bus.set_servo_type(type);
    servo_bus.sync_write_positions(group_ids, group_goals, zeros, zeros);
  }
}

// Reads state_len bytes from state_start for each servo into block (raw register bytes).
// STS servos share one sync read; SCS servos are read one at a time since they may not support sync read.
void read_states(const std::vector<uint8_t>& ids, const std::vector<ServoType>& types,
                 uint8_t* block, bool* received) {
  std::vector<uint8_t> sts_ids;
  std::vector<size_t> sts_index;
  for (size_t i = 0; i < ids.size(); i++) {
    received[i] = false;
    if (types[i] == ServoType::STS) {
      sts_ids.push_back(ids[i]);
      sts_index.push_back(i);
      continue;
    }
    servo_bus.set_servo_type(types[i]);
    uint8_t* data = servo_bus.read_register(ids[i], static_cast<ServoBusApi::Register>(state_start), state_len);
    if (data) {
      memcpy(&block[i * state_len], data, state_len);
      received[i] = true;
    }
  }
  if (sts_ids.empty()) return;

  uint8_t sts_block[host_protocol::max_servos * state_len];
  bool sts_received[host_protocol::max_servos];
  servo_bus.set_servo_type(ServoType::STS);
  servo_bus.sync_read_block(sts_ids.data(), sts_ids.size(), state_start, state_len, sts_block, sts_received);
  for (size_t j = 0; j < sts_ids.size(); j++) {
    if (!sts_received[j]) continue;
    memcpy(&block[sts_index[j] * state_len], &sts_block[j * state_len], state_len);
    received[sts_index[j]] = true;
  }
}

bool write_register_u16_sts(uint8_t id, uint8_t addr, uint16_t value) {
  uint8_t parameters[] = {addr, uint8_t(value & 0xFF), uint8_t(value >> 8)};
  uint8_t ack[ServoBusApi::MIN_PACKET_SIZE];
  servo_bus.set_servo_type(ServoType::STS);
  return servo_bus.send_command(id, ServoBusApi::Instruction::write, parameters, sizeof(parameters)) &&
         servo_bus.read_response(ack, sizeof(ack));
}

void set_torque_if_changed(uint8_t id, ServoType type, bool on) {
  TorqueState wanted = on ? TorqueState::on : TorqueState::off;
  if (host_torque_state[id] == wanted) return;
  servo_bus.set_servo_type(type);
  bool ok = on ? servo_bus.enable_torque(id) : servo_bus.disable_torque(id);
  if (ok) host_torque_state[id] = wanted;
}

bool is_full_torque_id(uint8_t id) {
  for (uint8_t full : failsafe.full_torque_ids) if (full == id) return true;
  return false;
}

// Freezes torqued servos where they are and lowers their torque limit (STS only).
// Returns false when no servo was under host torque, so there is nothing to hold.
bool trip_failsafe() {
  std::vector<uint8_t> held;
  std::vector<ServoType> types;
  for (uint8_t id : host_ids) {
    if (host_torque_state[id] != TorqueState::on) continue;
    held.push_back(id);
    types.push_back(type_of(id));
  }
  if (held.empty()) return false;

  uint8_t block[host_protocol::max_servos * state_len];
  bool received[host_protocol::max_servos];
  read_states(held, types, block, received);
  std::vector<uint8_t> ids;
  std::vector<uint16_t> goals;
  std::vector<ServoType> goal_types;
  for (size_t i = 0; i < held.size(); i++) {
    if (!received[i]) continue;  // position unknown: leave its goal alone
    ids.push_back(held[i]);
    goals.push_back(decode_u16(&block[i * state_len], types[i]));
    goal_types.push_back(types[i]);
  }
  write_goals(ids, goals, goal_types);

  for (size_t i = 0; i < held.size(); i++) {
    uint8_t id = held[i];
    if (types[i] != ServoType::STS || is_full_torque_id(id)) continue;
    servo_bus.set_servo_type(ServoType::STS);
    uint8_t* limit = servo_bus.read_register(id, static_cast<ServoBusApi::Register>(sts_torque_limit_addr), 2);
    saved_torque_limit[id] = limit ? host_protocol::get_u16(limit) : sts_torque_limit_max;
    torque_limit_saved[id] = true;
    write_register_u16_sts(id, sts_torque_limit_addr, failsafe.hold_torque_limit);
  }
  Serial.println("Host link lost: failsafe holding position");
  return true;
}

void clear_failsafe() {
  for (int id = 0; id < 253; id++) {
    if (!torque_limit_saved[id]) continue;
    write_register_u16_sts(id, sts_torque_limit_addr, saved_torque_limit[id]);
    torque_limit_saved[id] = false;
  }
  failsafe_latched = false;
}

void check_watchdog() {
  if (!watchdog_armed || millis() - host_last_command_ms < failsafe.timeout_ms) return;
  watchdog_armed = false;
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  if (trip_failsafe()) failsafe_latched = true;
  xSemaphoreGive(servo_bus_mutex);
}

void send_host_frame(host_protocol::MessageType type, const uint8_t* payload, uint8_t len) {
  uint8_t frame[host_protocol::max_frame];
  size_t size = host_protocol::encode(type, payload, len, frame);
  Serial.write(frame, size);  // one write so debug text from other tasks cannot split the frame
}

void send_host_error(host_protocol::ErrorCode code, host_protocol::MessageType request) {
  uint8_t payload[] = {static_cast<uint8_t>(code), static_cast<uint8_t>(request)};
  send_host_frame(host_protocol::MessageType::error, payload, sizeof(payload));
}

// Reply (info): version, n, n x (id, family)
void handle_ping() {
  using host_protocol::ServoFamily;
  int count = search_num;
  if (count > int(host_protocol::max_payload - 2) / 2) count = (host_protocol::max_payload - 2) / 2;
  uint8_t payload[host_protocol::max_payload];
  payload[0] = host_protocol::version;
  payload[1] = count;
  for (int i = 0; i < count; i++) {
    payload[2 + 2 * i] = list_id[i];
    payload[3 + 2 * i] = static_cast<uint8_t>(type_of(list_id[i]) == ServoType::STS ? ServoFamily::sts : ServoFamily::scs);
  }
  send_host_frame(host_protocol::MessageType::info, payload, 2 + 2 * count);
}

// Request: seq, flags, n, n x (id, goal u16). Reply (state): seq, flags, n, n x 11 bytes.
// While the failsafe is latched nothing is written; a command with the clear flag restores torque limits first.
void handle_command(const uint8_t* p, uint8_t len) {
  using namespace host_protocol;
  if (len < 3) return send_host_error(ErrorCode::bad_length, MessageType::command);
  uint8_t seq = p[0];
  bool torque = p[1] & command_flag_torque;
  bool clear = p[1] & command_flag_clear_failsafe;
  uint8_t count = p[2];
  if (count == 0 || count > max_servos) return send_host_error(ErrorCode::too_many_servos, MessageType::command);
  if (len != 3 + 3 * count) return send_host_error(ErrorCode::bad_length, MessageType::command);

  std::vector<uint8_t> ids(count);
  std::vector<uint16_t> goals(count);
  std::vector<ServoType> types(count);
  for (int i = 0; i < count; i++) {
    ids[i] = p[3 + 3 * i];
    goals[i] = get_u16(&p[4 + 3 * i]);
    types[i] = type_of(ids[i]);
  }

  uint8_t block[max_servos * state_len];
  bool received[max_servos];
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  if (failsafe_latched && clear) clear_failsafe();
  if (!failsafe_latched) {
    // Writing a goal turns torque on, so goals are only written while torque is wanted.
    if (torque) write_goals(ids, goals, types);
    for (int i = 0; i < count; i++) set_torque_if_changed(ids[i], types[i], torque);
  }
  read_states(ids, types, block, received);
  xSemaphoreGive(servo_bus_mutex);
  host_last_command_ms = millis();
  host_ids = ids;
  watchdog_armed = true;

  uint8_t reply[3 + max_servos * state_bytes_per_servo];
  reply[0] = seq;
  reply[1] = failsafe_latched ? state_flag_failsafe : 0;
  reply[2] = count;
  for (int i = 0; i < count; i++) {
    const uint8_t* s = &block[i * state_len];
    uint8_t* r = &reply[3 + i * state_bytes_per_servo];
    uint16_t position = decode_u16(&s[0], types[i]);
    int16_t speed = sign_magnitude(decode_u16(&s[2], types[i]), 15);
    int16_t load = sign_magnitude(decode_u16(&s[4], types[i]), 10);
    r[0] = ids[i];
    r[1] = received[i] ? 1 : 0;
    put_u16(&r[2], position);
    put_u16(&r[4], uint16_t(speed));
    put_u16(&r[6], uint16_t(load));
    r[8] = s[6];   // voltage, 0.1 V
    r[9] = s[7];   // temperature, C
    r[10] = s[9];  // status / alarm bits
    if (received[i]) {  // keep the web UI current while its own polling is paused
      pos_read[ids[i]] = position;
      speed_read[ids[i]] = speed;
      load_read[ids[i]] = load;
      voltage_read[ids[i]] = s[6];
      temp_read[ids[i]] = s[7];
      alarm_read[ids[i]] = s[9];
      if (!failsafe_latched) torque_list[ids[i]] = torque;
    }
  }
  send_host_frame(MessageType::state, reply, 3 + count * state_bytes_per_servo);
}

// Request: id, addr, len. Reply: id, addr, ok, data[len] (raw register bytes, zeros when not ok).
void handle_read_register(const uint8_t* p, uint8_t len) {
  using namespace host_protocol;
  if (len != 3 || p[2] == 0 || p[2] > 64) return send_host_error(ErrorCode::bad_length, MessageType::read_register);
  uint8_t id = p[0], addr = p[1], count = p[2];
  uint8_t reply[3 + 64] = {id, addr, 0};
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  servo_bus.set_servo_type(type_of(id));
  uint8_t* data = servo_bus.read_register(id, static_cast<ServoBusApi::Register>(addr), count);
  if (data) {
    reply[2] = 1;
    memcpy(&reply[3], data, count);
  }
  xSemaphoreGive(servo_bus_mutex);
  send_host_frame(MessageType::register_value, reply, 3 + count);
}

// Request: id, addr, data[1..8] (raw bytes in the servo's byte order). Reply: id, addr, ok.
// EEPROM registers need the lock register (STS 55, SCS 48) cleared first.
void handle_write_register(const uint8_t* p, uint8_t len) {
  using namespace host_protocol;
  if (len < 3 || len > 10) return send_host_error(ErrorCode::bad_length, MessageType::write_register);
  uint8_t id = p[0];
  uint8_t parameters[9];
  memcpy(parameters, &p[1], len - 1);  // addr followed by data
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  servo_bus.set_servo_type(type_of(id));
  uint32_t saved_timeout = servo_bus.get_timeout();
  servo_bus.set_timeout(host_register_write_timeout_ms);
  uint8_t ack[ServoBusApi::MIN_PACKET_SIZE];
  bool ok = servo_bus.send_command(id, ServoBusApi::Instruction::write, parameters, len - 1) &&
            servo_bus.read_response(ack, sizeof(ack));
  servo_bus.set_timeout(saved_timeout);
  if (ok && p[1] == torque_enable_addr) host_torque_state[id] = p[2] ? TorqueState::on : TorqueState::off;
  xSemaphoreGive(servo_bus_mutex);
  uint8_t reply[] = {id, p[1], uint8_t(ok ? 1 : 0)};
  send_host_frame(MessageType::register_written, reply, sizeof(reply));
}

// Request: timeout_ms u16, hold_torque_limit u16, n, n x full-torque id. Reply: ok.
void handle_configure_failsafe(const uint8_t* p, uint8_t len) {
  using namespace host_protocol;
  if (len < 5 || len != 5 + p[4]) return send_host_error(ErrorCode::bad_length, MessageType::configure_failsafe);
  uint16_t timeout_ms = get_u16(&p[0]);
  uint16_t hold_limit = get_u16(&p[2]);
  bool ok = timeout_ms >= 20 && hold_limit <= sts_torque_limit_max;
  if (ok) {
    failsafe.timeout_ms = timeout_ms;
    failsafe.hold_torque_limit = hold_limit;
    failsafe.full_torque_ids.assign(&p[5], &p[5] + p[4]);
  }
  uint8_t reply[] = {uint8_t(ok ? 1 : 0)};
  send_host_frame(MessageType::failsafe_configured, reply, sizeof(reply));
}

void dispatch_host_frame(const host_protocol::Parser& frame) {
  using host_protocol::MessageType;
  switch (frame.type()) {
    case MessageType::ping:               return handle_ping();
    case MessageType::command:            return handle_command(frame.payload(), frame.len());
    case MessageType::read_register:      return handle_read_register(frame.payload(), frame.len());
    case MessageType::write_register:     return handle_write_register(frame.payload(), frame.len());
    case MessageType::configure_failsafe: return handle_configure_failsafe(frame.payload(), frame.len());
    default: return send_host_error(host_protocol::ErrorCode::unknown_type, frame.type());
  }
}

void host_link_threading(void* pv_parameter) {
  for (auto& state : host_torque_state) state = TorqueState::unknown;
  host_protocol::Parser parser;
  while (1) {
    while (Serial.available()) {
      if (parser.push(Serial.read())) dispatch_host_frame(parser);
    }
    check_watchdog();
    vTaskDelay(1);
  }
}

void init_host_link() {
  xTaskCreate(&host_link_threading, "HostLink", 8192, NULL, 6, &host_link_handle);
}
