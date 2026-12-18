#pragma once
#include "sc_servo.h"
#include "sts_servo.h"
#include <math.h>

// Mutex protecting all servo_bus access (Serial1).
// Must be taken before any read/write to servo_bus or Servo* methods.
SemaphoreHandle_t servo_bus_mutex = nullptr;

// === Servo configuration ===
// Set to 1 for STS servos, 2 for SC servos
int servo_type_select = 2;    // 1=STS, 2=SC

// Derived constants (set in init_servo based on servo_type_select)
float servo_digital_range;
float servo_angle_range;
float servo_digital_middle;
int   servo_init_acc;
int   servo_max_speed;
int   max_speed_x;
int   servo_init_speed;

// Per-servo polymorphic pointers, allocated during scan.
// servos[id] is non-null for detected servos, null otherwise.
Servo* servos[253] = {nullptr};

// Fallback instances for servos not yet typed (before scan completes)
SCServo  sc_servo_fallback(&servo_bus, 0);
STSServo sts_servo_fallback(&servo_bus, 0);

// active_servo: default type for un-typed operations
Servo*   active_servo = nullptr;

// Get the Servo* for a given ID.
// Returns the typed servo from the servos[] array if available,
// otherwise falls back to the global default with the given ID.
inline Servo* servo_for_id(uint8_t id) {
  if (servos[id]) return servos[id];
  // Fallback for untyped servos (before scan or if inference failed)
  if (servo_type_select == 1) {
    sts_servo_fallback = STSServo(&servo_bus, id);
    return &sts_servo_fallback;
  } else {
    sc_servo_fallback = SCServo(&servo_bus, id);
    return &sc_servo_fallback;
  }
}


bool torque_list[253];

// Feedback buffers indexed by servo ID
int16_t  load_read[253];
int16_t  speed_read[253];
byte     voltage_read[253];
int      current_read[253];
int16_t  pos_read[253];
int16_t  goal_read[253];
int16_t  mode_read[253];
int16_t  temp_read[253];
uint8_t  alarm_read[253];

// Active servo list & search state
byte list_id[253];
byte search_num = 0;
bool searched_status = false;
bool search_finished = false;
bool search_cmd      = false;
byte active_num_in_list = 0;
int16_t active_servo_speed = 100;


// ----------- Core functions -----------

void write_servo_pos_ex(byte id, uint16_t position, uint16_t speed, uint8_t acc) {
  auto* s = servo_for_id(id);
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  if (s->type() == ServoBusApi::ServoType::STS && acc > 0 && s->info_loaded()) {
    static_cast<STSServo*>(s)->move_to_encoder_angle_with_accel(position, speed, acc);
  } else {
    servo_bus.set_servo_type(s->type());
    servo_bus.write_position(id, position, 0, speed);
  }
  xSemaphoreGive(servo_bus_mutex);
}

void write_servo_pos(byte id, uint16_t position, uint16_t time_ms, uint16_t speed) {
  auto* s = servo_for_id(id);
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  servo_bus.set_servo_type(s->type());
  servo_bus.write_position(id, position, time_ms, speed);
  xSemaphoreGive(servo_bus_mutex);
}


void get_feedback(byte servo_id) {
  auto* s = servo_for_id(servo_id);

  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  auto pos = s->read_encoder_angle();
  if (!pos) { xSemaphoreGive(servo_bus_mutex); return; }
  pos_read[servo_id] = *pos;

  auto goal = s->read_goal_position();
  if (goal) goal_read[servo_id] = *goal;

  auto spd = s->read_speed();
  if (spd) speed_read[servo_id] = *spd;

  auto load = s->read_load();
  if (load) load_read[servo_id] = *load;

  auto volt = s->read_voltage();
  if (volt) voltage_read[servo_id] = (byte)(*volt * 10);  // store as raw (tenths of volts)

  auto temp = s->read_temperature();
  if (temp) temp_read[servo_id] = (int16_t)*temp;

  auto cur = s->read_current();
  if (cur) current_read[servo_id] = *cur;

  auto mode = s->read_mode();
  if (mode) mode_read[servo_id] = *mode;

  auto torq = s->is_torque_enabled();
  if (torq) torque_list[servo_id] = *torq;

  auto alarm = s->read_alarm_status();
  if (alarm) alarm_read[servo_id] = *alarm;
  xSemaphoreGive(servo_bus_mutex);
}


// Telemetry for every listed servo with as few bus transactions as possible:
//   STS: one sync read of registers 33-70 for all of them (mode, torque, goal, position, speed, load,
//        voltage, temperature, alarm bits, current), instead of ten single reads per servo.
//   SCS: one read of registers 40-65 per servo, plus its angle limits for the mode (SCS has no mode
//        register; 0/0 limits mean motor mode).
// Decoding matches the library's single-register readers. A servo that does not answer keeps its old values.
namespace feedback {
constexpr int batch = 10;  // IDs per sync_read_block call (ServoBusApi::max_servo_count, which is private)
constexpr uint8_t sts_start = 33, sts_len = 70 - 33 + 1;
constexpr uint8_t sc_start = 40, sc_len = 65 - 40 + 1;

uint16_t u16(const uint8_t* b, bool sts) { return sts ? uint16_t(b[0] | (b[1] << 8)) : uint16_t((b[0] << 8) | b[1]); }
int16_t sign_bit(uint16_t raw, int bit, uint16_t mask) { return (raw & (1u << bit)) ? -int16_t(raw & mask) : int16_t(raw & mask); }

// block[0] is register `start`.
void store(uint8_t id, const uint8_t* block, uint8_t start, bool sts) {
  auto at = [&](uint8_t reg) { return &block[reg - start]; };
  torque_list[id] = *at(40) != 0;
  goal_read[id] = u16(at(42), sts);
  pos_read[id] = u16(at(56), sts);
  speed_read[id] = sign_bit(u16(at(58), sts), 15, 0x7FFF);
  load_read[id] = sign_bit(u16(at(60), sts), 10, 0x03FF);
  voltage_read[id] = *at(62);
  temp_read[id] = *at(63);
  alarm_read[id] = *at(65);
  if (sts) {
    mode_read[id] = *at(33);
    int16_t raw_current = sign_bit(u16(at(69), sts), 15, 0x7FFF);
    current_read[id] = (raw_current * 65) / 10;  // 6.5 mA per unit, as ServoBusApi::read_current
  }
}
}  // namespace feedback

void refresh_feedback_all() {
  uint8_t sts_ids[feedback::batch];
  int sts_count = 0;
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  for (int i = 0; i < search_num; i++) {
    uint8_t id = list_id[i];
    auto* s = servo_for_id(id);
    if (s->type() == ServoBusApi::ServoType::STS) {
      // sync_read_block takes up to max_servo_count IDs per call; flush when full.
      sts_ids[sts_count++] = id;
      if (sts_count < feedback::batch) continue;
    } else {
      servo_bus.set_servo_type(s->type());
      uint8_t* data = servo_bus.read_register(id, static_cast<ServoBusApi::Register>(feedback::sc_start), feedback::sc_len);
      if (data) {
        uint8_t block[feedback::sc_len];
        memcpy(block, data, feedback::sc_len);
        feedback::store(id, block, feedback::sc_start, false);
        auto mode = s->read_mode();
        if (mode) mode_read[id] = *mode;
      }
      continue;
    }
    // A full batch of STS IDs: read it now.
    uint8_t out[feedback::batch * feedback::sts_len];
    bool received[feedback::batch];
    servo_bus.set_servo_type(ServoBusApi::ServoType::STS);
    servo_bus.sync_read_block(sts_ids, sts_count, feedback::sts_start, feedback::sts_len, out, received);
    for (int j = 0; j < sts_count; j++)
      if (received[j]) feedback::store(sts_ids[j], &out[j * feedback::sts_len], feedback::sts_start, true);
    sts_count = 0;
  }
  if (sts_count > 0) {
    uint8_t out[feedback::batch * feedback::sts_len];
    bool received[feedback::batch];
    servo_bus.set_servo_type(ServoBusApi::ServoType::STS);
    servo_bus.sync_read_block(sts_ids, sts_count, feedback::sts_start, feedback::sts_len, out, received);
    for (int j = 0; j < sts_count; j++)
      if (received[j]) feedback::store(sts_ids[j], &out[j * feedback::sts_len], feedback::sts_start, true);
  }
  xSemaphoreGive(servo_bus_mutex);
}


void init_servo() {
  servo_bus_mutex = xSemaphoreCreateMutex();

  Serial1.begin(1000000, SERIAL_8N1, S_RXD, S_TXD);
  servo_bus.set_serial(&Serial1);
  servo_bus.set_echo_enabled(false);    // Waveshare board: HW TX/RX isolation
  while (!Serial1) {}

  // Configure type-specific constants
  if (servo_type_select == 1) {
    servo_digital_range  = 4095.0;
    servo_angle_range    = 360.0;
    servo_digital_middle = 2047.0;
    servo_init_acc       = 100;
    servo_max_speed      = 4000;
    max_speed_x         = 4000;
    servo_init_speed     = 2000;
    active_servo = &sts_servo_fallback;
    servo_bus.set_servo_type(ServoBusApi::ServoType::STS);
  } else {
    servo_digital_range  = 1023.0;
    servo_angle_range    = 210.0;
    servo_digital_middle = 511.0;
    servo_init_acc       = 0;
    servo_max_speed      = 1500;
    max_speed_x         = 1500;
    servo_init_speed     = 1500;
    active_servo = &sc_servo_fallback;
    servo_bus.set_servo_type(ServoBusApi::ServoType::SC);
  }

  for (int i = 0; i < 253; i++) {
    torque_list[i] = true;
  }
}


void set_middle(byte input_id) {
  if (servo_type_select == 1) {
    auto* s = servo_for_id(input_id);
    xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
    servo_bus.set_servo_type(s->type());
    servo_bus.set_offset(input_id, 0);
    xSemaphoreGive(servo_bus_mutex);
  }
}


void set_mode(byte input_id, byte input_mode) {
  auto* s = servo_for_id(input_id);
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  if (input_mode == 0) {
    s->restore_position_mode();
  } else if (input_mode == 3) {
    s->enable_motor_mode();
  }
  xSemaphoreGive(servo_bus_mutex);
}


void set_servo_id(byte id_select, byte id_set) {
  if (id_set > max_id) { max_id = id_set; }
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  servo_bus.set_servo_type(active_servo->type());
  servo_bus.set_servo_id_permanent(id_select, id_set);
  xSemaphoreGive(servo_bus_mutex);
}


void stop_servo(byte servo_id) {
  auto* s = servo_for_id(servo_id);
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  s->disable_torque();
  delay(10);
  s->enable_torque();
  xSemaphoreGive(servo_bus_mutex);
}


void set_servo_torque(byte servo_id, uint8_t enable_cmd) {
  auto* s = servo_for_id(servo_id);
  xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
  if (enable_cmd) {
    // The servo drives to its goal register when torque comes on. That register can be stale (the servo
    // was moved by hand, or its center offset changed), so make the goal the present position first.
    auto present = s->read_encoder_angle();
    if (present) {
      servo_bus.set_servo_type(s->type());
      servo_bus.write_word(servo_id, ServoBusApi::Register::goal_position_l, static_cast<uint16_t>(*present));
    }
    s->enable_torque();
  } else {
    s->disable_torque();
  }
  xSemaphoreGive(servo_bus_mutex);
}