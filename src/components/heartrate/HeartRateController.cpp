#include "components/heartrate/HeartRateController.h"
#include <heartratetask/HeartRateTask.h>
#include <systemtask/SystemTask.h>
#ifdef INFINITIME_SON_BUILD
#include "components/healthlog/HealthLog.h"
#endif

using namespace Pinetime::Controllers;

void HeartRateController::Update(HeartRateController::States newState, uint8_t heartRate) {
  this->state = newState;
  if (this->heartRate != heartRate) {
    this->heartRate = heartRate;
    service->OnNewHeartRateValue(heartRate);
  }
}

void HeartRateController::Enable() {
  if (task != nullptr) {
    state = States::NotEnoughData;
    task->PushMessage(Pinetime::Applications::HeartRateTask::Messages::Enable);
  }
}

void HeartRateController::Disable() {
  if (task != nullptr) {
    state = States::Stopped;
    task->PushMessage(Pinetime::Applications::HeartRateTask::Messages::Disable);
  }
}

void HeartRateController::SetHeartRateTask(Pinetime::Applications::HeartRateTask* task) {
  this->task = task;
}

void HeartRateController::SetService(Pinetime::Controllers::HeartRateService* service) {
  this->service = service;
}

#ifdef INFINITIME_SON_BUILD
void HeartRateController::SetHealthLog(Controllers::HealthLog* log) {
  healthLog = log;
}

void HeartRateController::OnForegroundReading(uint8_t bpm) {
  foregroundReadings++;
  if (healthLog != nullptr) {
    healthLog->OnForegroundReading(bpm);
  }
}

void HeartRateController::OnBackgroundMeasurementFinished(uint8_t bpm) {
  if (healthLog != nullptr) {
    healthLog->OnBackgroundMeasurementFinished(bpm);
  }
}
#endif
