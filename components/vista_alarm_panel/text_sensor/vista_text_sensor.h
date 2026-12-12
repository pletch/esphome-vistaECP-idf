// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

#include <string>
#include <vector>

#include "esphome/components/text_sensor/text_sensor.h"
#include "../loop_publisher.h"
#include "../vista_alarm.h"

namespace esphome::alarm_panel {

class VistaTextSensor : public text_sensor::TextSensor,
                        public VistaEcpTextSensor,
                        public DeferredEntity,
                        public Parented<VistaESPHome> {
 public:
  // Any task: record the text; it is published on the main loop.
  void process(const std::string &text) override;
  void process_if_changed(const std::string &text) override;

 protected:
  void deliver_() override;

  // Texts recorded since the last delivery, oldest first.  If more arrive
  // than MAX_PENDING, the oldest are dropped: the latest always survives.
  static constexpr size_t MAX_PENDING = 8;
  // A vector, not a deque: an empty std::deque still allocates ~512 bytes.
  std::vector<std::string> pending_;
  // The value most recently recorded by process(), for process_if_changed().
  std::string last_recorded_;
  bool has_recorded_{false};
};

}  // namespace esphome::alarm_panel
