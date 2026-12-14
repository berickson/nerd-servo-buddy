// PC test for src/host_protocol.h (no Arduino needed):
//   g++ -std=c++17 -I src test/host_protocol_test.cpp -o /tmp/host_protocol_test && /tmp/host_protocol_test
// With hex frames on stdin (one per line), prints "type len payload-hex" for each valid frame.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include "host_protocol.h"

using namespace host_protocol;

static int parse_all(Parser& parser, const uint8_t* data, size_t n) {
  int frames = 0;
  for (size_t i = 0; i < n; i++) frames += parser.push(data[i]);
  return frames;
}

int main(int argc, char** argv) {
  const uint8_t check[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  assert(crc16(check, sizeof(check)) == 0x29B1);  // CRC-16/CCITT-FALSE check value

  uint8_t payload[] = {7, command_flag_torque, 1, 3, 0x00, 0x08};
  uint8_t frame[max_frame];
  size_t size = encode(MessageType::command, payload, sizeof(payload), frame);
  assert(size == sizeof(payload) + frame_overhead);

  Parser parser;
  assert(parse_all(parser, frame, size) == 1);
  assert(parser.type() == MessageType::command && parser.len() == sizeof(payload));
  assert(memcmp(parser.payload(), payload, sizeof(payload)) == 0);

  const char* noise = "Clearing extra rx \xA5 before sending\r\n";  // debug text, including a stray magic byte
  assert(parse_all(parser, (const uint8_t*)noise, strlen(noise)) == 0);
  assert(parse_all(parser, frame, size) == 1);

  frame[5] ^= 0x01;  // corrupt payload
  uint32_t errors = parser.crc_errors();
  assert(parse_all(parser, frame, size) == 0 && parser.crc_errors() == errors + 1);

  uint8_t empty[frame_overhead];
  assert(parse_all(parser, empty, encode(MessageType::ping, nullptr, 0, empty)) == 1 && parser.len() == 0);

  if (argc > 1 && std::string(argv[1]) == "--stdin") {
    std::string line;
    Parser p;
    while (std::getline(std::cin, line)) {
      for (size_t i = 0; i + 1 < line.size(); i += 2) {
        if (p.push(uint8_t(std::stoi(line.substr(i, 2), nullptr, 16)))) {
          printf("%02x %u ", unsigned(p.type()), unsigned(p.len()));
          for (int j = 0; j < p.len(); j++) printf("%02x", p.payload()[j]);
          printf("\n");
        }
      }
    }
  }
  printf("host_protocol tests passed\n");
}
