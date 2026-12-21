<h1 align="center">ESPHome eBUS</h1>

<p align="center">
    Open eBUS implementation to control heating systems
</p>

ESPHome external components that implement the Vaillant eBUS protocol (extensions), _primarly_ to control
and monitor a **VRC 720** system regulator. The target hardware is the
[eBUS Adapter Shield C6](https://adapter.ebusd.eu/v5-c6/index.en) (ESP32-C6),
replacing its closed-source firmware with an ESPHome-based one.

Included components:

| Component | Purpose |
|---|---|
| `ebus` | eBUS transport hub: UART framing, bus arbitration, request queue, passive monitoring, status LED |
| `vaillant_vrc720` | VRC 720 device model: register catalog, discovery, polling, writable entities, climate entities |
| `vaillant_energy` | B516 energy statistics: cumulative kWh counters and current electrical power |
| `vaillant_heatpump` | Heat pump (HMU) and hydraulic tower (VWZ): read-only B509, B51A, B511, B503 selectors |

_Requires ESPHome >= 2026.11.0._

## Hardware

The [eBUS Adapter Shield C6](https://adapter.ebusd.eu/v5-c6/index.en.html#io)
hardwires its eBUS transceiver to **GPIO15 (TX)** and **GPIO14 (RX)**. The
shield's front-end inverts the signal once and regenerates it without the
parity bit, so the UART must run **2400 baud, 8N1, with both pins inverted**
(see the quick start below). The `ebus` component validates the UART settings
at config time.

The shield also carries a single addressable RGB LED on **GPIO23** that the
`ebus` hub can drive as a bus status indicator, and supports wired Ethernet
via a USR-ES1 module (W5500).

## Quick start

```yaml
esphome:
  name: vrc720-ebus-adapter

esp32:
  board: esp32-c6-devkitm-1  # ESP32-C6-MINI-1 module, 4 MB flash
  variant: esp32c6
  framework:
    type: esp-idf

external_components:
  - source:
      type: local
      path: esphome/components
    components: [ebus, vaillant_vrc720, vaillant_energy]

logger:
api:
ota:
  - platform: esphome

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password

uart:
  - id: ebus_uart
    tx_pin:
      number: GPIO15   # eBUS TX (hardwired on the shield)
      inverted: true   # the shield's front-end inverts the signal
    rx_pin:
      number: GPIO14   # eBUS RX (hardwired on the shield)
      inverted: true
    baud_rate: 2400
    data_bits: 8
    parity: NONE
    stop_bits: 1

ebus:
  id: ebus_hub
  uart_id: ebus_uart
  address: 0x31        # initiator address; both nibbles must be in {0,1,3,7,F}

vaillant_vrc720:
  id: vrc720
  ebus_id: ebus_hub
  address: 0x15        # VRC 720 slave address
  update_interval: 30s

vaillant_energy:
  id: energy
  ebus_id: ebus_hub
  address: 0x15

sensor:
  - platform: vaillant_vrc720
    register: outdoor_temperature
  - platform: vaillant_vrc720
    register: zone_room_temperature
    zone: 0            # heating zone 1 (YAML zones are 0-based)
  - platform: vaillant_energy
    statistics:
      source: electrical
      usage: heating
      period: total    # cumulative kWh, ready for the HA energy dashboard

number:
  - platform: vaillant_vrc720
    register: dhw_temperature_setpoint

climate:
  - platform: vaillant_vrc720
    zone: 0            # room climate for zone 1
  - platform: vaillant_vrc720
    dhw: true          # domestic hot water as a climate entity
```

See `examples/esp32-c6-vrc720.yaml` for a full configuration covering all
entity platforms, the status LED and the Ethernet wiring. The example is a
template: it pulls credentials via `!secret`. Copy it to `config/` (excluded
from Git) and create `config/secrets.yaml` next to it:

```yaml
wifi_ssid: "..."
wifi_password: "..."
```

## Home Assistant sub-devices

ESPHome can expose entities grouped as separate devices in Home Assistant,
with the adapter acting as the hub. Declare the devices under `esphome:` and
point entities at them with `device_id:`. Group them by the physical eBUS node
the value came from — one device per node we talk to. Each node is a separate
physical device reached through the adapter, so every entry needs
`relation: via` (required from ESPHome 2026.11 on):

```yaml
esphome:
  name: vrc720-ebus-adapter
  devices:
    - id: system_regulator   # eBUS 0x15, VRC 720
      name: "System Regulator"
      relation: via
    - id: heat_pump          # eBUS 0x08, aroTHERM plus
      name: "Heat Pump"
      relation: via
    - id: hydraulic_tower    # eBUS 0x76, uniTOWER plus
      name: "Hydraulic Tower"
      relation: via

sensor:
  - platform: vaillant_vrc720
    register: outdoor_temperature
    device_id: system_regulator
  - platform: vaillant_heatpump
    register: flow_temperature
    device_id: heat_pump
  - platform: vaillant_heatpump
    register: tower_water_flow_rate
    device_id: hydraulic_tower
  - platform: vaillant_energy
    power: true
    address: 0x08
    device_id: heat_pump
```

Every entity then sits on the node it came from: B524 from the regulator, B509
and B51A selectors plus the B516 queries from the heat pump, and the handful of
selectors the heat pump answers with zero or not at all — together with the
tower's own energy counters — from the hydraulic tower.

Remote controls (VR 92 etc.) read via the regulator's OP=0x06 device slots can
be exposed as their own sub-devices the same way — see
`examples/esp32-c6-vrc720.yaml`. Entities without a `device_id:` stay on the
adapter device itself. Sub-device metadata is limited to name and area; on-bus
firmware and serial numbers stay regular entities. Requires a recent Home
Assistant version.

## Flashing the adapter

The adapter ships with the closed-source eBUS firmware. Replacing it is a
one-time USB flash; all later updates go over the air. See the official
[flashing guide](https://adapter.ebusd.eu/v5-c6/firmware.en.html) for the
hardware procedure — bootloader mode is entered by keeping the adapter's
button pressed while connecting USB.

```bash
# recommended: back up the original firmware first (4 MB)
esptool.py --chip esp32c6 --port /dev/cu.usbmodemXXXX read_flash 0 0x400000 ebus-adapter-backup.bin

# one-time flash over USB (bootloader mode)
esphome upload config/esp32-c6-vrc720.yaml --device /dev/cu.usbmodemXXXX

# all later updates go over the air
esphome upload config/esp32-c6-vrc720.yaml
```

## The `ebus` hub

```yaml
ebus:
  id: ebus_hub
  uart_id: ebus_uart    # required
  address: 0x31         # optional, default 0x31
  listen_only: false    # optional, never transmit, only passively decode
  arbitration_delay: 200  # optional, microseconds to yield after bus-free (0-620)
  status_led: my_status_led  # optional, RGB light entity driven as bus indicator
```

The hub is a `uart` device and a polling-free `Component`. It queues requests
from the device components and runs them as eBUS master transactions:
per-byte echo verification, ACK/NAK handshake with the documented retry rules,
arbitration against competing masters (with lockout and retry), and
CRC-checked response reception. While idle it passively decodes all traffic
from other bus nodes, which the device components use to update entities even
when they are not polling themselves.

- **`listen_only`** — bring-up/debug mode: the hub never transmits. Entities
  still update from traffic that other bus nodes read from the target device.
- **`arbitration_delay`** — microseconds to wait after the bus becomes free
  before starting a telegram. Yielding the start of the bus-free phase lets
  competing initiators win cleanly instead of colliding; 200 µs (the default)
  reduced our retry rate from ~30% to ~3% on a busy bus.
- **`status_led`** — any RGB light entity (the shield's LED on GPIO23 works
  well): green = bus traffic seen recently, red = bus silent, blue =
  listen-only mode.

The hub also keeps a table of passively observed bus participants: every
telegram another node sends is decoded and its source and destination are
recorded (address, master/slave, frame count, last seen). New participants are
logged (`bus participant: 0x08 (master)`) and the table is dumped at boot —
useful to verify that the devices referenced in your YAML are actually on the
bus.

Wire-level framing, escaping, CRC and all timing constants follow the official
eBUS signal specification; see the
[protocol overview](https://github.com/Project-Helianthus/helianthus-docs-ebus/blob/main/protocols/ebus-services/ebus-overview.md)
for details. Transaction statistics are dumped at boot and available via
getters.

## The `vaillant_vrc720` component

```yaml
vaillant_vrc720:
  id: vrc720
  ebus_id: ebus_hub     # required
  address: 0x15         # optional, default 0x15 (VRC 720)
  update_interval: 30s  # optional, default 30s
  passive_freshness: 25s    # optional, reuse values other masters read (0s = off)
  instance_gates: true      # optional, skip confirmed-inactive instances
  discover_device_slots: true  # optional, probe OP=0x06 device slots
```

On setup the component identifies the device, reads the system information
registers and discovers the topology (DHW circuit, heating circuits, zones),
logging what it finds. Each poll cycle it reads every subscribed register once
and dispatches the decoded value to all matching entities. It also decodes
register replies that other bus nodes read from the device, so entities update
from passively observed traffic too.

- **`instance_gates`** — instances that discovery confirmed inactive (circuit
  type 0, unbound zone, disabled DHW) are not polled; unanswered probes stay
  unknown and keep being polled.
- **`discover_device_slots`** — subscribed OP=0x06 device registers (remote
  regulators, thermostats, VR71 modules) are probed once at startup via the
  universal `device_connected` register; slots that answer with the
  empty-slot default are not polled afterwards and are re-probed every 10th
  poll cycle.

### Register catalog

All 133 registers are defined in a single source of truth,
`esphome/components/vaillant_vrc720/registers.py`, transcribed from the
unofficial spec. The Python platform schemas validate your YAML against this
catalog, so a typo in `register:` is a config error, not a runtime surprise.

Entities are created per platform with just a register name:

```yaml
sensor:
  - platform: vaillant_vrc720
    register: flow_temperature
```

| Platform | Registers | Notes |
|---|---|---|
| `sensor` | 65 | unit, device class, accuracy, icon, state class defaulted from the catalog |
| `binary_sensor` | 19 | device classes like `problem`, `running`, `connectivity` |
| `text_sensor` | 6 | date, time, version, name strings |
| `number` | 26 | writable setpoints; min/max/step defaulted from the catalog, overridable |
| `select` | 9 | writable operating modes; options defaulted from the catalog |
| `button` | 8 | one-shot commands (e.g. one-time DHW load, holiday abort) |
| `climate` | — | composed entities, see below |

Names are derived from the register (`dhw_temperature_setpoint` →
"DHW Temperature Setpoint"); override with the usual `name:`. Entity
categories (config/diagnostic), icons and device classes are defaulted from
the catalog as well.

Registers that exist once per heating circuit, zone, or remote device take an
instance key: `circuit: 0..9`, `zone: 0..10` (both 0-based) or `device: 1..8`.
The schema cross-validates the register against the instance keys.

### Climate entities

The `climate` platform composes several registers into one Home Assistant
climate entity:

```yaml
climate:
  - platform: vaillant_vrc720
    zone: 0                   # room climate: current/target temperature, humidity,
    quick_veto_duration: 3    # operating mode, quick veto as BOOST preset
  - platform: vaillant_vrc720
    dhw: true                 # DHW: temperatures, mode, one-time load as BOOST preset
```

Zone entities support OFF/AUTO/HEAT modes, target temperature, and the quick
veto (BOOST preset, with a configurable duration in hours). The DHW entity
additionally reports the loading action and maps the one-time tank load to the
BOOST preset. Unsupported presets are not offered.

### Writing to the regulator

`number`, `select`, `button` and `climate` entities send B524 write telegrams.
After a successful write the register is re-read so entities refresh from the
device. The exercised write paths (operating modes, setpoints, one-time DHW
load, quick veto) have been verified against a physical VRC 720 on a live bus;
the remaining write templates follow the documented spec and are marked
candidate there.

## The `vaillant_heatpump` component

```yaml
vaillant_heatpump:
  id: heat_pump_registers
  ebus_id: ebus_hub     # required
  address: 0x08         # optional, default 0x08 (HMU)
  update_interval: 60s  # optional, default 60s
  passive_freshness: 25s    # optional, reuse values other masters read (0s = off)
```

Read-only access to the heat pump management unit. Queries are spread evenly
across the update interval, and entities that read the same telegram share
one query (the six fields of the B511 status record cost one bus transaction
per cycle). Each entity picks its value with exactly one selector key:

| Key | Service | Request → reply |
|---|---|---|
| `register` | B509 | `54 02 00 <REG> <TYPE>` → `02 01 <REG> <TYPE> <value>` |
| `b51a_register` | B51A | `05 <IDX> <GROUP> <REG>` → `<IDX> 08 <CLASS> <value>` (`<IDX> 01` = no value) |
| `record_register` | B511 / B503 | fixed-layout records, one field per entity |
| `bus_register` | B510 / B521 | fields of telegrams other masters exchange; decoded passively, never sent |

```yaml
sensor:
  - platform: vaillant_heatpump
    register: flow_temperature            # B509 FC 08
  - platform: vaillant_heatpump
    b51a_register: source_inlet_temperature   # brine inlet (ground-source units)
  - platform: vaillant_heatpump
    record_register: compressor_runtime_heating   # B511 18 01
binary_sensor:
  - platform: vaillant_heatpump
    register: defrost_active
text_sensor:
  - platform: vaillant_heatpump
    record_register: state                # B511 07: ready/heating/cooling/dhw/error
  - platform: vaillant_heatpump
    record_register: current_errors       # B503 00 01, e.g. "70, 22"
```

`address:` overrides the target per entity (a few registers are answered by
the tower at 0x76 and default there), `idx:` overrides the B51A IDX byte.

### Passive monitoring

Like `vaillant_vrc720`, the component decodes replies that other masters read
from its targets: when the regulator (0x10) or the myVaillant gateway (0xF1)
reads a B509 register, a B51A value or a B511 record that an entity
subscribes to, the reply updates every matching entity. A query that was
answered passively within `passive_freshness` is not polled again, which
keeps the extra bus load low. With the hub in `listen_only` mode this is the
only source of values, so choose selectors the other masters actually read
(the hub's frame log shows them).

`bus_register` entities read fields of telegrams that are exchanged between
other nodes and are never polled — transmitting them would interfere with
the system:

| Selector | Telegram | Field |
|---|---|---|
| `setmode_heating_mode` (text) | B510 `00` SetMode, regulator → HMU | requested mode: auto/off/heat/water |
| `setmode_flow_temperature_setpoint` | B510 `00` | requested flow temperature |
| `setmode_dhw_temperature_setpoint` | B510 `00` | requested DHW temperature |
| `omu_requested_state` (text) | B521 `00` OMUControl, HMU (0x03) → outdoor unit (0xE0) | state the HMU requests |
| `omu_state`, `omu_last_state` (text) | B521 `00` reply | current and previous outdoor unit state |
| `omu_brine_outlet_temperature` | B521 `00` reply | brine outlet temperature |
| `omu_air_inlet_temperature` | B521 `00` reply | air inlet temperature |
| `omu_fan_speed`, `omu_fan_power` | B521 `00` reply | fan speed (rpm) and power (%) |

The B521 layout follows ebusd's `e0.omu` (`id_sw >= 131`) without its extra
divider of 16 on the temperatures, which yields implausible values on a
real unit. `address:` on a `record_register` selects another target, e.g.
the B511 `01` status record the regulator reads from the tower at 0x76:

```yaml
sensor:
  - platform: vaillant_heatpump
    bus_register: omu_fan_speed
  - platform: vaillant_heatpump
    record_register: status_return_temperature
    address: 0x76
    name: Tower Return Temperature
text_sensor:
  - platform: vaillant_heatpump
    bus_register: setmode_heating_mode
```

The catalog lives in `esphome/components/vaillant_heatpump/registers.py`. Next
to the selectors the myVaillant gateway polls, it carries every read-only HMU
message of the [ebusd configuration](https://github.com/john30/ebusd-configuration)
(`src/vaillant/08.hmu.tsp`, `08.hmu.HW5103.tsp`, decoded with the ebusd data
types):

- **B509 run statistics** (`B8`…`DA 0B`): operating hours of the HMU, heating
  and DHW mode, compressor, building pump and fans, plus start and switch
  counts.
- **B51A statistics:** environmental yield today / month / total for heating,
  DHW and cooling, COP cooling, compressor utilization and block time, target
  and current flow temperature, air intake temperature, EEV steps, the
  four-way valve switching count, and for ground-source units (flexoTHERM,
  flexoCOMPACT) the source (brine) inlet and outlet temperatures and the
  building and source circuit pressures.
- **B51A configuration values** (read only): heat curve, summer switch-off
  temperature, bivalence points, min/max flow temperature, hystereses, DHW
  target temperature and mode, heating/DHW mode enabled, immersion heater
  enabled. ebusd sends these as six-byte `05 FF 34 <IDX> <GROUP> <REG>`; this
  component reads them in the four-byte `05 <IDX> <GROUP> <REG>` form every
  other B51A selector uses. They are unverified on the wire: if a unit does
  not answer, try `idx: 0xFF`.
- **B511 records:** heat pump state (`07`), the status record (`01`: flow,
  return, outdoor, DHW and storage temperature, pump state) and the
  compressor runtime/starts in heating and DHW mode (`18 01`, `18 02`).
- **B503 current errors** (`00 01`).

Messages that only answer after a write (the B514 sensor/actuator test menu,
the B503 `00 03` live monitor) are deliberately left out: enabling them puts
the unit into test mode. Which messages a unit answers depends on its hardware
and software generation; a selector the unit does not serve stays "unknown".

## The `vaillant_energy` component

```yaml
vaillant_energy:
  id: energy
  ebus_id: ebus_hub     # required
  address: 0x15         # optional, default 0x15 (the regulator)
  time_id: my_time      # optional, time source for "daily" statistics windows
  update_interval: 60s  # optional, default 60s
```

Polls the Vaillant B516 energy statistics service and publishes the values as
Home Assistant energy sensors:

```yaml
sensor:
  # Cumulative counters (watt-hours on the wire, published in kWh,
  # state_class: total_increasing — ready for the HA energy dashboard).
  - platform: vaillant_energy
    statistics:
      source: electrical     # solar | environmental | electrical | fuel
      usage: heating        # sum | heating | dhw | cooling
      period: total         # total | daily
  # "daily" windows query the packed date of the time source (or an explicit
  # `date:`); they depend on the regulator's own clock being correct.
  - platform: vaillant_energy
    statistics:
      source: electrical
      usage: heating
      period: daily
  # Candidate "current electrical power" sub-ID, queried at a different
  # address (e.g. the heat pump at 0x08); published in W if it answers.
  - platform: vaillant_energy
    power: true
    address: 0x08
```

The `total` counters are all-time values that ignore the date field, so they
stay correct regardless of the regulator's clock. The `daily` windows need the
regulator's own day accounting to match, and the candidate power sub-ID is
unconfirmed on the wire — if the target never answers, the sensor stays
unknown and the query is retried each cycle.

The component also decodes B516 replies that other masters read, so the
sensors update in `listen_only` mode too. The myVaillant gateway reads the
totals from the heat pump (0x08), not from the regulator, about once an hour,
and sends a bitfield source byte (`0x42` environmental, `0x83` electrical,
`0x84` fuel). A passive reply only matches a sensor with the same target and the
same source byte, so configure those sensors with `source_byte`:

```yaml
vaillant_energy:
  id: energy
  ebus_id: ebus_hub
  address: 0x08         # where the gateway reads the totals
sensor:
  - platform: vaillant_energy
    name: Electrical Heating Total
    statistics:
      source_byte: 0x83
      usage: heating
      period: total
```

## Development

```
# unit tests (frame, B524, B516, B509 and value codecs; host-compiled, no ESPHome needed)
bash tests/unit/run_tests.sh

# config validation (the host test config is self-contained; the device
# template needs a secrets.yaml next to it — see Quick start)
esphome config examples/host-vrc720-test.yaml

# host integration test: runs the compiled host binary against a PTY-based
# eBUS simulator (tests/host_test.py) and asserts telegrams, ACKs, NAK retry,
# writes, and published entity states
esphome compile examples/host-vrc720-test.yaml
uv run python tests/host_test.py

# heat-pump host test: B509/B51A/B511/B503 decoding and query sharing
esphome compile examples/host-heatpump-test.yaml
uv run python tests/host_heatpump_test.py

# passive test: listen-only hub, values only from foreign B509/B51A/B511/
# B510/B521 (vaillant_heatpump) and B516 (vaillant_energy) exchanges, and the
# hub must stay silent
esphome compile examples/host-heatpump-passive-test.yaml
uv run python tests/host_heatpump_passive_test.py

# target firmware (config/ holds your device config + secrets.yaml)
esphome compile config/esp32-c6-vrc720.yaml
esphome upload config/esp32-c6-vrc720.yaml
```

## References

- Unofficial eBUS/Vaillant spec (primary reference — wire-level protocol,
  standard services and all Vaillant register definitions):
  <https://github.com/Project-Helianthus/helianthus-docs-ebus>
  (`protocols/ebus-services/`, `protocols/vaillant/`)
- ebusd message definitions (heat pump HMU/VWZ):
  <https://github.com/john30/ebusd-configuration>
- eBUS Adapter Shield C6: <https://adapter.ebusd.eu/v5-c6/index.en>

## Disclaimer

This is an unofficial implementation and in no way affiliated with Vaillant GmbH.
