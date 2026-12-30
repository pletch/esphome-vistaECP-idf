# Copyright (C) 2020 Alain Turbide
# Copyright (C) 2025-2026 Tim Pletcher
#
# This file is part of esphome-vistaECP-idf, derived from esphome-vistaECP
# (https://github.com/Dilbert66/esphome-vistaECP).
#
# Licensed under the GNU Lesser General Public License v2.1.
# See COPYING.LESSER in the project root for details.

import logging

import esphome.codegen as cg
from esphome.components import (
    esp32,
    sensor as sensor_mod,
    text_sensor as ts_mod,
    time as time_,
)
from esphome.components.ota import request_ota_state_listeners
import esphome.config_validation as cv
from esphome.const import (
    CONF_ACCURACY_DECIMALS,
    CONF_DEVICE_CLASS,
    CONF_DISABLED_BY_DEFAULT,
    CONF_ENTITY_CATEGORY,
    CONF_FORCE_UPDATE,
    CONF_ICON,
    CONF_ID,
    CONF_NAME,
    CONF_STATE_CLASS,
    CONF_TIME_ID,
    CONF_UNIT_OF_MEASUREMENT,
)
from esphome.core import CORE, ID
import esphome.final_validate as fv

# Declare dependency on the OTA component so that ESPHome ensures it is
# initialized before this component and get_global_ota_callback() is valid.
# request_ota_state_listeners() enables USE_OTA_STATE_LISTENER so that
# OTAGlobalStateListener and get_global_ota_callback() are compiled in.
DEPENDENCIES = ["ota"]

# The CC1101 health sensors are created without any YAML.  The time
# component is loaded for its RealTimeClock class, so the panel builds
# whether or not a time: platform is configured.
AUTO_LOAD = ["sensor", "time"]

_LOGGER = logging.getLogger(__name__)

# The bus code, shared with esphome-vistaTS: downloaded at this commit when building.
ECP_BUS_REPO = "https://github.com/pletch/honeywell-ecp-bus.git"
ECP_BUS_REF = "cbd96242e7c723fdfd8f7cced18c9ccf2f5a1011"

alarm_panel_ns = cg.esphome_ns.namespace("alarm_panel")
AlarmComponent = alarm_panel_ns.class_("VistaESPHome", cg.PollingComponent)

CONF_ACCESSCODE = "access_code"
CONF_DEFAULTPARTITION = "default_partition"
CONF_DEBUGLOG = "debug_logging"
CONF_DEBUGPULSE = "debug_pulsing"
CONF_DEBUG_RF_INJECT = "debug_rf_inject"
CONF_KEYPAD1 = "keypad_addr_1"
CONF_KEYPAD2 = "keypad_addr_2"
CONF_KEYPAD3 = "keypad_addr_3"
CONF_KEYPAD4 = "keypad_addr_4"
CONF_KEYPAD5 = "keypad_addr_5"
CONF_KEYPAD6 = "keypad_addr_6"
CONF_KEYPAD7 = "keypad_addr_7"
CONF_KEYPAD8 = "keypad_addr_8"
CONF_AUIADDR = "aui_addr"
CONF_KEYS_FROM_AUI = "keys_from_aui"
CONF_AUTOCLOCKSYNC = "aui_auto_clock_sync"
CONF_RXPIN = "rx_pin"
CONF_TXPIN = "tx_pin"
CONF_MONITORPIN = "monitor_pin"
CONF_UART1 = "uart_1"
CONF_UART2 = "uart_2"
CONF_INVERT_RX = "invert_rx"
CONF_ECP_BUS_PATH = "ecp_bus_path"
CONF_INVERT_MONITOR = "invert_monitor"
CONF_TTL = "ttl"
CONF_QUICKARM = "quickarm"
CONF_REQUIRE_DISARM_CODE = "require_disarm_code"
CONF_LRR = "lrr_supervisor"
CONF_RFR = "rf_receiver_emulation"
CONF_RFRADDR = "rf_receiver_addr"
CONF_LEGACYPROTOCOL = "legacy_protocol"
CONF_CC1101_MOSI = "cc1101_mosi_pin"
CONF_CC1101_MISO = "cc1101_miso_pin"
CONF_CC1101_SCK = "cc1101_sck_pin"
CONF_CC1101_CSN = "cc1101_csn_pin"
CONF_CC1101_GDO0 = "cc1101_gdo0_pin"
CONF_CC1101_SPI_BUS = "cc1101_spi_bus"
CONF_RF_HEARTBEAT_EXTERNAL = "rf_heartbeat_external"
CONF_CC1101_RSSI_THRESHOLD = "cc1101_rssi_threshold"

# Highest GPIO number on any supported ESP32 variant (ESP32-S3 has GPIO48).
GPIO_MAX = 48

CC1101_PINS = [
    CONF_CC1101_MOSI,
    CONF_CC1101_MISO,
    CONF_CC1101_SCK,
    CONF_CC1101_CSN,
    CONF_CC1101_GDO0,
]


KEYPAD_ADDR_KEYS = [
    CONF_KEYPAD1,
    CONF_KEYPAD2,
    CONF_KEYPAD3,
    CONF_KEYPAD4,
    CONF_KEYPAD5,
    CONF_KEYPAD6,
    CONF_KEYPAD7,
    CONF_KEYPAD8,
]


# 0 disables a partition's keypad; otherwise a keypad must use one of the
# addresses the runtime handles: 16-23, or 31 (used on SE-series panels;
# mark_pulse_ and the command writer special-case it).
def keypad_address(value):
    value = cv.int_(value)
    if value not in (0, 31) and not 16 <= value <= 23:
        raise cv.Invalid(
            f"Keypad address {value} is not valid. Use 16-23 or 31, or 0 to disable."
        )
    return value


def validate_keypads(config):
    if config[CONF_KEYS_FROM_AUI]:
        # The AUI address stands in for the keypad of default_partition.  The
        # sign-on covers one partition only, so there is no mixing the two.
        if config[CONF_AUIADDR] == 0:
            raise cv.Invalid("keys_from_aui: true requires aui_addr (1, 2, 5, or 6).")
        if config.get(CONF_LEGACYPROTOCOL, False):
            raise cv.Invalid(
                "keys_from_aui is not supported on legacy SE-series panels."
            )
        if any(config[key] != 0 for key in KEYPAD_ADDR_KEYS):
            raise cv.Invalid(
                "keys_from_aui: true replaces the keypad address of default_partition, "
                "the only partition it can serve. Remove every keypad_addr_#, or turn "
                "keys_from_aui off to use more than one partition."
            )
        return config
    used = [config[key] for key in KEYPAD_ADDR_KEYS if config[key] != 0]
    if len(used) != len(set(used)):
        raise cv.Invalid("Each partition's keypad_addr_# must be a different address.")
    if all(config[key] == 0 for key in KEYPAD_ADDR_KEYS):
        raise cv.Invalid(
            "All partition keypads assigned 0. At minimum one 'keypad_addr_#' must be defined in YAML and assigned a valid address"
        )
    return config


def validate_pins(config):
    pins = {CONF_RXPIN: config[CONF_RXPIN], CONF_TXPIN: config[CONF_TXPIN]}
    if config[CONF_MONITORPIN] >= 0:
        pins[CONF_MONITORPIN] = config[CONF_MONITORPIN]
    for key in CC1101_PINS:
        if key in config:
            pins[key] = config[key]
    seen = {}
    for key, pin in pins.items():
        if pin in seen:
            raise cv.Invalid(f"{key} and {seen[pin]} are both set to GPIO{pin}.")
        seen[pin] = key
    if config[CONF_MONITORPIN] >= 0 and config[CONF_UART2] == config[CONF_UART1]:
        raise cv.Invalid("uart_2 must be a different UART from uart_1.")
    return config


def validate_c6_uarts(config):
    if esp32.get_esp32_variant() == esp32.const.VARIANT_ESP32C6 and (
        config[CONF_UART1] == 2 or config[CONF_UART2] == 2
    ):
        raise cv.Invalid(
            "LP UART on ESP32-C6 is not currently supported.  Please use HW UARTs 0/1"
        )
    return config


def validate_auiaddr(config):
    valid_values = [0, 1, 2, 5, 6]
    if config[CONF_AUIADDR] not in valid_values:
        raise cv.Invalid(
            "Invalid value for aui_addr. Valid enabled values are 1,2,5,6 or 0 if explicitly disabled"
        )
    if config.get(CONF_LEGACYPROTOCOL, False) and config[CONF_AUIADDR] != 0:
        raise cv.Invalid(
            "aui_addr is not supported on legacy SE-series panels. Set aui_addr to 0 or remove it when legacy_protocol is enabled."
        )
    return config


def validate_clocksync(config):
    if config.get(CONF_AUTOCLOCKSYNC) and config[CONF_AUIADDR] == 0:
        raise cv.Invalid(
            "aui_auto_clock_sync: true requires a non-zero aui_addr (1, 2, 5, or 6)"
        )
    if config.get(CONF_AUTOCLOCKSYNC) and config.get(CONF_LEGACYPROTOCOL, False):
        raise cv.Invalid(
            "aui_auto_clock_sync is not supported on legacy SE-series panels."
        )
    return config


def validate_cc1101(config):
    present = [p for p in CC1101_PINS if p in config]
    if present and len(present) != len(CC1101_PINS):
        missing = [p for p in CC1101_PINS if p not in config]
        raise cv.Invalid(
            f"CC1101: all five SPI pins must be specified together. Missing: {missing}"
        )
    # Skip rf_receiver_emulation check when debug_pulsing is active — CC1101 will
    # be disabled at code-generation time because both features share the RMT peripheral.
    if (
        present
        and not config.get(CONF_DEBUGPULSE, False)
        and not config.get(CONF_RFR, False)
    ):
        raise cv.Invalid(
            "CC1101 pins are configured but rf_receiver_emulation is not set to true. "
            "The CC1101 requires an emulated RF receiver device on the ECP bus."
        )
    # The injection service sends through the emulated receiver, so without
    # one it could never do anything.  Deliberately not switched on by RF
    # emulation itself: it lets anyone able to call Home Assistant actions
    # restore, check in or trip any enrolled transmitter -- real ones
    # included -- with the panel taking it as genuine.
    if config.get(CONF_DEBUG_RF_INJECT, False) and not config.get(CONF_RFR, False):
        raise cv.Invalid(
            "debug_rf_inject requires rf_receiver_emulation: true -- the injected "
            "messages are sent through the emulated RF receiver."
        )
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(AlarmComponent),
            cv.Optional(CONF_ACCESSCODE, default=""): cv.string,
            cv.Optional(CONF_DEFAULTPARTITION, default=1): cv.int_range(min=1, max=8),
            cv.Optional(CONF_DEBUGLOG, default=False): cv.boolean,
            cv.Optional(CONF_DEBUGPULSE, default=False): cv.boolean,
            cv.Optional(CONF_DEBUG_RF_INJECT, default=False): cv.boolean,
            cv.Optional(CONF_KEYPAD1, default=0): keypad_address,
            cv.Optional(CONF_KEYPAD2, default=0): keypad_address,
            cv.Optional(CONF_KEYPAD3, default=0): keypad_address,
            cv.Optional(CONF_KEYPAD4, default=0): keypad_address,
            cv.Optional(CONF_KEYPAD5, default=0): keypad_address,
            cv.Optional(CONF_KEYPAD6, default=0): keypad_address,
            cv.Optional(CONF_KEYPAD7, default=0): keypad_address,
            cv.Optional(CONF_KEYPAD8, default=0): keypad_address,
            cv.Optional(CONF_AUIADDR, default=0): cv.int_,
            cv.Optional(CONF_KEYS_FROM_AUI, default=False): cv.boolean,
            cv.Optional(CONF_AUTOCLOCKSYNC): cv.boolean,
            cv.Required(CONF_RXPIN): cv.int_range(min=0, max=GPIO_MAX),
            cv.Required(CONF_TXPIN): cv.int_range(min=0, max=GPIO_MAX),
            cv.Required(CONF_UART1): cv.int_range(min=0, max=2),
            cv.Optional(CONF_MONITORPIN, default=-1): cv.int_range(
                min=-1, max=GPIO_MAX
            ),
            cv.Optional(CONF_UART2, default=-1): cv.int_range(min=-1, max=2),
            # For trying bus changes: a local copy of the honeywell-ecp-bus repo, used in
            # place of the pinned commit.  The folder must keep that name.
            cv.Optional(CONF_ECP_BUS_PATH): cv.directory,
            cv.Optional(CONF_INVERT_RX, default=True): cv.boolean,
            cv.Optional(CONF_INVERT_MONITOR, default=True): cv.boolean,
            cv.Optional(CONF_TTL, default=30): cv.int_range(min=1, max=3600),
            cv.Optional(CONF_QUICKARM): cv.boolean,
            cv.Optional(CONF_REQUIRE_DISARM_CODE, default=True): cv.boolean,
            cv.Optional(CONF_LRR): cv.boolean,
            cv.Optional(CONF_RFR): cv.boolean,
            cv.Optional(CONF_RFRADDR, default=0): cv.int_range(min=0, max=7),
            cv.Optional(CONF_LEGACYPROTOCOL, default=False): cv.boolean,
            cv.Optional(CONF_CC1101_MOSI): cv.int_range(min=0, max=GPIO_MAX),
            cv.Optional(CONF_CC1101_MISO): cv.int_range(min=0, max=GPIO_MAX),
            cv.Optional(CONF_CC1101_SCK): cv.int_range(min=0, max=GPIO_MAX),
            cv.Optional(CONF_CC1101_CSN): cv.int_range(min=0, max=GPIO_MAX),
            cv.Optional(CONF_CC1101_GDO0): cv.int_range(min=0, max=GPIO_MAX),
            cv.Optional(CONF_CC1101_SPI_BUS, default=2): cv.one_of(2, 3, int=True),
            cv.Optional(CONF_CC1101_RSSI_THRESHOLD, default=-87): cv.int_range(
                min=-95, max=-65
            ),
            cv.Optional(CONF_RF_HEARTBEAT_EXTERNAL, default=False): cv.boolean,
            # The clock for AUI panel time sync.  Optional: with exactly one
            # time: component configured, that one is used.
            cv.Optional(CONF_TIME_ID): cv.use_id(time_.RealTimeClock),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(cv.polling_component_schema("5000ms")),
    # The bus, RF and UART code is written against ESP-IDF and FreeRTOS on
    # ESP32; say so at validation rather than failing at compile.
    cv.only_on_esp32,
    cv.only_with_framework("esp-idf"),
    validate_keypads,
    validate_pins,
    validate_c6_uarts,
    validate_auiaddr,
    validate_clocksync,
    validate_cc1101,
)


def _configured_time_ids(full_config):
    return [entry[CONF_ID] for entry in full_config.get("time", []) if CONF_ID in entry]


def _final_validate(config):
    # Clock sync needs a time source.  Name one with time_id, or configure
    # exactly one time: component for it to be picked up automatically.
    if not config.get(CONF_AUTOCLOCKSYNC) or CONF_TIME_ID in config:
        return config
    times = _configured_time_ids(fv.full_config.get())
    if not times:
        raise cv.Invalid(
            "aui_auto_clock_sync: true needs a time source. Add a time: component "
            "(for example platform: homeassistant)."
        )
    if len(times) > 1:
        raise cv.Invalid(
            "aui_auto_clock_sync: true and more than one time: component is "
            "configured. Set time_id: to the one the panel clock should follow."
        )
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


async def _time_source(config):
    """The configured time_id, or the only time: component, or None."""
    if CONF_TIME_ID in config:
        return await cg.get_variable(config[CONF_TIME_ID])
    times = _configured_time_ids(CORE.config)
    if len(times) == 1:
        return await cg.get_variable(times[0])
    if times and config[CONF_AUIADDR] != 0:
        _LOGGER.warning(
            "More than one time: component and no time_id set; the "
            "set_panel_time service will have no time source."
        )
    return None


def _require_rmt_driver():
    # ESPHome leaves esp_driver_rmt out of the build unless a component asks
    # for it.  Under IDF 5.x the legacy "driver" component still dragged it in
    # through its REQUIRES, which hid this; IDF 6 dropped that, so without the
    # request driver/rmt_rx.h is not on the include path.
    esp32.include_builtin_idf_component("esp_driver_rmt")


async def to_code(config):

    # Enable USE_OTA_STATE_LISTENER so OTAGlobalStateListener and
    # get_global_ota_callback() are compiled into the firmware.
    request_ota_state_listeners()

    esp32.add_idf_sdkconfig_option("CONFIG_FREERTOS_HZ", 1000)
    esp32.add_idf_sdkconfig_option(
        "CONFIG_ESP_TIMER_SUPPORTS_ISR_DISPATCH_METHOD", True
    )

    # Place the UART ISR in IRAM so it keeps running while the flash cache is
    # disabled.  Any SPI flash write -- an NVS commit from the preferences
    # component or safe_mode's boot-counter reset, both of which happen a few
    # seconds into every boot -- masks every interrupt handler that lives in
    # flash.  With the UART ISR among them, no UART_DATA events are posted for
    # the duration, the in-progress frame read times out, and the bytes surface
    # afterwards as a desynchronized stream.
    #
    # This is not optional: init_uart() passes ESP_INTR_FLAG_IRAM to
    # uart_driver_install(), which rejects the call unless this is set.  The two
    # are deliberately coupled here rather than left to the user's YAML.
    esp32.add_idf_sdkconfig_option("CONFIG_UART_ISR_IN_IRAM", True)

    var = cg.new_Pvariable(
        config[CONF_ID],
        config[CONF_RXPIN],
        config[CONF_TXPIN],
        config[CONF_UART1],
        config[CONF_MONITORPIN],
        config[CONF_UART2],
    )

    if CONF_ECP_BUS_PATH in config:
        esp32.add_idf_component(
            name="honeywell-ecp-bus", path=str(config[CONF_ECP_BUS_PATH])
        )
    else:
        esp32.add_idf_component(
            name="honeywell-ecp-bus", repo=ECP_BUS_REPO, ref=ECP_BUS_REF
        )
    cg.add(var.set_line_inversion(config[CONF_INVERT_RX], config[CONF_INVERT_MONITOR]))
    cg.add(var.set_access_code(config[CONF_ACCESSCODE]))
    cg.add(var.set_default_partition(config[CONF_DEFAULTPARTITION]))
    if config[CONF_DEBUGLOG]:
        cg.add_define("DEBUG_LOG")
        cg.add_build_flag("-DECP_BUS_DEBUG_LOG")
    if config[CONF_DEBUGPULSE]:
        cg.add_build_flag("-DECP_BUS_DEBUG_PULSE")
        _require_rmt_driver()
    if config[CONF_DEBUG_RF_INJECT]:
        # Registers the debug_send_rf_message service: hands the panel an
        # arbitrary RF status byte for any serial, as if heard on air.
        cg.add_define("DEBUG_RF_INJECT")
    if config[CONF_LEGACYPROTOCOL]:
        # A build flag, not a define: it reaches the bus component too, and both
        # must agree on it.
        cg.add_build_flag("-DLEGACY_SE_PROTOCOL")
        _LOGGER.info("Enabling Legacy Protocol Option")
    if config[CONF_KEYPAD1] != 0:
        cg.add(var.set_partition_keypad(1, config[CONF_KEYPAD1]))
    if config[CONF_KEYPAD2] != 0:
        cg.add(var.set_partition_keypad(2, config[CONF_KEYPAD2]))
    if config[CONF_KEYPAD3] != 0:
        cg.add(var.set_partition_keypad(3, config[CONF_KEYPAD3]))
    if config[CONF_KEYPAD4] != 0:
        cg.add(var.set_partition_keypad(4, config[CONF_KEYPAD4]))
    if config[CONF_KEYPAD5] != 0:
        cg.add(var.set_partition_keypad(5, config[CONF_KEYPAD5]))
    if config[CONF_KEYPAD6] != 0:
        cg.add(var.set_partition_keypad(6, config[CONF_KEYPAD6]))
    if config[CONF_KEYPAD7] != 0:
        cg.add(var.set_partition_keypad(7, config[CONF_KEYPAD7]))
    if config[CONF_KEYPAD8] != 0:
        cg.add(var.set_partition_keypad(8, config[CONF_KEYPAD8]))
    if CONF_AUIADDR in config:
        cg.add(var.set_auiaddr(config[CONF_AUIADDR]))
    if config[CONF_KEYS_FROM_AUI]:
        cg.add(var.set_keys_from_aui(config[CONF_DEFAULTPARTITION]))
    cg.add(var.initialize_partition_sensors())
    cg.add(var.set_ttl(config[CONF_TTL]))
    if CONF_QUICKARM in config:
        cg.add(var.set_quick_arm(config[CONF_QUICKARM]))
    cg.add(var.set_require_disarm_code(config[CONF_REQUIRE_DISARM_CODE]))
    if CONF_LRR in config:
        cg.add(var.set_lrr_supervisor(config[CONF_LRR]))
    if CONF_RFR in config:
        cg.add(var.set_rfr_emulation(config[CONF_RFR], config[CONF_RFRADDR]))
    if CONF_CC1101_MOSI in config:
        if config[CONF_DEBUGPULSE]:
            # debug_pulsing uses the RMT peripheral — CC1101 reception is incompatible.
            # Skip CC1101_RECEIVER define and hardware init so both can coexist in YAML.
            _LOGGER.warning(
                "CC1101 hardware receiver disabled because debug_pulsing is enabled "
                "(both use the RMT peripheral and cannot run simultaneously)."
            )
        else:
            cg.add_define("CC1101_RECEIVER")
            _require_rmt_driver()
            cg.add(
                var.init_cc1101(
                    config[CONF_CC1101_MOSI],
                    config[CONF_CC1101_MISO],
                    config[CONF_CC1101_SCK],
                    config[CONF_CC1101_CSN],
                    config[CONF_CC1101_GDO0],
                    config[CONF_CC1101_SPI_BUS],
                )
            )
            cg.add(var.set_cc1101_rssi_threshold(config[CONF_CC1101_RSSI_THRESHOLD]))
            _LOGGER.info(
                "CC1101 hardware receiver enabled (RSSI threshold: %d dBm)",
                config[CONF_CC1101_RSSI_THRESHOLD],
            )
    if CONF_AUTOCLOCKSYNC in config:
        cg.add(var.set_clocksync(config[CONF_AUTOCLOCKSYNC]))
    rtc = await _time_source(config)
    if rtc is not None:
        cg.add(var.set_time(rtc))
    if config[CONF_RF_HEARTBEAT_EXTERNAL]:
        cg.add(var.set_rf_heartbeat_external(True))
        _LOGGER.info(
            "RF virtual zone heartbeats set to external mode — use set_rf_zone_heartbeat service"
        )

    await cg.register_component(var, config)

    # --- Diagnostic text sensors for configuration info ---
    # Create one text_sensor::TextSensor per config property.  These are
    # registered via the standard ESPHome codegen path so entity metadata
    # (name, entity_category) is emitted into the generated ::setup() where
    # the protected configure_entity_() call is accessible.  Each sensor
    # publishes its value immediately in setup() and then never changes,
    # giving the user a permanent at-a-glance view of the component config
    # in HA under the device's Diagnostic section.

    text_sensor_cls = cg.esphome_ns.namespace("text_sensor").class_("TextSensor")

    async def add_diag(name: str, value: str, icon: str = "mdi:expansion-card-variant"):
        slug = "".join(c if c.isalnum() else "_" for c in name.lower()).strip("_")
        sensor_id = ID(f"vista_diag_{slug}", is_declaration=True, type=text_sensor_cls)
        sensor_config = {
            CONF_ID: sensor_id,
            CONF_NAME: name,
            CONF_ENTITY_CATEGORY: "diagnostic",
            CONF_DISABLED_BY_DEFAULT: False,
            CONF_ICON: icon,
        }
        sensor_var = await ts_mod.new_text_sensor(sensor_config)
        cg.add(sensor_var.publish_state(value))
        return sensor_var

    protocol = (
        "Vista SE (Legacy)" if config.get(CONF_LEGACYPROTOCOL, False) else "Vista 20P"
    )
    await add_diag("Panel Protocol", protocol, "mdi:alarm-panel")

    keypad_map = [
        (1, CONF_KEYPAD1),
        (2, CONF_KEYPAD2),
        (3, CONF_KEYPAD3),
        (4, CONF_KEYPAD4),
        (5, CONF_KEYPAD5),
        (6, CONF_KEYPAD6),
        (7, CONF_KEYPAD7),
        (8, CONF_KEYPAD8),
    ]
    active_parts = [(p, config[c]) for p, c in keypad_map if config[c] != 0]
    if config[CONF_KEYS_FROM_AUI]:
        active_parts = [(config[CONF_DEFAULTPARTITION], config[CONF_AUIADDR])]
    kp_str = ", ".join(f"P{p}: {addr}" for p, addr in active_parts)
    await add_diag("Active Partitions (keypad addr)", kp_str, "mdi:alarm-panel")

    cc1101_active = CONF_CC1101_MOSI in config and not config.get(
        CONF_DEBUGPULSE, False
    )
    if config.get(CONF_RFR, False):
        rfr_addr = config[CONF_RFRADDR]
        rf_str = (
            f"CC1101 HW @ addr:{rfr_addr}"
            if cc1101_active
            else f"SW emulated @ addr:{rfr_addr}"
        )
    else:
        rf_str = "Disabled"
    await add_diag("RF Receiver Emulation", rf_str)

    lrr = config.get(CONF_LRR, False)
    await add_diag("LRR Supervisor", "Enabled" if lrr else "Disabled")

    aui = config[CONF_AUIADDR]
    await add_diag("AUI Address", f"{aui}" if aui != 0 else "Disabled")

    panel_bs = [
        entry
        for entry in CORE.config.get("binary_sensor", [])
        if entry.get("platform") == "vista_alarm_panel"
    ]

    expander_zones = sorted(
        entry["zone"]
        for entry in panel_bs
        if entry.get("emulated") is True and "rf_serial" not in entry
    )
    exp_str = (
        ", ".join(str(z) for z in expander_zones) if expander_zones else "Disabled"
    )
    await add_diag("Expander Emulation (zones)", exp_str)

    rf_emulated_zones = sorted(
        entry["zone"]
        for entry in panel_bs
        if entry.get("emulated") is True and "rf_serial" in entry
    )
    rf_emu_str = (
        ", ".join(str(z) for z in rf_emulated_zones)
        if rf_emulated_zones
        else "Disabled"
    )
    await add_diag("RF Emulated Zones", rf_emu_str)

    chksum_sensor = await add_diag("ECP Bus Checksum Failures", "0", "mdi:counter")
    cg.add(var.set_chksum_fail_sensor(chksum_sensor))

    # --- Numeric diagnostics ---
    # Unlike the text diagnostics above, Home Assistant can graph these and
    # alert on them.
    async def add_numeric_diag(name: str, **extra):
        slug = "".join(c if c.isalnum() else "_" for c in name.lower()).strip("_")
        sensor_config = {
            CONF_ID: ID(f"vista_{slug}", is_declaration=True, type=sensor_mod.Sensor),
            CONF_NAME: name,
            CONF_ENTITY_CATEGORY: "diagnostic",
            CONF_DISABLED_BY_DEFAULT: False,
            CONF_ICON: "mdi:counter",
            CONF_ACCURACY_DECIMALS: 0,
            CONF_FORCE_UPDATE: False,
            CONF_STATE_CLASS: sensor_mod.StateClasses.STATE_CLASS_TOTAL_INCREASING,
            **extra,
        }
        return await sensor_mod.new_sensor(sensor_config)

    unrecognized = await add_numeric_diag("ECP Bus Unrecognized Messages")
    cg.add(var.set_unrecognized_sensor(unrecognized))

    # --- CC1101 health sensors ---
    if cc1101_active:
        packet_age = await add_numeric_diag(
            "RF Time Since Valid Packet",
            **{
                CONF_ICON: "mdi:timer-sand",
                CONF_UNIT_OF_MEASUREMENT: "s",
                CONF_DEVICE_CLASS: "duration",
                CONF_STATE_CLASS: sensor_mod.StateClasses.STATE_CLASS_MEASUREMENT,
            },
        )
        overdue_count = await add_numeric_diag(
            "RF Sensors Overdue",
            **{
                CONF_ICON: "mdi:timer-alert-outline",
                CONF_STATE_CLASS: sensor_mod.StateClasses.STATE_CLASS_MEASUREMENT,
            },
        )
        restarts = await add_numeric_diag("RF Capture Restarts")
        reinits = await add_numeric_diag("RF Radio Re-inits")
        cg.add(var.set_rf_sensors(packet_age, overdue_count, restarts, reinits))
