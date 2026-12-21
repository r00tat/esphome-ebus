import esphome.codegen as cg
from esphome.components import ebus, sensor
import esphome.config_validation as cv
from esphome.const import CONF_ADDRESS, CONF_ID

from esphome.components.vaillant_vrc720 import validate_target_address

DOMAIN = "vaillant_heatpump"

CODEOWNERS = ["@burmistrzak"]

DEPENDENCIES = ["ebus"]

CONF_EBUS_ID = "ebus_id"
CONF_HEAT_PUMP_ID = "heat_pump_id"
CONF_PASSIVE_FRESHNESS = "passive_freshness"

DEFAULT_HEAT_PUMP_ADDRESS = 0x08
# Same default as vaillant_vrc720: a reply another master fetched within this
# window replaces our own poll of the same selector.
DEFAULT_PASSIVE_FRESHNESS = "25s"

vaillant_ns = cg.esphome_ns.namespace("vaillant")
VaillantHeatPump = vaillant_ns.class_("VaillantHeatPump", cg.PollingComponent)
HeatPumpSensor = vaillant_ns.class_("HeatPumpSensor", sensor.Sensor, cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(VaillantHeatPump),
        cv.Required(CONF_EBUS_ID): cv.use_id(ebus.EBUSHub),
        cv.Optional(CONF_ADDRESS, default=DEFAULT_HEAT_PUMP_ADDRESS): validate_target_address,
        cv.Optional(CONF_PASSIVE_FRESHNESS, default=DEFAULT_PASSIVE_FRESHNESS): (
            cv.positive_time_period_milliseconds
        ),
    }
).extend(cv.polling_component_schema("60s"))


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    hub = await cg.get_variable(config[CONF_EBUS_ID])
    cg.add(var.set_ebus_hub(hub))
    cg.add(var.set_address(config[CONF_ADDRESS]))
    cg.add(var.set_passive_freshness(config[CONF_PASSIVE_FRESHNESS].total_milliseconds))
