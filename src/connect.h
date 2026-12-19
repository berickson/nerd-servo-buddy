#pragma once
#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include "web_page.h"


WebServer server(80);


void handle_root() {
  // send_P streams the page from flash. send() first copies all ~67 KB into one heap String, which fails
  // (an empty 200 reply) once the heap is fragmented.
  server.send_P(200, "text/html", index_html);
}


// Telemetry for every listed servo, as served by /api/status_all and pushed on the stream. Written into the
// caller's buffer (no heap): each servo takes at most ~170 bytes, so 8 KB holds ~45 servos. Servos that don't
// fit are left out; the JSON stays valid. Returns the length written.
constexpr size_t status_json_cap = 8192;
size_t status_json(char* buf, size_t cap){
  size_t n = 0;
  auto put = [&](const char* fmt, auto... args){
    if(n >= cap) return false;
    int w = snprintf(buf + n, cap - n, fmt, args...);
    if(w < 0 || (size_t)w >= cap - n) return false;
    n += w; return true;
  };
  put("{\"servos\":[");
  for(int i = 0; i < search_num; i++){
    uint8_t id = list_id[i];
    Servo* s = servos[id];
    bool is_sts = s && (s->type() == ServoBusApi::ServoType::STS);
    size_t before = n;
    bool ok = put("%s{\"id\":%d,\"type\":\"%s\",\"pos\":%d,\"goal\":%d,\"speed\":%d,\"load\":%d,\"voltage\":%d.%d,"
                  "\"temp\":%d,\"current\":%d,\"mode\":%d,\"torque\":%s,\"range\":%d,\"alarm\":%d}",
                  i > 0 ? "," : "", id, is_sts ? "STS" : "SC", pos_read[id], goal_read[id], speed_read[id],
                  load_read[id], voltage_read[id] / 10, voltage_read[id] % 10, temp_read[id], current_read[id],
                  mode_read[id], torque_list[id] ? "true" : "false",
                  s ? (int)s->full_range() : (int)servo_digital_range, alarm_read[id]);
    if(!ok || cap - n < 3){ n = before; break; }  // keep room for the closing "]}"
  }
  if(n + 3 <= cap){ memcpy(buf + n, "]}", 3); n += 2; }
  return n;
}

// Telemetry stream on port 81 (Server-Sent Events). The page keeps one connection open and the board pushes
// status_json() stream_hz times a second, instead of the page opening a new connection for every poll (the web
// server closes each connection, which costs 50-80 ms per request over Wi-Fi). Frames are sent without
// blocking: if a client's socket is full, that client misses the frame.
#include <lwip/sockets.h>
constexpr int stream_port = 81;
constexpr int stream_hz = 30;
constexpr int max_stream_clients = 4;
NetworkServer stream_server(stream_port);
NetworkClient stream_clients[max_stream_clients];

void accept_stream_client(){
  NetworkClient c = stream_server.accept();
  if(!c) return;
  // Discard the request headers (up to the blank line, or 200 ms).
  unsigned long t0 = millis();
  int line_len = 0;
  while(c.connected() && millis() - t0 < 200){
    if(!c.available()){ delay(1); continue; }
    char ch = c.read();
    if(ch == '\n'){ if(line_len == 0) break; line_len = 0; }
    else if(ch != '\r') line_len++;
  }
  for(auto& slot : stream_clients){
    if(slot && slot.connected()) continue;
    slot.stop();
    c.setNoDelay(true);
    c.print("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n"
            "Access-Control-Allow-Origin: *\r\nConnection: keep-alive\r\n\r\n");
    slot = c;
    return;
  }
  c.stop();  // all slots busy
}

void stream_threading(void* pv_parameter){
  stream_server.begin();
  stream_server.setNoDelay(true);
  TickType_t last_wake = xTaskGetTickCount();
  while(1){
    accept_stream_client();
    bool any = false;
    for(auto& c : stream_clients){
      if(c && !c.connected()) c.stop();
      if(c) any = true;
    }
    if(any){
      static char msg[status_json_cap + 16];  // "data: " + JSON + "\n\n", built in place: no heap per frame
      size_t len = 6;
      memcpy(msg, "data: ", 6);
      len += status_json(msg + 6, status_json_cap);
      memcpy(msg + len, "\n\n", 2); len += 2;
      for(auto& c : stream_clients){
        if(!c) continue;
        int sent = send(c.fd(), msg, len, MSG_DONTWAIT);
        if(sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;  // full: skip this frame
        if(sent != (int)len) c.stop();  // error or partial frame: drop; the browser reconnects
      }
    }
    vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(1000 / stream_hz));
  }
}

void init_web_ctrl_server(){
  server.on("/", handle_root);

  // === JSON API endpoints ===

  server.on("/api/scan", [](){
    String json = "{\"servos\":[";
    for(int i = 0; i < search_num; i++){
      if(i > 0) json += ",";
      uint8_t id = list_id[i];
      Servo* s = servos[id];
      bool is_sts = s && (s->type() == ServoBusApi::ServoType::STS);
      json += "{\"id\":" + String(id);
      json += ",\"type\":\"" + String(is_sts ? "STS" : "SC") + "\"";
      json += ",\"range\":" + String(s ? s->full_range() : (int)servo_digital_range);
      json += ",\"middle\":" + String(s ? s->full_range() / 2 : (int)servo_digital_middle);
      json += ",\"hasCurrent\":" + String(s && s->current_supported() ? "true" : "false");
      String sname = get_servo_name(id);
      json += ",\"name\":\"";
      // Escape quotes in name for JSON safety
      for (unsigned int ci = 0; ci < sname.length(); ci++) {
        char ch = sname.charAt(ci);
        if (ch == '"' || ch == '\\') json += '\\';
        json += ch;
      }
      json += "\"";
      json += "}";
    }
    json += "]}";
    server.send(200, "application/json", json);
  });

  server.on("/api/heap", [](){
    server.send(200, "application/json", "{\"free\":" + String(ESP.getFreeHeap()) + ",\"min_free\":" + String(ESP.getMinFreeHeap()) +
                ",\"largest_block\":" + String(ESP.getMaxAllocHeap()) + ",\"uptime_s\":" + String(millis() / 1000) + "}");
  });

  server.on("/api/status_all", [](){
    static char json[status_json_cap];  // web server task only; the stream task has its own buffer
    size_t len = status_json(json, sizeof(json));
    server.send_P(200, "application/json", json, len);  // send_P writes the buffer as is; send() would copy it to a String
  });

  server.on("/api/setpos", [](){
    if(!server.hasArg("id") || !server.hasArg("pos")){
      server.send(400, "application/json", "{\"error\":\"missing id or pos\"}");
      return;
    }
    int id = server.arg("id").toInt();
    int pos = server.arg("pos").toInt();
    int speed = server.hasArg("speed") ? server.arg("speed").toInt() : active_servo_speed;
    int acc = server.hasArg("acc") ? server.arg("acc").toInt() : servo_init_acc;

    if(id < 0 || id > 252 || !servos[id]){
      server.send(404, "application/json", "{\"error\":\"servo not found\"}");
      return;
    }

    int range = servos[id]->full_range();
    pos = constrain(pos, 0, range);
    speed = constrain(speed, 1, (int)servo_max_speed);
    acc = constrain(acc, 0, 255);

    write_servo_pos_ex(id, pos, speed, acc);
    server.send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/rescan", [](){
    search_cmd = true;
    server.send(200, "application/json", "{\"ok\":true,\"message\":\"scan started\"}");
  });

  server.on("/api/scan_status", [](){
    String json = "{\"scanning\":";
    json += searched_status ? "true" : "false";
    json += ",\"finished\":";
    json += search_finished ? "true" : "false";
    json += "}";
    server.send(200, "application/json", json);
  });

  server.on("/api/stop", [](){
    if(!server.hasArg("id")){
      server.send(400, "application/json", "{\"error\":\"missing id\"}");
      return;
    }
    int id = server.arg("id").toInt();
    if(id < 0 || id > 252 || !servos[id]){
      server.send(404, "application/json", "{\"error\":\"servo not found\"}");
      return;
    }
    int mode = mode_read[id];
    if(mode == 3) {
      xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
      servo_for_id(id)->set_motor_speed(0);
      xSemaphoreGive(servo_bus_mutex);
    } else {
      stop_servo(id);
    }
    server.send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/torque", [](){
    if(!server.hasArg("id") || !server.hasArg("enable")){
      server.send(400, "application/json", "{\"error\":\"missing id or enable\"}");
      return;
    }
    int id = server.arg("id").toInt();
    int enable = server.arg("enable").toInt();

    if(id < 0 || id > 252 || !servos[id]){
      server.send(404, "application/json", "{\"error\":\"servo not found\"}");
      return;
    }

    set_servo_torque(id, enable);
    torque_list[id] = (enable != 0);
    server.send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/torque_limit", [](){
    if(!server.hasArg("id")){
      server.send(400, "application/json", "{\"error\":\"missing id\"}");
      return;
    }
    int id = server.arg("id").toInt();
    if(id < 0 || id > 252 || !servos[id]){
      server.send(404, "application/json", "{\"error\":\"servo not found\"}");
      return;
    }
    if(servos[id]->type() != ServoBusApi::ServoType::STS){
      server.send(400, "application/json", "{\"error\":\"torque limit only supported on STS servos\"}");
      return;
    }
    auto* sts = static_cast<STSServo*>(servos[id]);
    if(server.hasArg("value")){
      // Never above the servo's saved Max Torque (reg 16): the servo itself doesn't enforce it.
      int val = constrain(server.arg("value").toInt(), 0, 1000);
      xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
      auto max_torque = servo_bus.read_word(id, ServoBusApi::Register::max_torque_limit_l);
      bool ok = max_torque.has_value();
      if(ok){
        if(val > *max_torque) val = *max_torque;
        ok = sts->set_torque_limit((uint16_t)val);
      }
      xSemaphoreGive(servo_bus_mutex);
      if(ok) server.send(200, "application/json", "{\"ok\":true,\"value\":" + String(val) + "}");
      else server.send(500, "application/json", "{\"error\":\"write failed\"}");
    } else {
      xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
      uint16_t val = sts->read_torque_limit();
      xSemaphoreGive(servo_bus_mutex);
      server.send(200, "application/json", "{\"value\":" + String(val) + "}");
    }
  });

  server.on("/api/angle_limits", [](){
    if(!server.hasArg("id")){
      server.send(400, "application/json", "{\"error\":\"missing id\"}");
      return;
    }
    int id = server.arg("id").toInt();
    if(id < 0 || id > 252 || !servos[id]){
      server.send(404, "application/json", "{\"error\":\"servo not found\"}");
      return;
    }
    if(server.hasArg("min") && server.hasArg("max")){
      int minVal = server.arg("min").toInt();
      int maxVal = server.arg("max").toInt();
      int range = servos[id]->full_range();
      if(minVal < 0 || maxVal < 0 || minVal > range || maxVal > range || minVal >= maxVal){
        server.send(400, "application/json", "{\"error\":\"invalid angle limits\"}");
        return;
      }
      xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
      bool ok = servos[id]->write_angle_limits((uint16_t)minVal, (uint16_t)maxVal);
      xSemaphoreGive(servo_bus_mutex);
      if(ok){
        server.send(200, "application/json", "{\"ok\":true}");
      } else {
        server.send(500, "application/json", "{\"error\":\"write failed\"}");
      }
    } else {
      xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
      auto limits = servos[id]->read_angle_limits();
      xSemaphoreGive(servo_bus_mutex);
      if(limits){
        String json = "{\"min\":" + String(limits->min_angle) + ",\"max\":" + String(limits->max_angle) + "}";
        server.send(200, "application/json", json);
      } else {
        server.send(500, "application/json", "{\"error\":\"read failed\"}");
      }
    }
  });

  // Center (STS only): permanently change where the servo's position scale sits, by writing its offset.
  //   GET /api/center?id=N                         preview: present position, offset, limits, and what
  //                                                each action would do to them
  //   GET /api/center?id=N&action=here&limits=...  make the present position read 2048
  //   GET /api/center?id=N&action=clear&limits=... set the offset back to 0
  // A new offset shifts every reported position, so saved angle limits would point at different physical
  // angles. When limits are set, `limits` must be `shift` (move them by the same amount, keeping the physical
  // stops) or `keep` (keep the numbers). Torque must be off, since goals also move with the offset.
  server.on("/api/center", [](){
    if(!server.hasArg("id")){
      server.send(400, "application/json", "{\"error\":\"missing id\"}");
      return;
    }
    int id = server.arg("id").toInt();
    if(id < 0 || id > 252 || !servos[id]){
      server.send(404, "application/json", "{\"error\":\"servo not found\"}");
      return;
    }
    if(servos[id]->type() != ServoBusApi::ServoType::STS){
      server.send(400, "application/json", "{\"error\":\"center offset is supported on STS servos only\"}");
      return;
    }
    auto* sts = static_cast<STSServo*>(servos[id]);
    xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
    auto offset = sts->read_offset();
    auto present = sts->read_encoder_angle();
    auto limits = sts->read_angle_limits();
    servo_bus.set_servo_type(ServoBusApi::ServoType::STS);
    auto torque = servo_bus.read_byte(id, ServoBusApi::Register::torque_enable);
    xSemaphoreGive(servo_bus_mutex);
    if(!offset || !present || !limits || !torque){
      server.send(500, "application/json", "{\"error\":\"read failed\"}");
      return;
    }
    const int range = sts->full_range();
    const int lim_min = limits->min_angle, lim_max = limits->max_angle;
    // 0..range means no limits; 0/0 puts STS servos in multi-turn mode. Neither has stops to move.
    const bool has_limits = !(lim_min == 0 && (lim_max == range || lim_max == 0));
    // Reported positions wrap at 0/4096, so offsets and shifts are only defined modulo 4096. Bring them into
    // -2048..2047. The register holds only -2047..2047; for -2048 (raw position exactly 0) use -2047, which
    // leaves that position reading 2047, one step off center.
    auto wrap = [](int v) { v %= 4096; if(v > 2047) v -= 4096; if(v < -2048) v += 4096; return v; };
    int here_wrapped = wrap(*offset + (*present - 2048));
    const int here_offset = here_wrapped < -ServoBusApi::max_offset ? -ServoBusApi::max_offset : here_wrapped;

    // What an action does: the new offset, how far reported positions move, and the shifted limits.
    auto describe = [&](int new_offset) {
      int shift = wrap(*offset - new_offset);
      int smin = lim_min + shift, smax = lim_max + shift;
      bool offset_ok = new_offset >= -ServoBusApi::max_offset && new_offset <= ServoBusApi::max_offset;
      bool shift_ok = smin >= 0 && smax <= range;
      return "{\"offset\":" + String(new_offset) + ",\"offset_ok\":" + (offset_ok ? "true" : "false") +
             ",\"position_shift\":" + String(shift) + ",\"shifted_min\":" + String(smin) +
             ",\"shifted_max\":" + String(smax) + ",\"shift_fits\":" + (shift_ok ? "true" : "false") + "}";
    };

    String action = server.arg("action");
    if(action.length() == 0){
      String json = "{\"offset\":" + String(*offset) + ",\"present\":" + String(*present) +
                    ",\"torque\":" + (*torque ? "true" : "false") + ",\"min\":" + String(lim_min) +
                    ",\"max\":" + String(lim_max) + ",\"has_limits\":" + (has_limits ? "true" : "false") +
                    ",\"here\":" + describe(here_offset) + ",\"clear\":" + describe(0) + "}";
      server.send(200, "application/json", json);
      return;
    }
    if(action != "here" && action != "clear"){
      server.send(400, "application/json", "{\"error\":\"action must be here or clear\"}");
      return;
    }
    if(*torque){
      server.send(409, "application/json", "{\"error\":\"turn torque off first\"}");
      return;
    }
    int new_offset = (action == "here") ? here_offset : 0;
    if(new_offset < -ServoBusApi::max_offset || new_offset > ServoBusApi::max_offset){
      server.send(400, "application/json", "{\"error\":\"new offset " + String(new_offset) + " is outside -2047..2047\"}");
      return;
    }
    String lim = server.arg("limits");
    if(has_limits && lim != "shift" && lim != "keep"){
      server.send(400, "application/json", "{\"error\":\"angle limits are set: pass limits=shift or limits=keep\"}");
      return;
    }
    int shift = wrap(*offset - new_offset);
    bool do_shift = has_limits && lim == "shift" && shift != 0;
    int smin = lim_min + shift, smax = lim_max + shift;
    if(do_shift && (smin < 0 || smax > range)){
      server.send(409, "application/json", "{\"error\":\"shifted limits " + String(smin) + "-" + String(smax) +
                  " would fall outside 0-" + String(range) + "\"}");
      return;
    }
    xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
    bool offset_written = sts->write_offset(new_offset);
    bool limits_written = !do_shift || (offset_written && sts->write_angle_limits(smin, smax));
    auto new_present = sts->read_encoder_angle();
    xSemaphoreGive(servo_bus_mutex);
    if(!offset_written){
      server.send(500, "application/json", "{\"error\":\"offset write failed; nothing changed\"}");
      return;
    }
    if(!limits_written){
      server.send(500, "application/json", "{\"error\":\"offset written, but shifting the limits failed: they now sit " +
                  String(-shift) + " steps away from their old physical angles\"}");
      return;
    }
    String json = "{\"ok\":true,\"offset\":" + String(new_offset) + ",\"present\":" +
                  String(new_present ? *new_present : -1) + ",\"min\":" + String(do_shift ? smin : lim_min) +
                  ",\"max\":" + String(do_shift ? smax : lim_max) + "}";
    server.send(200, "application/json", json);
  });

  server.on("/api/set_id", [](){
    if(!server.hasArg("id") || !server.hasArg("new_id")){
      server.send(400, "application/json", "{\"error\":\"missing id or new_id\"}");
      return;
    }
    int id = server.arg("id").toInt();
    int new_id = server.arg("new_id").toInt();
    if(id < 0 || id > 252 || !servos[id]){
      server.send(404, "application/json", "{\"error\":\"servo not found\"}");
      return;
    }
    if(new_id < 0 || new_id > 252){
      server.send(400, "application/json", "{\"error\":\"new_id out of range\"}");
      return;
    }
    xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
    bool ok = servos[id]->set_id((uint8_t)new_id);
    xSemaphoreGive(servo_bus_mutex);
    if(ok){
      // Move servo pointer to new ID slot
      servos[new_id] = servos[id];
      servos[id] = nullptr;
      // Migrate servo name to new ID
      migrate_servo_name((uint8_t)id, (uint8_t)new_id);
      // Update list_id
      for(int i = 0; i < search_num; i++){
        if(list_id[i] == id){ list_id[i] = new_id; break; }
      }
      server.send(200, "application/json", "{\"ok\":true,\"new_id\":" + String(new_id) + "}");
    } else {
      server.send(500, "application/json", "{\"error\":\"set_id failed\"}");
    }
  });

  server.on("/api/tuning", [](){
    if(!server.hasArg("id")){
      server.send(400, "application/json", "{\"error\":\"missing id\"}");
      return;
    }
    int id = server.arg("id").toInt();
    if(id < 0 || id > 252 || !servos[id]){
      server.send(404, "application/json", "{\"error\":\"servo not found\"}");
      return;
    }
    bool is_sts = servos[id]->type() == ServoBusApi::ServoType::STS;
    if(server.hasArg("p")){
      bool ok = false;
      if(is_sts){
        auto* sts = static_cast<STSServo*>(servos[id]);
        STSServo::TuningConfig cfg;
        cfg.p_coefficient = constrain(server.arg("p").toInt(), 0, 254);
        cfg.d_coefficient = constrain(server.arg("d").toInt(), 0, 254);
        cfg.i_coefficient = constrain(server.arg("i").toInt(), 0, 254);
        cfg.min_starting_force = constrain(server.arg("min_start").toInt(), 0, 1000);
        cfg.cw_dead = constrain(server.arg("cw_dead").toInt(), 0, 32);
        cfg.ccw_dead = constrain(server.arg("ccw_dead").toInt(), 0, 32);
        xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
        ok = sts->write_tuning_config(cfg);
        xSemaphoreGive(servo_bus_mutex);
      } else {
        auto* sc = static_cast<SCServo*>(servos[id]);
        SCServo::TuningConfig cfg;
        cfg.p_coefficient = constrain(server.arg("p").toInt(), 0, 254);
        cfg.d_coefficient = constrain(server.arg("d").toInt(), 0, 254);
        cfg.i_coefficient = constrain(server.arg("i").toInt(), 0, 254);
        cfg.min_starting_force = constrain(server.arg("min_start").toInt(), 0, 1000);
        cfg.cw_dead = constrain(server.arg("cw_dead").toInt(), 0, 32);
        cfg.ccw_dead = constrain(server.arg("ccw_dead").toInt(), 0, 32);
        cfg.hysteresis = constrain(server.arg("hysteresis").toInt(), 0, 32);
        xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
        ok = sc->write_tuning_config(cfg);
        xSemaphoreGive(servo_bus_mutex);
      }
      if(ok) server.send(200, "application/json", "{\"ok\":true}");
      else server.send(500, "application/json", "{\"error\":\"write failed\"}");
    } else {
      String json = "{";
      if(is_sts){
        auto* sts = static_cast<STSServo*>(servos[id]);
        xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
        auto cfg = sts->read_tuning_config();
        xSemaphoreGive(servo_bus_mutex);
        if(!cfg){ server.send(500, "application/json", "{\"error\":\"read failed\"}"); return; }
        json += "\"p\":" + String(cfg->p_coefficient);
        json += ",\"d\":" + String(cfg->d_coefficient);
        json += ",\"i\":" + String(cfg->i_coefficient);
        json += ",\"min_start\":" + String(cfg->min_starting_force);
        json += ",\"cw_dead\":" + String(cfg->cw_dead);
        json += ",\"ccw_dead\":" + String(cfg->ccw_dead);
      } else {
        auto* sc = static_cast<SCServo*>(servos[id]);
        xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
        auto cfg = sc->read_tuning_config();
        xSemaphoreGive(servo_bus_mutex);
        if(!cfg){ server.send(500, "application/json", "{\"error\":\"read failed\"}"); return; }
        json += "\"p\":" + String(cfg->p_coefficient);
        json += ",\"d\":" + String(cfg->d_coefficient);
        json += ",\"i\":" + String(cfg->i_coefficient);
        json += ",\"min_start\":" + String(cfg->min_starting_force);
        json += ",\"cw_dead\":" + String(cfg->cw_dead);
        json += ",\"ccw_dead\":" + String(cfg->ccw_dead);
        json += ",\"hysteresis\":" + String(cfg->hysteresis);
      }
      json += "}";
      server.send(200, "application/json", json);
    }
  });

  server.on("/api/safety", [](){
    if(!server.hasArg("id")){
      server.send(400, "application/json", "{\"error\":\"missing id\"}");
      return;
    }
    int id = server.arg("id").toInt();
    if(id < 0 || id > 252 || !servos[id]){
      server.send(404, "application/json", "{\"error\":\"servo not found\"}");
      return;
    }
    bool is_sts = servos[id]->type() == ServoBusApi::ServoType::STS;
    if(server.hasArg("max_temp")){
      bool ok = false;
      if(is_sts){
        auto* sts = static_cast<STSServo*>(servos[id]);
        STSServo::SafetyConfig cfg;
        cfg.max_temp = constrain(server.arg("max_temp").toInt(), 0, 255);
        cfg.max_voltage = constrain(server.arg("max_voltage").toInt(), 0, 255);
        cfg.min_voltage = constrain(server.arg("min_voltage").toInt(), 0, 255);
        cfg.max_torque = constrain(server.arg("max_torque").toInt(), 0, 1000);
        cfg.protection_current = constrain(server.arg("prot_current").toInt(), 0, 511);
        cfg.protective_torque = constrain(server.arg("prot_torque").toInt(), 0, 100);
        cfg.protection_time = constrain(server.arg("prot_time").toInt(), 0, 254);
        cfg.overload_torque = constrain(server.arg("overload_torque").toInt(), 0, 100);
        cfg.overcurrent_prot_time = constrain(server.arg("overcurrent_time").toInt(), 0, 254);
        cfg.unload_conditions = constrain(server.arg("unload").toInt(), 0, 63);
        cfg.led_alarm_conditions = constrain(server.arg("led_alarm").toInt(), 0, 63);
        xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
        ok = sts->write_safety_config(cfg);
        // The servo loads Max Torque into Torque Limit only at power-up; apply it now too.
        if(ok) ok = sts->set_torque_limit(cfg.max_torque);
        xSemaphoreGive(servo_bus_mutex);
      } else {
        auto* sc = static_cast<SCServo*>(servos[id]);
        SCServo::SafetyConfig cfg;
        cfg.max_temp = constrain(server.arg("max_temp").toInt(), 0, 100);
        cfg.max_voltage = constrain(server.arg("max_voltage").toInt(), 0, 254);
        cfg.min_voltage = constrain(server.arg("min_voltage").toInt(), 0, 254);
        cfg.max_torque = constrain(server.arg("max_torque").toInt(), 0, 1000);
        cfg.protective_torque = constrain(server.arg("prot_torque").toInt(), 0, 100);
        cfg.protection_time = constrain(server.arg("prot_time").toInt(), 0, 254);
        cfg.overload_torque = constrain(server.arg("overload_torque").toInt(), 0, 100);
        cfg.unload_conditions = constrain(server.arg("unload").toInt(), 0, 37);
        cfg.led_alarm_conditions = constrain(server.arg("led_alarm").toInt(), 0, 37);
        xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
        ok = sc->write_safety_config(cfg);
        xSemaphoreGive(servo_bus_mutex);
      }
      if(ok) server.send(200, "application/json", "{\"ok\":true}");
      else server.send(500, "application/json", "{\"error\":\"write failed\"}");
    } else {
      String json = "{";
      if(is_sts){
        auto* sts = static_cast<STSServo*>(servos[id]);
        xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
        auto cfg = sts->read_safety_config();
        xSemaphoreGive(servo_bus_mutex);
        if(!cfg){ server.send(500, "application/json", "{\"error\":\"read failed\"}"); return; }
        json += "\"max_temp\":" + String(cfg->max_temp);
        json += ",\"max_voltage\":" + String(cfg->max_voltage);
        json += ",\"min_voltage\":" + String(cfg->min_voltage);
        json += ",\"max_torque\":" + String(cfg->max_torque);
        json += ",\"prot_current\":" + String(cfg->protection_current);
        json += ",\"prot_torque\":" + String(cfg->protective_torque);
        json += ",\"prot_time\":" + String(cfg->protection_time);
        json += ",\"overload_torque\":" + String(cfg->overload_torque);
        json += ",\"overcurrent_time\":" + String(cfg->overcurrent_prot_time);
        json += ",\"unload\":" + String(cfg->unload_conditions);
        json += ",\"led_alarm\":" + String(cfg->led_alarm_conditions);
      } else {
        auto* sc = static_cast<SCServo*>(servos[id]);
        xSemaphoreTake(servo_bus_mutex, portMAX_DELAY);
        auto cfg = sc->read_safety_config();
        xSemaphoreGive(servo_bus_mutex);
        if(!cfg){ server.send(500, "application/json", "{\"error\":\"read failed\"}"); return; }
        json += "\"max_temp\":" + String(cfg->max_temp);
        json += ",\"max_voltage\":" + String(cfg->max_voltage);
        json += ",\"min_voltage\":" + String(cfg->min_voltage);
        json += ",\"max_torque\":" + String(cfg->max_torque);
        json += ",\"prot_torque\":" + String(cfg->protective_torque);
        json += ",\"prot_time\":" + String(cfg->protection_time);
        json += ",\"overload_torque\":" + String(cfg->overload_torque);
        json += ",\"unload\":" + String(cfg->unload_conditions);
        json += ",\"led_alarm\":" + String(cfg->led_alarm_conditions);
      }
      json += "}";
      server.send(200, "application/json", json);
    }
  });

  server.on("/api/set_name", [](){
    if(!server.hasArg("id")){
      server.send(400, "application/json", "{\"error\":\"missing id\"}");
      return;
    }
    int id = server.arg("id").toInt();
    if(id < 0 || id > 252){
      server.send(400, "application/json", "{\"error\":\"id out of range\"}");
      return;
    }
    if(server.hasArg("name")){
      String name = server.arg("name");
      if(name.length() > 20) name = name.substring(0, 20);
      set_servo_name((uint8_t)id, name);
      server.send(200, "application/json", "{\"ok\":true}");
    } else {
      String name = get_servo_name((uint8_t)id);
      server.send(200, "application/json", "{\"name\":\"" + name + "\"}");
    }
  });

  // Start server
  server.begin();
  Serial.println("Server Starts.");
  xTaskCreate(&stream_threading, "Stream", 6144, NULL, 4, NULL);
}


void init_web_server(){
  init_web_ctrl_server();
}


void get_mac(){
  WiFi.mode(WIFI_AP_STA);
  // Modem sleep (the default) adds tens to hundreds of ms to every web request; the board runs on servo power.
  WiFi.setSleep(false);
  mac_address = WiFi.macAddress();
  Serial.print("MAC:");
  Serial.println(WiFi.macAddress());
}


void get_ip(){
  ip_address = WiFi.localIP();
}


void start_ap(){
  WiFi.softAP(ap_ssid, ap_pwd);
  IPAddress my_ip = WiFi.softAPIP();
  ip_address = my_ip;
  Serial.print("AP IP address: ");
  Serial.println(my_ip);
  wifi_mode = 1;
}


void start_sta(){
  wifi_mode = 3;
  WiFi.setHostname("servo-buddy");
  Serial.print("Connecting to ");
  Serial.println(sta_ssid);
  WiFi.begin(sta_ssid, sta_pwd);

  // Wait up to 10 seconds for connection.
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    wifi_mode = 2;
    get_ip();
    MDNS.begin("servo-buddy");
    Serial.print("Connected to ");
    Serial.println(sta_ssid);
    Serial.print("IP address: ");
    Serial.println(ip_address);
  } else {
    Serial.println("STA connection failed, falling back to AP mode.");
    WiFi.disconnect();
    start_ap();
  }
}


void get_wifi_status(){
  if(WiFi.status() == WL_CONNECTED){
    wifi_mode = 2;
    get_ip();
    wifi_rssi = WiFi.RSSI();
  }
  else if(WiFi.status() == WL_CONNECTION_LOST && wifi_mode == 2){
    wifi_mode = 3;
    WiFi.reconnect();
  }
}


void init_wifi(){
  start_sta();
}


