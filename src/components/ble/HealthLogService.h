#pragma once

#ifdef INFINITIME_SON_BUILD

#define min // workaround: nimble's min/max macros conflict with libstdc++
#define max
#include <host/ble_gap.h>
#undef max
#undef min

#include <atomic>
#include <cstdint>

namespace Pinetime {
  namespace Controllers {
    class HealthLog;
    class NimbleController;

    class HealthLogService {
    public:
      HealthLogService(NimbleController& nimble, HealthLog& healthLog);
      void Init();
      int OnRequested(uint16_t attributeHandle, ble_gatt_access_ctxt* context);
      void SubscribeNotification(uint16_t attributeHandle);
      void UnsubscribeNotification(uint16_t attributeHandle);
      uint16_t MaxPayload() const;
      void SendPage(const uint8_t* data, uint16_t len);

    private:
      NimbleController& nimble;
      HealthLog& healthLog;

      struct ble_gatt_chr_def characteristicDefinition[3];
      struct ble_gatt_svc_def serviceDefinition[2];

      uint16_t dataCharacteristicHandle;
      uint16_t controlCharacteristicHandle;
      std::atomic_bool notificationEnabled {false};
    };
  }
}

#endif
