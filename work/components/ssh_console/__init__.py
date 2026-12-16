"""SSH console: an SSH server (libssh) with an interactive esp_console line console."""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import esp32
from esphome.components.light import LightState
from esphome.components.sensor import Sensor
from esphome.components.switch import Switch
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
CONF_VOLTAGE = "voltage"
CONF_CURRENT = "current"
CONF_POWER = "power"
CONF_NTC = "ntc"
CONF_LED = "led"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(SSHConsole),
        cv.Required(CONF_USERNAME): cv.string_strict,
        cv.Required(CONF_PASSWORD): cv.string_strict,
        cv.Required(CONF_HOST_KEY): cv.string_strict,
        cv.Required(CONF_AUTHORIZED_KEYS): cv.string_strict,
        cv.Required(CONF_RELAY): cv.use_id(Switch),
        cv.Required(CONF_VOLTAGE): cv.use_id(Sensor),
        cv.Required(CONF_CURRENT): cv.use_id(Sensor),
        cv.Required(CONF_POWER): cv.use_id(Sensor),
        cv.Required(CONF_NTC): cv.use_id(Sensor),
        cv.Required(CONF_LED): cv.use_id(LightState),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_username(config[CONF_USERNAME]))
    cg.add(var.set_password(config[CONF_PASSWORD]))
    cg.add(var.set_host_key(config[CONF_HOST_KEY]))
    cg.add(var.set_authorized_keys(config[CONF_AUTHORIZED_KEYS]))
    cg.add(var.set_relay(await cg.get_variable(config[CONF_RELAY])))
    cg.add(var.set_voltage(await cg.get_variable(config[CONF_VOLTAGE])))
    cg.add(var.set_current(await cg.get_variable(config[CONF_CURRENT])))
    cg.add(var.set_power(await cg.get_variable(config[CONF_POWER])))
    cg.add(var.set_ntc(await cg.get_variable(config[CONF_NTC])))
    cg.add(var.set_led(await cg.get_variable(config[CONF_LED])))
    # esp_console is excluded by ESPHome's default IDF component list.
    esp32.include_builtin_idf_component("console")
