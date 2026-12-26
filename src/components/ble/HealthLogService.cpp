#ifdef INFINITIME_SON_BUILD

#include "components/ble/HealthLogService.h"

#include <host/ble_att.h>
#include <host/ble_hs_mbuf.h>
#include <nrf_log.h>

#include "components/ble/NimbleController.h"
#include "components/healthlog/HealthLog.h"

using namespace Pinetime::Controllers;

namespace {
  // 0006yyxx-78fc-48fe-8e23-433b3a1942d0
  constexpr ble_uuid128_t CharUuid(uint8_t x, uint8_t y) {
    return ble_uuid128_t {.u = {.type = BLE_UUID_TYPE_128},
                          .value = {0xd0, 0x42, 0x19, 0x3a, 0x3b, 0x43, 0x23, 0x8e, 0xfe, 0x48, 0xfc, 0x78, x, y, 0x06, 0x00}};
  }

  // 00060000-78fc-48fe-8e23-433b3a1942d0
  constexpr ble_uuid128_t BaseUuid() {
    return CharUuid(0x00, 0x00);
  }

  constexpr ble_uuid128_t healthLogServiceUuid {BaseUuid()};
  constexpr ble_uuid128_t healthLogDataUuid {CharUuid(0x01, 0x00)};
  constexpr ble_uuid128_t healthLogControlUuid {CharUuid(0x02, 0x00)};

  int HealthLogServiceCallback(uint16_t /*conn_handle*/,
                               uint16_t attr_handle,
                               struct ble_gatt_access_ctxt* ctxt,
                               void* arg) {
    auto* service = static_cast<HealthLogService*>(arg);
    return service->OnRequested(attr_handle, ctxt);
  }
}

HealthLogService::HealthLogService(NimbleController& nimble, HealthLog& healthLog)
  : nimble {nimble},
    healthLog {healthLog},
    characteristicDefinition {{.uuid = &healthLogDataUuid.u,
                               .access_cb = HealthLogServiceCallback,
                               .arg = this,
                               .flags = BLE_GATT_CHR_F_NOTIFY,
                               .val_handle = &dataCharacteristicHandle},
                              {.uuid = &healthLogControlUuid.u,
                               .access_cb = HealthLogServiceCallback,
                               .arg = this,
                               .flags = BLE_GATT_CHR_F_WRITE,
                               .val_handle = &controlCharacteristicHandle},
                              {0}},
    serviceDefinition {
      {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &healthLogServiceUuid.u, .characteristics = characteristicDefinition},
      {0},
    } {
}

void HealthLogService::Init() {
  int res = 0;
  res = ble_gatts_count_cfg(serviceDefinition);
  ASSERT(res == 0);

  res = ble_gatts_add_svcs(serviceDefinition);
  ASSERT(res == 0);
}

int HealthLogService::OnRequested(uint16_t attributeHandle, ble_gatt_access_ctxt* context) {
  if (attributeHandle != controlCharacteristicHandle) {
    return BLE_ATT_ERR_UNLIKELY;
  }
  const uint16_t len = OS_MBUF_PKTLEN(context->om);
  if (len < 1) {
    return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
  }
  uint8_t opcode = 0;
  if (os_mbuf_copydata(context->om, 0, 1, &opcode) != 0) {
    return BLE_ATT_ERR_UNLIKELY;
  }
  if (opcode == 0x01) {
    if (len != 1) {
      return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    healthLog.OnPhoneRequest();
    return 0;
  }
  if (opcode == 0x02) {
    if (len != 5) {
      return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint8_t buffer[5] = {};
    if (os_mbuf_copydata(context->om, 0, 5, buffer) != 0) {
      return BLE_ATT_ERR_UNLIKELY;
    }
    const uint32_t token = static_cast<uint32_t>(buffer[1]) | (static_cast<uint32_t>(buffer[2]) << 8) |
                           (static_cast<uint32_t>(buffer[3]) << 16) | (static_cast<uint32_t>(buffer[4]) << 24);
    healthLog.OnPhoneAck(token);
    return 0;
  }
  return BLE_ATT_ERR_UNLIKELY;
}

void HealthLogService::SubscribeNotification(uint16_t attributeHandle) {
  if (attributeHandle == dataCharacteristicHandle) {
    notificationEnabled.store(true, std::memory_order_release);
  }
}

void HealthLogService::UnsubscribeNotification(uint16_t attributeHandle) {
  if (attributeHandle == dataCharacteristicHandle) {
    notificationEnabled.store(false, std::memory_order_release);
    healthLog.OnPhoneGone();
  }
}

uint16_t HealthLogService::MaxPayload() const {
  if (!notificationEnabled.load(std::memory_order_acquire)) {
    return 0;
  }
  const uint16_t connectionHandle = nimble.connHandle();
  if (connectionHandle == 0 || connectionHandle == BLE_HS_CONN_HANDLE_NONE) {
    return 0;
  }
  const uint16_t mtu = ble_att_mtu(connectionHandle);
  return mtu > 3 ? static_cast<uint16_t>(mtu - 3) : 0;
}

void HealthLogService::SendPage(const uint8_t* data, uint16_t len) {
  if (!notificationEnabled.load(std::memory_order_acquire)) {
    return;
  }
  const uint16_t connectionHandle = nimble.connHandle();
  if (connectionHandle == 0 || connectionHandle == BLE_HS_CONN_HANDLE_NONE) {
    return;
  }
  auto* om = ble_hs_mbuf_from_flat(data, len);
  if (om == nullptr) {
    return;
  }
  ble_gattc_notify_custom(connectionHandle, dataCharacteristicHandle, om);
}

#endif
