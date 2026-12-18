"""ota_key_required: uploads only with the unit key and under the owner's maintenance rule.

With `api: encryption:` and no key in the YAML (one image for every unit), ESPHome builds the native OTA with the
provisioned key but accepts plaintext uploads ("offered, plaintext accepted"); `ota: encryption:` cannot be set then.
This component adds the USE_OTA_ENCRYPTION_REQUIRED define, so a client without encryption support is refused at the
feature exchange, and a gate that keeps the native upload from taking any client unless:
- the unit key is there (normal mode: the API's key; safe mode: the saved key, read once), and
- `admit` returns true (normal mode: no start pending, the relay may be on; see glue/maint.h).
The gate holds the upload component's loop off; a refused client is never read and never reaches the blocking
transfer. It runs in safe mode too (registered before safe_mode, priority 52).
ESPHome's web upload (POST /update, auto-loaded by captive_portal and served while the portal is up) has neither the
key nor the admit check, and in safe mode no login either: the component registers a handler ahead of it that refuses
every such request (403, nothing written), in every boot mode.
`api_admit` does the same for the native API: a unit without its key keeps the API closed until the local
enrollment window is open (button press, plug_ext.h).
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID
from esphome.core import CoroPriority, coroutine_with_priority

CODEOWNERS = ["@ivangotoy"]
DEPENDENCIES = ["ota", "api"]

ota_key_required_ns = cg.esphome_ns.namespace("ota_key_required")
OtaGate = ota_key_required_ns.class_("OtaGate", cg.Component)

CONF_OTA_ID = "ota_id"
CONF_ADMIT = "admit"
CONF_API_ID = "api_id"
CONF_API_ADMIT = "api_admit"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(OtaGate),
        cv.Required(CONF_OTA_ID): cv.use_id(cg.Component),
        cv.Required(CONF_ADMIT): cv.returning_lambda,
        cv.Required(CONF_API_ID): cv.use_id(cg.Component),
        cv.Required(CONF_API_ADMIT): cv.returning_lambda,
    }
).extend(cv.COMPONENT_SCHEMA)


@coroutine_with_priority(CoroPriority.WEB_SERVER_OTA)
async def to_code(config):
    cg.add_define("USE_OTA_ENCRYPTION_REQUIRED")
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_ota(await cg.get_variable(config[CONF_OTA_ID])))
    admit = await cg.process_lambda(config[CONF_ADMIT], [], return_type=cg.bool_)
    cg.add(var.set_admit(admit))
    api_admit = await cg.process_lambda(config[CONF_API_ADMIT], [], return_type=cg.bool_)
    cg.add(var.set_api_admit(api_admit))
    # The API is set up after safe mode (priority 40): this line runs only in a normal boot.
    cg.add(var.set_api(await cg.get_variable(config[CONF_API_ID])))
