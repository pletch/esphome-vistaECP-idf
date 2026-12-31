// Copyright (C) 2020 Alain Turbide
// Copyright (C) 2025-2026 Tim Pletcher
//
// This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
// (https://github.com/Dilbert66/esphome-vistaECP).
//
// Licensed under the GNU Lesser General Public License v2.1.
// See COPYING.LESSER in the project root for details.

#include "esphome/core/defines.h"
#include "aui_traffic_log.h"
#include "cid_text.h"
#include "esp_log.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace esphome::alarm_panel {

bool aui_keys_hold_code(const char *frame, int len) {
  if (len < 2 || (frame[0] & 0x20) != 0)
    return false;
  const int end = std::min(len, static_cast<int>(static_cast<uint8_t>(frame[1])) + 1);  // checksum
  int run = 0;
  for (int i = 2; i < end; i++) {
    run = static_cast<uint8_t>(frame[i]) <= 9 ? run + 1 : 0;
    if (run >= 4)
      return true;
  }
  return false;
}

#ifdef DEBUG_LOG
// The tag of the raw packet lines these go with.
static constexpr const char *TAG = "vista-pkt";

// --- Touchscreen traffic in readable form (debug_logging only) ---
// Listens only.  Worked out from captures on a VISTA-20P rev 10 with two touchscreens; unknown codes print in hex.
//
// Touchscreen to panel, in reply to its F6 poll:
//   byte 0  sequence (top two bits), 20 for a query, address
//   byte 1  length of the rest
//   Query:  00, sequence2, command, 1 byte, then text, with F5 for "=" and FB for ";".
//     "EI=0;EJ=14;EC=1;Cl" reads event-log entry 1 (the newest); "...;Ca" counts entries.
//     EI is the partition (0 = all).  EJ is the category: 14 all, 1 alarms, 3 troubles, 5 bypasses, 7 arming, 15
//     system.
//     "b EI=1;EJ=n;EC=1;Cl" asks for a zone list: 2 faulted, 3 troubles, 4 in alarm, 5 bypassed.
//     A command carries the user code after 88 EC, the code check ("k" 0A) after 80 EC; both are hidden.
//   Keys:   key codes, as our keypad sends them.
//
// Panel to touchscreen (F2):
//   FE FE EC a b 01 d                answer to the 10 s status poll: a = arming, b = ready, d = condition on show
//   c 02 EC=1;El= EC a b 01 d        the same, broadcast on each change
//   FE FE FE FE EC "P1 ..."          an event-log entry
//   FE FE FE FE [EC 10 00 17]        a zone list, here 10 and 17; empty without EC
//   FE FE FE EC 10 00 1 00 3 00 NAME a zone record: zone, type, input kind (1 hardwired, 3 wireless, 5 keyfob, 9
//   keypad panic, 0 device), name
//   FE EC "000" 00 "1" / "???"       code accepted / refused

namespace {

// Routine polls and answers (about 12 lines a minute with two touchscreens) have their own tag, so that "logs:
// vista-aui-poll: INFO" can silence them.
constexpr const char *TAG_POLL = "vista-aui-poll";

uint8_t target_address(uint8_t bits) {
  switch (bits) {
    case 0x40:
      return 6;
    case 0x20:
      return 5;
    case 0x04:
      return 2;
    case 0x02:
      return 1;
    default:
      return 0;
  }
}

const char *arming_name(uint8_t v) {
  switch (v) {
    case 0x01:
      return "disarmed";
    case 0x02:
      return "armed away";
    default:
      return nullptr;
  }
}

const char *condition_name(uint8_t v) {
  switch (v) {
    case 0x01:
      return "normal";
    case 0x02:
      return "exit delay";
    case 0x03:
      return "entry delay";
    case 0x04:
      return "burglary alarm";
    case 0x05:
      return "check/trouble";
    case 0x06:
      return "zone faulted";
    case 0x07:
      return "fire";
    case 0x0B:
      return "low battery";
    default:
      return nullptr;
  }
}

// Console-mode keys: 0C is the fire key, 0D the panic key.
char key_char(uint8_t k) {
  if (k <= 9)
    return static_cast<char>('0' + k);
  switch (k) {
    case 0x0A:
      return '*';
    case 0x0B:
      return '#';
    case 0x0C:
      return 'F';
    case 0x0D:
      return 'M';
    case 0x0E:
      return 'P';
    case 0x0F:
      return 'G';
    default:
      return (k >= 0x1C && k <= 0x1F) ? static_cast<char>('A' + (k - 0x1C)) : '?';
  }
}

}  // namespace

void AuiTrafficLog::log(const char *payload, int size, int type) {
  const auto *p = reinterpret_cast<const uint8_t *>(payload);

  if (type != 0) {
    // Touchscreen -> panel.  Size counts the address, length and checksum.
    if (size < 4 || p[1] + 2 != size)
      return;
    const uint8_t addr = p[0] & 0x1F;
    const int end = size - 1;  // checksum

    if ((p[0] & 0x20) == 0) {
      char keys[2 * 16 + 1];
      size_t k = 0;
      const bool code = aui_keys_hold_code(payload, size);
      for (int i = 2; i < end && k + 2 < sizeof(keys); i++) {
        keys[k++] = code && p[i] <= 9 ? '*' : key_char(p[i]);
        keys[k++] = ' ';
      }
      keys[k > 0 ? k - 1 : 0] = '\0';
      ESP_LOGD(TAG, "AUI %d keys: %s", addr, keys);
      return;
    }

    if (size < 7)
      return;
    char text[48];
    size_t t = 0;
    bool code = false;  // inside the user code that follows 88 EC
    for (int i = 6; i < end && t + 5 < sizeof(text); i++) {
      if (p[i] == 0x80 && i + 1 < end && p[i + 1] == 0xEC) {
        // The code check: the second copy of the code is not digits, so
        // nothing after the marker is shown.
        const int n = snprintf(text + t, sizeof(text) - t, "<80><EC>(code check, masked)");
        t = std::min(t + static_cast<size_t>(n > 0 ? n : 0), sizeof(text) - 1);
        break;
      }
      if (p[i] == 0xEC && i > 6 && p[i - 1] == 0x88)
        code = true;
      else if (code && !(p[i] >= '0' && p[i] <= '9'))
        code = false;
      if (code && p[i] >= '0' && p[i] <= '9')
        text[t++] = '*';
      else if (p[i] == 0xF5)
        text[t++] = '=';
      else if (p[i] == 0xFB)
        text[t++] = ';';
      else if (p[i] >= 0x20 && p[i] < 0x7F)
        text[t++] = static_cast<char>(p[i]);
      else
        t += static_cast<size_t>(snprintf(text + t, sizeof(text) - t, "<%02X>", p[i]));
    }
    text[t] = '\0';
    // Remember which list was asked for: the answer does not say.
    const char *ej = strstr(text, "EJ=");
    if (ej != nullptr)
      last_list_[addr & 0x07] = static_cast<uint8_t>(atoi(ej + 3));
    const uint8_t cmd = p[4];
    // Remember the query too: a bare number in the answer means different
    // things depending on what was asked.
    snprintf(last_query_[addr & 0x07], sizeof(last_query_[0]), (cmd >= 0x20 && cmd < 0x7F) ? "%c %s" : "<%02X> %s", cmd,
             text);
    const bool routine = strcmp(text, "CC") == 0 || strcmp(text, "EC=1;Cl") == 0 || strcmp(text, "EC=3;Cl") == 0;
    const char *tag = routine ? TAG_POLL : TAG;
    if (cmd >= 0x20 && cmd < 0x7F)
      ESP_LOGD(tag, "AUI %d query: %c %s", addr, cmd, text);
    else
      ESP_LOGD(tag, "AUI %d query: <%02X> %s", addr, cmd, text);
    return;
  }

  // Panel -> touchscreen.  The shortest answer is a single FE and one
  // digit (11 bytes, e.g. the partition count).
  if (size < 11 || p[0] != 0xF2)
    return;
  const uint8_t target = target_address(p[2]);

  // The answer to a code check.
  if (p[8] == 0xFE && p[9] == 0xEC && strncmp(last_query_[target & 0x07], "k <80><EC>", 10) == 0) {
    if (p[10] == '?') {
      ESP_LOGD(TAG, "AUI %d code check: refused", target);
    } else {
      char fields[24];
      size_t f = 0;
      for (int i = 10; i < size - 1 && f + 2 < sizeof(fields); i++)
        fields[f++] = (p[i] >= 0x20 && p[i] < 0x7F) ? static_cast<char>(p[i]) : ' ';
      while (f > 0 && fields[f - 1] == ' ')
        f--;
      fields[f] = '\0';
      ESP_LOGD(TAG, "AUI %d code check: accepted (%s)", target, fields);
    }
    return;
  }

  // A bare number: a count or the configuration counter.  Only the query says which.
  {
    int i = 8;
    while (i < size - 1 && p[i] == 0xFE)
      i++;
    int j = i;
    while (j < size - 1 && p[j] >= '0' && p[j] <= '9')
      j++;
    if (i > 8 && j > i && j == size - 1 && j - i < 8) {
      char num[8];
      memcpy(num, &p[i], j - i);
      num[j - i] = '\0';
      const char *q = last_query_[target & 0x07];
      if (strcmp(q, "k EC=3;Cl") == 0) {
        ESP_LOGD(TAG_POLL, "AUI %d config counter: %s", target, num);
      } else {
        const size_t ql = strlen(q);
        const bool count = ql >= 2 && strcmp(q + ql - 2, "Ca") == 0;
        ESP_LOGD(TAG, "AUI %d %s (%s): %s", target, count ? "count" : "value", q[0] != '\0' ? q : "?", num);
      }
      return;
    }
  }

  if (size < 13)
    return;

  // Zone list: FE FE FE FE, then EC and the zones (00-separated), or
  // nothing when the list is empty.
  if (p[8] == 0xFE && p[9] == 0xFE && p[10] == 0xFE && p[11] == 0xFE &&
      (size == 13 || (p[12] == 0xEC && p[13] >= '0' && p[13] <= '9'))) {
    char zones[48];
    size_t z = 0;
    for (int i = 13; i < size - 1 && z + 2 < sizeof(zones); i++)
      zones[z++] = p[i] == 0x00 ? ' ' : static_cast<char>(p[i]);
    zones[z] = '\0';
    const uint8_t list = last_list_[target & 0x07];
    const char *name = nullptr;
    switch (list) {
      case 2:
        name = "faulted";
        break;
      case 3:
        name = "trouble";
        break;
      case 4:
        name = "in-alarm";
        break;
      case 5:
        name = "bypassed";
        break;
      default:
        break;
    }
    if (name != nullptr)
      ESP_LOGD(TAG, "AUI %d %s zones: %s", target, name, z > 0 ? zones : "none");
    else
      ESP_LOGD(TAG, "AUI %d zone list EJ=%d: %s", target, list, z > 0 ? zones : "none");
    return;
  }

  // Zone record: FE FE FE EC, then zone, type, input kind and name,
  // 00-separated (the name is absent for keyfob buttons and panics).
  if (p[8] == 0xFE && p[9] == 0xFE && p[10] == 0xFE && p[11] == 0xEC && p[12] >= '0' && p[12] <= '9') {
    const char *field[4] = {"", "", "", ""};
    char rec[48];
    int nf = 0;
    int r = 0;
    field[nf++] = rec;
    for (int i = 12; i < size - 1 && r + 1 < static_cast<int>(sizeof(rec)); i++) {
      if (p[i] == 0x00) {
        rec[r++] = '\0';
        if (nf < 4)
          field[nf++] = &rec[r];
      } else {
        rec[r++] = static_cast<char>(p[i]);
      }
    }
    rec[r] = '\0';
    ESP_LOGD(TAG, "AUI %d zone record: zone %s, type %s, input %s, \"%s\"", target, field[0], field[1], field[2],
             field[3]);
    return;
  }

  if (size < 15)
    return;

  // The fixed 01 and small codes tell a status answer from configuration
  // replies of the same length read after program mode ("30 00 34 39").
  const bool poll_answer =
      p[8] == 0xFE && p[9] == 0xFE && p[10] == 0xEC && p[1] == 0x0E && p[13] == 0x01 && p[11] < 0x20 && p[14] < 0x20;
  const bool broadcast = p[8] == 0x63 && p[1] == 0x16 && size >= 24 && p[18] == 0xEC && p[21] == 0x01;
  if (poll_answer || broadcast) {
    const uint8_t now[3] = {poll_answer ? p[11] : p[19], poll_answer ? p[12] : p[20], poll_answer ? p[14] : p[22]};

    char arming[16];
    char ready[16];
    char cond[24];
    const char *a = arming_name(now[0]);
    const char *c = condition_name(now[2]);
    if (a != nullptr)
      snprintf(arming, sizeof(arming), "%s", a);
    else
      snprintf(arming, sizeof(arming), "arming %02X", now[0]);
    if (now[1] == 0x01 || now[1] == 0x02)
      snprintf(ready, sizeof(ready), "%s", now[1] == 0x01 ? "ready" : "not ready");
    else
      snprintf(ready, sizeof(ready), "ready %02X", now[1]);
    if (c != nullptr)
      snprintf(cond, sizeof(cond), "%s", c);
    else
      snprintf(cond, sizeof(cond), "condition %02X", now[2]);
    if (broadcast)
      ESP_LOGD(TAG_POLL, "AUI broadcast status: %s, %s, %s", arming, ready, cond);
    else
      ESP_LOGD(TAG_POLL, "AUI %d status: %s, %s, %s", target, arming, ready, cond);
    return;
  }

  if (p[8] == 0xFE && p[9] == 0xFE && p[10] == 0xFE && p[11] == 0xFE && p[12] == 0xEC && p[13] == 'P') {
    char entry[32];
    const int n = size - 14;  // text runs from byte 13 up to the checksum
    if (n <= 0 || n >= static_cast<int>(sizeof(entry)))
      return;
    memcpy(entry, &p[13], n);
    entry[n] = '\0';

    unsigned part = 0;
    int code = 0;
    int who = 0;
    char date[8];
    char time_s[10];
    char qual = 0;
    char kind = 0;
    if (sscanf(entry, "P%u %7s %9s %c%3d %c%3d", &part, date, time_s, &qual, &code, &kind, &who) == 7 &&
        (qual == 'E' || qual == 'R')) {
      char cid[100];
      format_cid(cid, sizeof(cid), qual == 'E' ? 1 : 3, code, who, static_cast<uint8_t>(part));
      ESP_LOGD(TAG, "AUI %d event log: %s %s %s", target, date, time_s, cid);
    } else {
      ESP_LOGD(TAG, "AUI %d event log: %s", target, entry);
    }
  }
}
#endif

}  // namespace esphome::alarm_panel
