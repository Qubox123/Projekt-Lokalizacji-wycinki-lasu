#pragma once
#include <cstdint>
inline std::uint32_t esp_random(){return 0x12345678;}
inline std::uint32_t esp_get_free_heap_size(){return 100000;}
