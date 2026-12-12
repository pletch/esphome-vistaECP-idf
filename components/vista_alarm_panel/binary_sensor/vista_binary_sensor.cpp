// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "vista_binary_sensor.h"

#include <mutex>

namespace esphome::alarm_panel {
// One lock for every Vista binary sensor's pending list: it is held only to
// copy a few bytes, so contention between the bus tasks and the loop is nil.
static std::mutex pending_mutex;

void VistaBinarySensor::process(bool triggered) {
  {
    std::lock_guard<std::mutex> lock(pending_mutex);
    if (pending_count_ == MAX_PENDING) {
      pending_head_ = static_cast<uint8_t>((pending_head_ + 1) % MAX_PENDING);
      pending_count_--;
    }
    pending_[(pending_head_ + pending_count_) % MAX_PENDING] = triggered;
    pending_count_++;
  }
  this->mark_pending_();
}

void VistaBinarySensor::deliver_() {
  bool states[MAX_PENDING];
  uint8_t count;
  {
    std::lock_guard<std::mutex> lock(pending_mutex);
    count = pending_count_;
    for (uint8_t i = 0; i < count; i++)
      states[i] = pending_[(pending_head_ + i) % MAX_PENDING];
    pending_head_ = 0;
    pending_count_ = 0;
  }
  for (uint8_t i = 0; i < count; i++)
    this->publish_state(states[i]);
}
}  // namespace esphome::alarm_panel
