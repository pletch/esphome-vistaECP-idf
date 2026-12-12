// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf.
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

#include <atomic>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

namespace esphome::alarm_panel {

// Hands entity state from the bus tasks to the ESPHome main loop.
//
// Panel and RF state is decoded on FreeRTOS tasks (pRQtask, rf_direct), but
// publish_state() must run on the main loop: it writes into the API
// connection and web server without locking, and it runs the user's filters
// and automations, which expect the loop task's stack and context.  It must
// also not run while ZoneManager holds zone_mutex_, or an automation that calls
// back into the component (set_zone_fault) would deadlock.
//
// So process() on a Vista sensor only records the value and queues the entity;
// VistaESPHome::loop() calls LoopPublisher::drain() to publish.  Every value
// is kept, in order, per entity (up to K_DEFERRED_MAX_PENDING), so a quick
// open/close still reaches Home Assistant as two transitions.  Producers wake
// the loop, so the added latency is one loop wake-up, not a loop interval.
class DeferredEntity {
 public:
  DeferredEntity();
  virtual ~DeferredEntity() = default;

 protected:
  // Any task: queue this entity for the next drain (at most once at a time).
  void mark_pending_();
  // Main loop: publish every value recorded since the last call.
  virtual void deliver_() = 0;

 private:
  friend class LoopPublisher;
  DeferredEntity *next_registered_{nullptr};
  std::atomic<bool> queued_{false};
};

class LoopPublisher {
 public:
  // Main loop, from setup(), after every entity exists.  Sizes the queue so
  // that it cannot fill: each entity is in it at most once.
  static void start();
  // Main loop: publish everything pending.
  static void drain();

 private:
  friend class DeferredEntity;
  static void enqueue_(DeferredEntity *entity);

  static DeferredEntity *registered_;
  static size_t registered_count_;
  static QueueHandle_t queue_;
  // Set when an entity could not be queued (before start(), or should the
  // queue somehow fill); drain() then sweeps every registered entity.
  static std::atomic<bool> overflow_;
};

}  // namespace esphome::alarm_panel
