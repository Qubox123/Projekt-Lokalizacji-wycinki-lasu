#include <cstddef>
#pragma once
#include <cstdint>
#define IRAM_ATTR
constexpr int HIGH=1, LOW=0, OUTPUT=1;
inline void pinMode(int,int) {}
inline void digitalWrite(int,int) {}
inline void noInterrupts() {}
inline void interrupts() {}
inline void delay(int) {}
struct SerialMock {
 template<typename... T> void printf(const char*,T...){}
 void print(const char*){}
 void println(const char*){}
 void begin(int){}
 std::size_t setTxBufferSize(std::size_t n){ return n; }
 void setTxTimeoutMs(unsigned){}
};
static SerialMock Serial;
