// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

#include "esphome/core/defines.h"
#include <cstdint>

namespace esphome::alarm_panel {

// True for an AUI key frame (bit 5 of the address byte clear) with four digits in a row, which may be a user code.
bool aui_keys_hold_code(const char *frame, int len);

#ifdef DEBUG_LOG
// Logs touchscreen (AUI) traffic in readable form, with user codes hidden.  It only listens; AUIManager does the
// talking.  The message formats are described in the .cpp.
class AuiTrafficLog {
 public:
  // An F2 packet: type 0 from the panel, 1 from a touchscreen.
  void log(const char *payload, int size, int type);

 private:
  // By touchscreen address: the last list category (EJ) asked for and the last query as text.  The panel's answers do
  // not say what they answer.
  uint8_t last_list_[8]{};
  char last_query_[8][48]{};
};
#endif

}  // namespace esphome::alarm_panel
