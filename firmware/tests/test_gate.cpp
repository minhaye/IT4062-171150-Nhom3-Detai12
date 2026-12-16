#include "control_gate.h"
#include <cassert>
#include <cstdio>
#include <array>
using namespace car;
std::array<uint8_t,7> packet(uint8_t op,uint16_t seq,int l=0,int r=0) {
  auto a=uint16_t(l), b=uint16_t(r);
  return {op,uint8_t(seq),uint8_t(seq>>8),uint8_t(a),uint8_t(a>>8),uint8_t(b),uint8_t(b>>8)};
}
uint8_t send(Gate& g,uint8_t op,uint16_t seq,uint32_t now,int l=0,int r=0) {
  auto p=packet(op,seq,l,r); return g.command(p.data(),p.size(),now,now);
}
int main(){
  Gate g;
  g.reset(0); assert(!g.armed && !g.left && !g.right);
  assert(send(g,DRIVE,1,1,100,100)==NOT_READY && g.fault);
  g.reset(0); assert(send(g,STOP,1,1)==OK); assert(send(g,ARM,2,2)==OK && g.armed);
  assert(send(g,DRIVE,3,3,-255,255)==OK && g.left==-255 && g.right==255);
  assert(send(g,PING,4,250)==OK); assert(!g.tick(302));
  assert(g.tick(303) && !g.armed && g.fault && !g.left && !g.right);
  assert(send(g,DRIVE,5,304,255,255)==NOT_READY);
  assert(send(g,STOP,6,305)==OK && !g.armed);
  assert(send(g,ARM,7,306)==NOT_READY); // timeout is latched until reconnect
  g.reset(1000); assert(send(g,ARM,1,1001)==OK);
  assert(send(g,DRIVE,2,1002,178,178)==OK);
  assert(send(g,DRIVE,3,1200,178,178)==OK);
  assert(!g.tick(1302)); assert(send(g,DRIVE,4,1303,0,0)==OK && g.armed && !g.left);
  assert(send(g,PING,5,1800)==OK && g.armed); assert(g.tick(2400));
  g.reset(0); assert(send(g,ARM,1,1)==OK);
  assert(send(g,DRIVE,2,2,256,256)==BAD_FRAME && !g.armed);
  g.reset(0); assert(send(g,ARM,1,1)==OK); assert(send(g,DRIVE,2,2,10,10)==OK);
  assert(send(g,STOP,99,3)==BAD_SEQ && !g.left && !g.armed);
  g.reset(0); auto p=packet(ARM,1); assert(g.command(p.data(),p.size(),101,1)==EXPIRED && !g.armed);
  g.reset(0); assert(g.command(p.data(),2,1,1)==BAD_FRAME && !g.armed);
  g.reset(0); g.expected=65535; assert(send(g,PING,65535,1)==OK); assert(send(g,PING,0,2)==OK);
  g.reset(UINT32_MAX-100); assert(send(g,ARM,1,UINT32_MAX-99)==OK);
  assert(send(g,DRIVE,2,UINT32_MAX-50,50,50)==OK); assert(!g.tick(248)); assert(g.tick(249));
  puts("PASS: startup, pre-arm rejection, signed limits, STOP, neutral, lease, heartbeat watchdog, sequence, malformed/stale data, reconnect, sequence/time wrap");
}
