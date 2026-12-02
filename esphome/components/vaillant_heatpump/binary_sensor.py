import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
from esphome.const import CONF_ICON, CONF_ID, CONF_NAME
from esphome.types import ConfigType

import esphome.components.vaillant_vrc720 as vrc720
from . import CONF_HEAT_PUMP_ID, VaillantHeatPump, vaillant_ns
from .registers import (
    B51A_BINARY_ICONS,
    B51A_BINARY_REGISTERS,
    BINARY_ICONS,
    BINARY_REGISTERS,
    REGISTER_TARGETS,
)

DEPENDENCIES = ["vaillant_heatpump"]

CONF_REGISTER = "register"
CONF_B51A_REGISTER = "b51a_register"
CONF_TARGET_ADDRESS = "address"

HeatPumpBinarySensor = vaillant_ns.class_(
    "HeatPumpBinarySensor", binary_sensor.BinarySensor, cg.Component
)


def _inject_defaults(config):
    if CONF_B51A_REGISTER in config:
        name = config[CONF_B51A_REGISTER]
        config.setdefault(CONF_NAME, B51A_BINARY_REGISTERS[name][3])
        config.setdefault(CONF_ICON, B51A_BINARY_ICONS.get(name, "mdi:toggle-switch"))
        return config
    if CONF_REGISTER not in config:
        return config  # _validate_one_selector reports the missing key
    name = config[CONF_REGISTER]
    config.setdefault(CONF_NAME, BINARY_REGISTERS[name][2])
    config.setdefault(CONF_ICON, BINARY_ICONS.get(name, "mdi:toggle-switch"))
    return config


_PLATFORM_SCHEMA = (
    binary_sensor.binary_sensor_schema(HeatPumpBinarySensor)
    .extend(
        {
            cv.GenerateID(CONF_HEAT_PUMP_ID): cv.use_id(VaillantHeatPump),
            cv.Optional(CONF_REGISTER): cv.one_of(*BINARY_REGISTERS, lower=True),
            cv.Optional(CONF_B51A_REGISTER): cv.one_of(*B51A_BINARY_REGISTERS, lower=True),
            cv.Optional("idx"): cv.int_range(min=0, max=255),
            cv.Optional(CONF_TARGET_ADDRESS): vrc720.validate_target_address,
        }
    )
    .prepend_extra(_inject_defaults)
)


def _validate_one_selector(config):
    if (CONF_REGISTER in config) == (CONF_B51A_REGISTER in config):
        raise cv.Invalid("Specify exactly one of 'register' or 'b51a_register'")
    return config


CONFIG_SCHEMA = cv.All(_PLATFORM_SCHEMA, _validate_one_selector)


async def to_code(config: ConfigType) -> None:
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    parent = await cg.get_variable(config[CONF_HEAT_PUMP_ID])
    cg.add(var.set_parent(parent))

    if CONF_B51A_REGISTER in config:
        name = config[CONF_B51A_REGISTER]
        subgroup, reg, idx, _ = B51A_BINARY_REGISTERS[name]
        idx = config.get("idx", idx)
        cg.add(
            var.set_b51a_register(
                idx, subgroup, reg, cg.RawExpression("esphome::vaillant::ValueCodec::U8"), 1.0
            )
        )
    else:
        name = config[CONF_REGISTER]
        reg, type_, _ = BINARY_REGISTERS[name]
        cg.add(
            var.set_b509_register(
                reg, type_, cg.RawExpression("esphome::vaillant::B509Decode::AUTO")
            )
        )

    target = config.get(CONF_TARGET_ADDRESS, REGISTER_TARGETS.get(name, 0))
    if target:
        cg.add(var.set_target_address(target))

    await binary_sensor.register_binary_sensor(var, config)
