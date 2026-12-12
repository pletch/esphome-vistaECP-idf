// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf.
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "loop_publisher.h"

#include "esphome/core/application.h"
#include "esphome/core/log.h"

namespace esphome::alarm_panel {

static const char *const TAG = "vista_publish";

DeferredEntity *LoopPublisher::registered_ = nullptr;
size_t LoopPublisher::registered_count_ = 0;
QueueHandle_t LoopPublisher::queue_ = nullptr;
std::atomic<bool> LoopPublisher::overflow_{false};

// Entities are constructed by the generated setup code on the main task,
// before any bus task starts, so the registry needs no lock.
DeferredEntity::DeferredEntity() {
  next_registered_ = LoopPublisher::registered_;
  LoopPublisher::registered_ = this;
  LoopPublisher::registered_count_++;
}

void DeferredEntity::mark_pending_() {
  if (!queued_.exchange(true))
    LoopPublisher::enqueue_(this);
  App.wake_loop_threadsafe();
}

void LoopPublisher::enqueue_(DeferredEntity *entity) {
  if (queue_ == nullptr || xQueueSend(queue_, &entity, 0) != pdPASS)
    overflow_.store(true);
}

void LoopPublisher::start() {
  if (queue_ != nullptr)
    return;
  queue_ = xQueueCreate(registered_count_ + 1, sizeof(DeferredEntity *));
  if (queue_ == nullptr)
    ESP_LOGE(TAG, "Could not create the publish queue; publishing by sweep instead.");
}

void LoopPublisher::drain() {
  DeferredEntity *entity = nullptr;
  if (queue_ != nullptr) {
    while (xQueueReceive(queue_, &entity, 0) == pdPASS) {
      // Clear before delivering: a value recorded after deliver_() has taken
      // the pending list re-queues the entity rather than being stranded.
      entity->queued_.store(false);
      entity->deliver_();
    }
  }
  if (overflow_.exchange(false)) {
    for (entity = registered_; entity != nullptr; entity = entity->next_registered_) {
      if (entity->queued_.exchange(false))
        entity->deliver_();
    }
  }
}

}  // namespace esphome::alarm_panel
