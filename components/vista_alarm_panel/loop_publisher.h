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

// Hands sensor values from the bus tasks to the ESPHome main loop.
//
// publish_state() must run on the main loop: it writes to the API connection without locking and runs the user's
// automations.  Nor may it run under zone_mutex_, or an automation that calls set_zone_fault would deadlock.
//
// So process() only records the value and queues the entity, and VistaESPHome::loop() calls drain() to publish.
// Every value is kept in order, up to K_DEFERRED_MAX_PENDING, so that a quick open and close both reach Home
// Assistant.  Producers wake the loop.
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
