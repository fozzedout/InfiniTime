#pragma once

#include <cstdint>

namespace Pinetime {
  namespace Controllers {
    class Settings {
    public:
      static constexpr bool healthLogEnabled = true;
      static constexpr uint16_t healthLogIntervalSeconds = 600;
      static constexpr uint16_t healthLogMinRecords = 4032;
    };
  }
}
