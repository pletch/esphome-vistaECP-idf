# Copyright (C) 2020 Alain Turbide
# Copyright (C) 2025-2026 Tim Pletcher
#
# This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
# (https://github.com/Dilbert66/esphome-vistaECP).
#
# Licensed under the GNU Lesser General Public License v2.1.
# See COPYING.LESSER in the project root for details.

import logging
from pathlib import Path
import re

import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
import esphome.final_validate as fv

from .. import AlarmComponent, alarm_panel_ns

_LOGGER = logging.getLogger(__name__)

DEPENDENCIES = ["vista_alarm_panel"]
VistaBinarySensor = alarm_panel_ns.class_(
    "VistaBinarySensor", binary_sensor.BinarySensor
)

CONF_ALARM_ID = "alarm_id"

STATUS_SENSORS = [
    "READY",
    "TROUBLE",
    "BYPASS",
    "ARMED",
    "ARMED_AWAY",
    "ARMED_STAY",
    "ARMED_INSTANT",
    "ARMED_NIGHT",
    "AC_POWER",
    "CHIME",
    "ALARM",
    "BATTERY",
    "FIRE",
]

PANEL_SENSORS = ["AC_POWER", "BATTERY"]

CONF_ZONE = "zone"
CONF_PARTITION = "partition"
CONF_RFSERIAL = "rf_serial"
CONF_RFLOOP = "rf_loop"
CONF_STATUS_SENSOR = "status_indicator"
CONF_EMULATED_ZONE = "emulated"

RF_SERIAL_MIN = 1
RF_SERIAL_MAX = 1048575
_RF_SERIAL_RE = re.compile(r"[0-9]{1,7}$")


def _source_text(value):
    """Return the literal YAML text that produced value, if it can be recovered."""
    rng = getattr(value, "esp_range", None)
    if rng is None or rng.start_mark.line != rng.end_mark.line:
        return None
    try:
        line = (
            Path(rng.start_mark.document)
            .read_text(encoding="utf-8")
            .splitlines()[rng.start_mark.line]
        )
    except (OSError, IndexError, TypeError):
        return None
    return line[rng.start_mark.column : rng.end_mark.column].strip()


def rf_serial(value):
    """Validate a 20-bit RF serial number as printed on the sensor label.

    Honeywell labels the serial with a leading zero (e.g. 0231357). ESPHome loads
    YAML 1.1, where a leading zero means octal, so 0231357 would otherwise be read
    as 78575. Recover the digits as they were typed and parse them as decimal.
    """
    if isinstance(value, bool):
        raise cv.Invalid(f"Expected an RF serial number, got {value}")
    if isinstance(value, int):
        text = _source_text(value)
        if text is None or not _RF_SERIAL_RE.match(text):
            text = str(value)
    elif isinstance(value, str):
        text = value.strip()
    else:
        raise cv.Invalid(f"Expected an RF serial number, got {value}")
    if not _RF_SERIAL_RE.match(text):
        raise cv.Invalid(
            f"'{text}' is not a valid RF serial number. Expected 1 to 7 digits, "
            "optionally with the leading zero shown on the sensor label."
        )
    serial = int(text, 10)
    if not RF_SERIAL_MIN <= serial <= RF_SERIAL_MAX:
        raise cv.Invalid(
            f"RF serial {serial} is out of range ({RF_SERIAL_MIN}-{RF_SERIAL_MAX})"
        )
    return serial


def _validate(value):
    if CONF_ZONE in value and (
        (CONF_RFSERIAL in value and CONF_RFLOOP not in value)
        or (CONF_RFLOOP in value and CONF_RFSERIAL not in value)
    ):
        raise cv.Invalid("rf_serial: and rf_loop: must both be specified for RF Zone")
    if CONF_ZONE in value and CONF_STATUS_SENSOR in value:
        raise cv.Invalid(
            "Valid sensor config must include only one of either zone: or status_indicator:. Both are specified."
        )
    if CONF_ZONE not in value and CONF_STATUS_SENSOR not in value:
        raise cv.Invalid(
            "Valid sensor config must include either zone: or status_indicator:. Neither are specified."
        )
    if (
        CONF_STATUS_SENSOR in value
        and value[CONF_STATUS_SENSOR] not in PANEL_SENSORS
        and CONF_PARTITION not in value
    ):
        raise cv.Invalid(
            str(value[CONF_STATUS_SENSOR]) + " must be specified with partition value"
        )
    if CONF_ZONE in value and CONF_PARTITION not in value:
        raise cv.Invalid("Zone sensors must also specify a partition")
    if CONF_ZONE in value and CONF_EMULATED_ZONE in value and value[CONF_ZONE] < 8:
        raise cv.Invalid(
            "zone: value must be greater than 8.  First 8 zones are used for panel hardwired zones"
        )
    return value


def _final_validate(config):
    """Check a zone against the hub's settings, which this schema cannot see."""
    full = fv.full_config.get()
    hub = full.get("vista_alarm_panel")
    if isinstance(hub, list):
        hub = hub[0] if hub else None
    if hub is None:
        return config

    # Partition status indicators come only from that partition's keypad
    # traffic.  A zone is only warned about: a direct-RF zone updates without
    # it, but its bypass and alarm flags are cleared by its partition's lights.
    partition = config.get(CONF_PARTITION)
    if (
        CONF_ZONE in config
        and partition is not None
        and hub.get(f"keypad_addr_{partition}", 0) == 0
    ):
        _LOGGER.warning(
            "Zone %d is on partition %d, which has no keypad (keypad_addr_%d); "
            "its state will not be reconciled against that partition's lights.",
            config[CONF_ZONE],
            partition,
            partition,
        )
    if (
        CONF_STATUS_SENSOR in config
        and partition is not None
        and hub.get(f"keypad_addr_{partition}", 0) == 0
    ):
        raise cv.Invalid(
            f"partition: {partition} has no keypad (keypad_addr_{partition} is 0 or "
            "unset), so this indicator would never be updated."
        )

    if CONF_ZONE not in config or not config.get(CONF_EMULATED_ZONE, False):
        return config
    zone = config[CONF_ZONE]
    if CONF_RFSERIAL in config:
        if not hub.get("rf_receiver_emulation", False):
            raise cv.Invalid(
                f"Emulated RF zone {zone} requires rf_receiver_emulation: true -- its "
                "messages are sent through the emulated RF receiver."
            )
        return config

    # Emulated hardwired zone: carried by an emulated zone expander.
    if hub.get("legacy_protocol", False):
        if not 10 <= zone <= 17:
            raise cv.Invalid(
                f"Emulated zone {zone} is out of range. The SE-series emulated "
                "expander carries zones 10-17."
            )
        return config
    if not 9 <= zone <= 48:
        raise cv.Invalid(
            f"Emulated zone {zone} is out of range. Emulated expanders carry "
            "zones 9-48 (addresses 7-11)."
        )
    # Expanders sit at addresses 7-11 (zones 9-16 at 7, ..., 41-48 at 11).
    # The RF receiver address can also be 7, and only one device may answer.
    exp_addr = 7 + (zone - 9) // 8
    if (
        hub.get("rf_receiver_emulation", False)
        and hub.get("rf_receiver_addr", 0) == exp_addr
    ):
        raise cv.Invalid(
            f"Emulated zone {zone} needs an expander at address {exp_addr}, which "
            "rf_receiver_addr is already using."
        )
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


CONFIG_SCHEMA = cv.All(
    binary_sensor.binary_sensor_schema(VistaBinarySensor).extend(
        {
            cv.GenerateID(CONF_ALARM_ID): cv.use_id(AlarmComponent),
            cv.Optional(CONF_PARTITION): cv.int_range(min=1, max=8),
            cv.Optional(CONF_ZONE): cv.int_range(min=1, max=128),
            cv.Optional(CONF_RFSERIAL): rf_serial,
            cv.Optional(CONF_EMULATED_ZONE): cv.boolean,
            cv.Optional(CONF_RFLOOP): cv.int_range(min=1, max=4),
            cv.Optional(CONF_STATUS_SENSOR): cv.one_of(*STATUS_SENSORS, upper=True),
        }
    ),
    _validate,
)


async def to_code(config):
    var = await binary_sensor.new_binary_sensor(config)
    hub = await cg.get_variable(config[CONF_ALARM_ID])
    await cg.register_parented(var, hub)

    if CONF_ZONE in config:
        if CONF_RFSERIAL in config and CONF_RFLOOP in config:
            if CONF_EMULATED_ZONE in config:
                cg.add(
                    hub.register_zone(
                        var,
                        config[CONF_PARTITION],
                        config[CONF_ZONE],
                        config[CONF_RFSERIAL],
                        config[CONF_RFLOOP],
                        True,
                    )
                )
            else:
                cg.add(
                    hub.register_zone(
                        var,
                        config[CONF_PARTITION],
                        config[CONF_ZONE],
                        config[CONF_RFSERIAL],
                        config[CONF_RFLOOP],
                        False,
                    )
                )
        elif CONF_EMULATED_ZONE in config and config[CONF_EMULATED_ZONE]:
            cg.add(
                hub.register_zone(
                    var, config[CONF_PARTITION], config[CONF_ZONE], 0, 0, True
                )
            )
            cg.add(hub.register_expander(config[CONF_ZONE]))
        else:
            cg.add(
                hub.register_zone(
                    var, config[CONF_PARTITION], config[CONF_ZONE], 0, 0, False
                )
            )
    elif config[CONF_STATUS_SENSOR] == "AC_POWER":
        cg.add(hub.register_ac(var))
    elif config[CONF_STATUS_SENSOR] == "BATTERY":
        cg.add(hub.register_bat(var))
    else:
        cg.add(
            hub.register_status_sensor(
                var, config[CONF_PARTITION], config[CONF_STATUS_SENSOR]
            )
        )
