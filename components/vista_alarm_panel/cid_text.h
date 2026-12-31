// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome::alarm_panel {

// Contact ID event as text: "CID_3383: Sensor tamper on 13 is Cleared, Partition 1".  Used for LRR reports and for
// the AUI event log.  Partition 0 is left out.
void format_cid(char *msg, size_t n, uint8_t qual, int c, int data, uint8_t partition);

}  // namespace esphome::alarm_panel
