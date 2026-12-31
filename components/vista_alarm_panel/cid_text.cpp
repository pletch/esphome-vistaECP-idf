// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "cid_text.h"
#include "LRR_strings.h"
#include <cstdio>

namespace esphome::alarm_panel {

void format_cid(char *msg, size_t n, uint8_t qual, int c, int data, uint8_t partition) {
  const char *qual_str;
  if (c < 400) {
    qual_str = (qual == 3) ? " is Cleared" : "";
  } else if (c == 570) {
    qual_str = (qual == 1) ? " is Active" : " is Cleared";
  } else if (c >= 500) {
    // Disables, bypasses, tests and log events: 1 = new event, 3 = restore.
    qual_str = (qual == 3) ? " is Cleared" : "";
  } else {
    qual_str = (qual == 1) ? " is Restored" : "";
  }

  const char *lrr_str = lrr_msg_lookup(c);

  // lrr_str[0] is 'Z' for zone events, otherwise user events.
  const char *uf = (lrr_str[0] == 'Z') ? "on" : "by user";

  if (partition) {
    snprintf(msg, n, "CID_%d%03d: %s %s %d%s, Partition %d", qual, c, &lrr_str[1], uf, data, qual_str, partition);
  } else {
    snprintf(msg, n, "CID_%d%03d: %s %s %d%s", qual, c, &lrr_str[1], uf, data, qual_str);
  }
}

}  // namespace esphome::alarm_panel
