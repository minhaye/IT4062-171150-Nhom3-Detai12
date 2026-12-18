#ifndef IT4062_BENCH
#define IT4062_BENCH 1
#endif
#pragma once
#include <stdint.h>
#include <stddef.h>

// Pure command/safety state, shared with native unit tests. No Arduino dependencies.
namespace car {
constexpr uint8_t ARM=1, DRIVE=2, STOP=3, PING=4;
constexpr uint8_t OK=0, BAD_FRAME=1, BAD_SEQ=2, NOT_READY=3, EXPIRED=4;
constexpr uint32_t LEASE_MS=300, WATCHDOG_MS=600, MAX_MAIL_AGE_MS=100;
constexpr size_t CMD_SIZE=7, ACK_SIZE=5;
inline uint16_t u16(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
inline int signed16(const uint8_t* p) { int v=u16(p); return v>=32768 ? v-65536 : v; }
struct Gate {
  bool armed=false, fault=false;
  int left=0, right=0;
  uint16_t expected=1;
  uint32_t last=0, motion=0;
  void stop() { armed=false; left=right=0; }
  void fail() { stop(); fault=true; }
  void reset(uint32_t now) { stop(); fault=false; expected=1; last=motion=now; }
  bool tick(uint32_t now) {
    if (armed && ((now-last>=WATCHDOG_MS) || ((left||right) && now-motion>=LEASE_MS))) {
      fail(); return true;
    }
    return false;
  }
  uint8_t command(const uint8_t* p, size_t n, uint32_t now, uint32_t received) {
    tick(now);
    // Even a malformed STOP cuts drive; it cannot authorize motion.
    if (n && p[0]==STOP) stop();
    if (n!=CMD_SIZE) { fail(); return BAD_FRAME; }
    uint8_t op=p[0]; uint16_t seq=u16(p+1);
    int l=signed16(p+3), r=signed16(p+5);
    if (seq!=expected) { fail(); return BAD_SEQ; }
    if (op<ARM || op>PING || l < -255 || l>255 || r < -255 || r>255 ||
        (op!=DRIVE && (l||r))) { fail(); return BAD_FRAME; }
    ++expected;
    if (op==STOP) { last=now; return OK; }
    if (now-received>=MAX_MAIL_AGE_MS) { fail(); return EXPIRED; }
    if (fault) return NOT_READY;
    if (op==ARM) {
      if (armed) { fail(); return NOT_READY; }
      armed=true; left=right=0;
    } else if (op==DRIVE) {
      if (!armed) { fail(); return NOT_READY; }
      left=l; right=r; motion=now;
    }
    last=now;
    return OK;
  }
};
}
