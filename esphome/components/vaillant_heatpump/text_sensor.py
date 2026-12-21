import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import CONF_ICON, CONF_ID, CONF_NAME
from esphome.types import ConfigType

import esphome.components.vaillant_vrc720 as vrc720
from . import CONF_HEAT_PUMP_ID, VaillantHeatPump, vaillant_ns
from .registers import (
    B51A_ENUM_REGISTERS,
    BUS_TEXT_REGISTERS,
    BYTE_REGISTERS,
    CONF_REGISTER,
    ENUM_REGISTERS,
    ERROR_LIST,
    RECORD_TEXT_REGISTERS,
    REGISTER_TARGETS,
)

DEPENDENCIES = ["vaillant_heatpump"]

CONF_TARGET_ADDRESS = "address"
CONF_B51A_REGISTER = "b51a_register"
CONF_RECORD_REGISTER = "record_register"
CONF_BUS_REGISTER = "bus_register"
SELECTOR_KEYS = (CONF_REGISTER, CONF_B51A_REGISTER, CONF_RECORD_REGISTER, CONF_BUS_REGISTER)

# Keys of the `decode` column in ENUM_REGISTERS -> B509Decode enum members.
B509_DECODES = {"auto": "AUTO", "u8": "U8", "u16": "U16"}

HeatPumpTextSensor = vaillant_ns.class_(
    "HeatPumpTextSensor", text_sensor.TextSensor, cg.Component
)


def _codec(codec):
    return cg.RawExpression(f"esphome::vaillant::ValueCodec::{codec.upper()}")


def _inject_defaults(config):
    """Name and icon come from the register table."""
    if CONF_B51A_REGISTER in config:
        entry = B51A_ENUM_REGISTERS[config[CONF_B51A_REGISTER]]
        config.setdefault(CONF_NAME, entry[4])
        config.setdefault(CONF_ICON, entry[6])
        return config
    if CONF_RECORD_REGISTER in config:
        entry = RECORD_TEXT_REGISTERS[config[CONF_RECORD_REGISTER]]
        config.setdefault(CONF_NAME, entry[4])
        config.setdefault(CONF_ICON, entry[6])
        return config
    if CONF_BUS_REGISTER in config:
        entry = BUS_TEXT_REGISTERS[config[CONF_BUS_REGISTER]]
        config.setdefault(CONF_NAME, entry[7])
        config.setdefault(CONF_ICON, entry[9])
        return config
    if CONF_REGISTER not in config:
        return config  # _validate_one_selector reports the missing key
    name = config[CONF_REGISTER]
    if name in ENUM_REGISTERS:
        config.setdefault(CONF_NAME, ENUM_REGISTERS[name][3])
        config.setdefault(CONF_ICON, ENUM_REGISTERS[name][5])
    else:
        config.setdefault(CONF_NAME, BYTE_REGISTERS[name][3])
        config.setdefault(CONF_ICON, "mdi:help-circle-outline")
    return config


_PLATFORM_SCHEMA = (
    text_sensor.text_sensor_schema(HeatPumpTextSensor)
    .extend(
        {
            cv.GenerateID(CONF_HEAT_PUMP_ID): cv.use_id(VaillantHeatPump),
            cv.Optional(CONF_REGISTER): cv.one_of(
                *BYTE_REGISTERS, *ENUM_REGISTERS, lower=True
            ),
            cv.Optional(CONF_B51A_REGISTER): cv.one_of(*B51A_ENUM_REGISTERS, lower=True),
            cv.Optional(CONF_RECORD_REGISTER): cv.one_of(*RECORD_TEXT_REGISTERS, lower=True),
            cv.Optional(CONF_BUS_REGISTER): cv.one_of(*BUS_TEXT_REGISTERS, lower=True),
            cv.Optional("idx"): cv.int_range(min=0, max=255),
            cv.Optional(CONF_TARGET_ADDRESS): vrc720.validate_target_address,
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


def _add_enum_labels(var, labels):
    for code, label in sorted(labels.items()):
        cg.add(var.add_enum_label(code, label))
    cg.add(var.set_enum(True))


async def to_code(config: ConfigType) -> None:
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    parent = await cg.get_variable(config[CONF_HEAT_PUMP_ID])
    cg.add(var.set_parent(parent))

    if CONF_B51A_REGISTER in config:
        name = config[CONF_B51A_REGISTER]
        subgroup, reg, idx, codec, _, labels, _ = B51A_ENUM_REGISTERS[name]
        idx = config.get("idx", idx)
        cg.add(var.set_b51a_register(idx, subgroup, reg, _codec(codec), 1.0))
        _add_enum_labels(var, labels)
    elif CONF_BUS_REGISTER in config:
        name = config[CONF_BUS_REGISTER]
        source, bus_target, sb, prefix, from_request, offset, codec, _, labels, _ = BUS_TEXT_REGISTERS[name]
        prefix_expr = cg.RawExpression(
            "std::vector<uint8_t>{" + ", ".join(f"0x{b:02X}" for b in prefix) + "}"
        )
        cg.add(var.set_bus_field(source, sb, prefix_expr, from_request, offset, _codec(codec), 1.0))
        _add_enum_labels(var, labels)
        cg.add(var.set_target_address(config.get(CONF_TARGET_ADDRESS, bus_target)))
        await text_sensor.register_text_sensor(var, config)
        return
    elif CONF_RECORD_REGISTER in config:
        name = config[CONF_RECORD_REGISTER]
        sb, request, offset, codec, _, labels, _ = RECORD_TEXT_REGISTERS[name]
        request_expr = cg.RawExpression(
            "std::vector<uint8_t>{" + ", ".join(f"0x{b:02X}" for b in request) + "}"
        )
        cg.add(var.set_record_field(sb, request_expr, offset, _codec(codec), 1.0))
        if labels == ERROR_LIST:
            cg.add(var.set_error_list(True))
        else:
            _add_enum_labels(var, labels)
    else:
        name = config[CONF_REGISTER]
        if name in ENUM_REGISTERS:
            reg, type_, decode, _, labels, _ = ENUM_REGISTERS[name]
            cg.add(
                var.set_b509_register(
                    reg,
                    type_,
                    cg.RawExpression(f"esphome::vaillant::B509Decode::{B509_DECODES[decode]}"),
                )
            )
            _add_enum_labels(var, labels)
        else:
            reg, type_, _, _ = BYTE_REGISTERS[name]
            cg.add(
                var.set_b509_register(
                    reg, type_, cg.RawExpression("esphome::vaillant::B509Decode::AUTO")
                )
            )

    target = config.get(CONF_TARGET_ADDRESS, REGISTER_TARGETS.get(name, 0))
    if target:
        cg.add(var.set_target_address(target))

    await text_sensor.register_text_sensor(var, config)
