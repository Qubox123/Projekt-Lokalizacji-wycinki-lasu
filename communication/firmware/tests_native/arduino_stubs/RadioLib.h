#pragma once
#include <cstddef>
#include <cstdint>
#define RADIOLIB_ERR_NONE 0
struct Module { Module(int,int,int,int) {} };
struct SX1262 {
  SX1262(Module*){}
  int16_t startReceive(){ return 0; }
  int16_t standby(){return 0;}
  int16_t startTransmit(const std::uint8_t*, std::size_t){return 0;}
  std::uint32_t getTimeOnAir(std::size_t){return 100000;}
  int16_t finishTransmit(){return 0;}
  std::size_t getPacketLength(){return 32;}
  int16_t readData(std::uint8_t*,std::size_t){return 0;}
  int16_t begin(double,double,int,int,int,int,int,double){return 0;}
  void setDio1Action(void(*)()){}
};
