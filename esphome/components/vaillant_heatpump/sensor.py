import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import (
    CONF_ACCURACY_DECIMALS,
    CONF_DEVICE_CLASS,
    CONF_ICON,
    CONF_ID,
    CONF_NAME,
    CONF_STATE_CLASS,
    CONF_UNIT_OF_MEASUREMENT,
)
from esphome.types import ConfigType

from . import CONF_HEAT_PUMP_ID, HeatPumpSensor, VaillantHeatPump, vaillant_ns
from .registers import (
    U16_REGISTERS,
    B51A_ICONS,
    B51A_REGISTERS,
    BUS_ICONS,
    BUS_REGISTERS,
    CONF_REGISTER,
    ICONS,
    RECORD_ICONS,
    RECORD_REGISTERS,
    REGISTERS,
    REGISTER_TARGETS,
    icon_for,
    state_class_for,
)
from esphome.components.vaillant_vrc720 import validate_target_address

DEPENDENCIES = ["vaillant_heatpump"]

CONF_TARGET_ADDRESS = "address"
CONF_B51A_REGISTER = "b51a_register"
CONF_RECORD_REGISTER = "record_register"
CONF_BUS_REGISTER = "bus_register"
SELECTOR_KEYS = (CONF_REGISTER, CONF_B51A_REGISTER, CONF_RECORD_REGISTER, CONF_BUS_REGISTER)

UNKNOWN_ICON = "mdi:help-circle-outline"
TEMPERATURE_ICON = "mdi:thermometer"


def _apply_presentation(config, name, label, device_class, unit, accuracy, default_icon):
    """Name, unit, device class, accuracy, icon and state class defaults."""
    config.setdefault(CONF_NAME, label)
    config.setdefault(CONF_ACCURACY_DECIMALS, accuracy)
    config.setdefault(CONF_ICON, icon_for(label, default_icon))
    if unit is not None:
        config.setdefault(CONF_UNIT_OF_MEASUREMENT, unit)
    if device_class is not None:
        config.setdefault(CONF_DEVICE_CLASS, device_class)
    # Every numeric register needs a state_class, otherwise Home Assistant
    # keeps it out of long-term statistics. Run it through the schema
    # validator: prepend_extra runs after the platform schema, so a plain
    # string would reach codegen unconverted and fail to compile against
    # sensor::StateClass.
    config.setdefault(
        CONF_STATE_CLASS, sensor.validate_state_class(state_class_for(name, label, unit))
    )
    return config


def _inject_defaults(config):
    """Name, unit, device class and accuracy come from the register tables."""
    if CONF_B51A_REGISTER in config:
        name = config[CONF_B51A_REGISTER]
        _, _, _, _, _, label, device_class, unit, accuracy = B51A_REGISTERS[name]
        return _apply_presentation(
            config, name, label, device_class, unit, accuracy, B51A_ICONS.get(name, UNKNOWN_ICON)
        )
    if CONF_BUS_REGISTER in config:
        name = config[CONF_BUS_REGISTER]
        label, device_class, unit, accuracy = BUS_REGISTERS[name][8:12]
        default_icon = BUS_ICONS.get(
            name, TEMPERATURE_ICON if device_class == "temperature" else UNKNOWN_ICON
        )
        return _apply_presentation(config, name, label, device_class, unit, accuracy, default_icon)
    if CONF_RECORD_REGISTER in config:
        name = config[CONF_RECORD_REGISTER]
        _, _, _, _, _, label, device_class, unit, accuracy = RECORD_REGISTERS[name]
        default_icon = RECORD_ICONS.get(
            name, TEMPERATURE_ICON if device_class == "temperature" else UNKNOWN_ICON
        )
        return _apply_presentation(config, name, label, device_class, unit, accuracy, default_icon)
    if CONF_REGISTER not in config:
        return config  # _validate_one_selector reports the missing key
    name = config[CONF_REGISTER]
    _, _, _, label, device_class, unit, accuracy = REGISTERS[name]
    default_icon = ICONS.get(name)
    if default_icon is None:
        default_icon = UNKNOWN_ICON if name.startswith("unknown_") else TEMPERATURE_ICON
    return _apply_presentation(config, name, label, device_class, unit, accuracy, default_icon)


_PLATFORM_SCHEMA = (
    sensor.sensor_schema(HeatPumpSensor)
    .extend(
        {
            cv.GenerateID(CONF_HEAT_PUMP_ID): cv.use_id(VaillantHeatPump),
            cv.Optional(CONF_REGISTER): cv.one_of(*REGISTERS, lower=True),
            cv.Optional(CONF_B51A_REGISTER): cv.one_of(*B51A_REGISTERS, lower=True),
            cv.Optional(CONF_RECORD_REGISTER): cv.one_of(*RECORD_REGISTERS, lower=True),
            cv.Optional(CONF_BUS_REGISTER): cv.one_of(*BUS_REGISTERS, lower=True),
            cv.Optional("idx"): cv.int_range(min=0, max=255),
            cv.Optional(CONF_TARGET_ADDRESS): validate_target_address,
        }
    )
    .prepend_extra(_inject_defaults)
)

def _validate_one_selector(config):
    if sum(key in config for key in SELECTOR_KEYS) != 1:
        raise cv.Invalid(
            "Specify exactly one of 'register', 'b51a_register', 'record_register' or "
            "'bus_register'"
        )
    return config


CONFIG_SCHEMA = cv.All(_PLATFORM_SCHEMA, _validate_one_selector)


async def to_code(config: ConfigType) -> None:
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    parent = await cg.get_variable(config[CONF_HEAT_PUMP_ID])
    cg.add(var.set_parent(parent))

    if CONF_B51A_REGISTER in config:
        name = config[CONF_B51A_REGISTER]
        subgroup, reg, idx, codec, scale, _, _, _, _ = B51A_REGISTERS[name]
        idx = config.get("idx", idx)
        codec_expr = cg.RawExpression(f"esphome::vaillant::B51ACodec::{codec.upper()}")
        cg.add(var.set_b51a_register(idx, subgroup, reg, codec_expr, scale))
    elif CONF_BUS_REGISTER in config:
        name = config[CONF_BUS_REGISTER]
        source, bus_target, sb, prefix, from_request, offset, codec, scale = BUS_REGISTERS[name][:8]
        cg.add(
            var.set_bus_field(
                source,
                sb,
                cg.RawExpression(
                    "std::vector<uint8_t>{" + ", ".join(f"0x{b:02X}" for b in prefix) + "}"
                ),
                from_request,
                offset,
                cg.RawExpression(f"esphome::vaillant::ValueCodec::{codec.upper()}"),
                scale,
            )
        )
        # Bus records always watch their table target unless overridden.
        cg.add(var.set_target_address(config.get(CONF_TARGET_ADDRESS, bus_target)))
        await sensor.register_sensor(var, config)
        return
    elif CONF_RECORD_REGISTER in config:
        name = config[CONF_RECORD_REGISTER]
        sb, request, offset, codec, scale, _, _, _, _ = RECORD_REGISTERS[name]
        codec_expr = cg.RawExpression(f"esphome::vaillant::ValueCodec::{codec.upper()}")
        request_expr = cg.RawExpression(
            "std::vector<uint8_t>{" + ", ".join(f"0x{b:02X}" for b in request) + "}"
        )
        cg.add(var.set_record_field(sb, request_expr, offset, codec_expr, scale))
    else:
        name = config[CONF_REGISTER]
        reg, type_, _, _, _, _, _ = REGISTERS[name]
        decode = "U16" if name in U16_REGISTERS else "AUTO"
        cg.add(
            var.set_b509_register(
                reg, type_, cg.RawExpression(f"esphome::vaillant::B509Decode::{decode}")
            )
        )

    # A per-entity target address overrides the table default (the tower
    # reports a few registers that the heat pump itself answers with zero).
    target = config.get(CONF_TARGET_ADDRESS, REGISTER_TARGETS.get(name, 0))
    if target:
        cg.add(var.set_target_address(target))

    await sensor.register_sensor(var, config)
