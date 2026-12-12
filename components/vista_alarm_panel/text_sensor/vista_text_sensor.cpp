// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "vista_text_sensor.h"

#include <mutex>

namespace esphome::alarm_panel {

// One lock for every Vista text sensor's pending list; see the binary sensor.
static std::mutex pending_mutex;

void VistaTextSensor::process(const std::string &text) {
  {
    std::lock_guard<std::mutex> lock(pending_mutex);
    if (pending_.size() >= MAX_PENDING)
      pending_.erase(pending_.begin());
    pending_.push_back(text);
    last_recorded_ = text;
    has_recorded_ = true;
  }
  this->mark_pending_();
}

void VistaTextSensor::process_if_changed(const std::string &text) {
  {
    std::lock_guard<std::mutex> lock(pending_mutex);
    if (has_recorded_ && text == last_recorded_)
      return;
  }
  this->process(text);
}

void VistaTextSensor::deliver_() {
  std::vector<std::string> texts;
  {
    std::lock_guard<std::mutex> lock(pending_mutex);
    texts.swap(pending_);
  }
  for (const auto &text : texts)
    this->publish_state(text);
}

}  // namespace esphome::alarm_panel
