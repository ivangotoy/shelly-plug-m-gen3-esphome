"""SSH console: an SSH server (libssh) with an interactive esp_console line console.

Without a username nobody can log in; without a password only public keys are accepted.
"""

from pathlib import Path

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import esp32
from esphome.components.light import LightState
from esphome.components.sensor import Sensor
from esphome.components.switch import Switch
from esphome.components.text_sensor import TextSensor
from esphome.const import CONF_ID

CODEOWNERS = ["@ivangotoy"]
DEPENDENCIES = ["esp32"]

ssh_console_ns = cg.esphome_ns.namespace("ssh_console")
SSHConsole = ssh_console_ns.class_("SSHConsole", cg.Component)

CONF_USERNAME = "username"
CONF_PASSWORD = "password"
CONF_HOST_KEY = "host_key"
CONF_AUTHORIZED_KEYS = "authorized_keys"
CONF_RELAY = "relay"
CONF_RELAY_REQUEST = "relay_request"
CONF_VOLTAGE = "voltage"
CONF_CURRENT = "current"
CONF_POWER = "power"
CONF_NTC = "ntc"
CONF_LED = "led"
CONF_STATUS_TEXTS = "status_texts"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(SSHConsole),
        cv.Optional(CONF_USERNAME): cv.string_strict,
        cv.Optional(CONF_PASSWORD): cv.string_strict,
        cv.Optional(CONF_HOST_KEY): cv.string_strict,
        cv.Optional(CONF_AUTHORIZED_KEYS): cv.string_strict,
        cv.Required(CONF_RELAY): cv.use_id(Switch),
        # The "relay" command: called in the main loop with action 0 off, 1 on, 2 toggle (no switch call from the
        # SSH task); returns the relay state after it.
        cv.Required(CONF_RELAY_REQUEST): cv.returning_lambda,
        cv.Required(CONF_VOLTAGE): cv.use_id(Sensor),
        cv.Required(CONF_CURRENT): cv.use_id(Sensor),
        cv.Required(CONF_POWER): cv.use_id(Sensor),
        cv.Required(CONF_NTC): cv.use_id(Sensor),
        cv.Required(CONF_LED): cv.use_id(LightState),
        # Text sensors printed by the status command (name: state), for example why the relay is off.
        cv.Optional(CONF_STATUS_TEXTS): cv.ensure_list(cv.use_id(TextSensor)),
    }
).extend(cv.COMPONENT_SCHEMA)

# libssh 0.12.2's sntrup761.c sizes the arrays of its recursive Decode and Encode by a constant (761) at every level:
# about 54 KB of stack for one key exchange. sntrup761.cmake (next to this file) generates a copy sized by len (as
# OpenSSH) and swaps it in for the shipped file, deferred to the end of the top-level configure (the libssh target then
# exists); it stops the build when the shipped file is not the pinned one.
SNTRUP761_CMAKE = Path(__file__).resolve().parent.joinpath("sntrup761.cmake").as_posix()


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    # The login and the keys can also be set at run time (before setup), for example from provisioned values.
    # Without a host key one is generated on the first start and kept in NVS ("ssh_console"/"host_key").
    for key, setter in (
        (CONF_USERNAME, var.set_username),
        (CONF_PASSWORD, var.set_password),
        (CONF_HOST_KEY, var.set_host_key),
        (CONF_AUTHORIZED_KEYS, var.set_authorized_keys),
    ):
        if key in config:
            cg.add(setter(config[key]))
    cg.add(var.set_relay(await cg.get_variable(config[CONF_RELAY])))
    relay_request = await cg.process_lambda(
        config[CONF_RELAY_REQUEST], [(cg.int_, "action"), (cg.uint32, "age_ms")], return_type=cg.bool_
    )
    cg.add(var.set_relay_request(relay_request))
    cg.add(var.set_voltage(await cg.get_variable(config[CONF_VOLTAGE])))
    cg.add(var.set_current(await cg.get_variable(config[CONF_CURRENT])))
    cg.add(var.set_power(await cg.get_variable(config[CONF_POWER])))
    cg.add(var.set_ntc(await cg.get_variable(config[CONF_NTC])))
    cg.add(var.set_led(await cg.get_variable(config[CONF_LED])))
    for text_id in config.get(CONF_STATUS_TEXTS, []):
        cg.add(var.add_status_text(await cg.get_variable(text_id)))
    # esp_console is excluded by ESPHome's default IDF component list.
    esp32.include_builtin_idf_component("console")
    esp32.add_src_cmake(
        f'include("{SNTRUP761_CMAKE}")\n'
        'cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL plug_sntrup761_swap)\n'
    )
