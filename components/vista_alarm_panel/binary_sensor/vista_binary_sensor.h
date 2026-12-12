// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

#include "esphome/components/binary_sensor/binary_sensor.h"
#include "../loop_publisher.h"
#include "../vista_alarm.h"

namespace esphome::alarm_panel {

class VistaBinarySensor : public binary_sensor::BinarySensor,
                          public VistaEcpBinarySensor,
                          public DeferredEntity,
                          public Parented<VistaESPHome> {
 public:
  // Any task: record the state; it is published on the main loop.
  void process(bool triggered) override;

 protected:
  void deliver_() override;

  // States recorded since the last delivery, oldest first.  If more arrive
  // than fit, the oldest are dropped: the latest state always survives.
  static constexpr uint8_t MAX_PENDING = 8;
  bool pending_[MAX_PENDING]{};
  uint8_t pending_head_{0};
  uint8_t pending_count_{0};
};

}  // namespace esphome::alarm_panel
