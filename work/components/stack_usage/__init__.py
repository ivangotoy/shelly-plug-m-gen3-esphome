"""stack_usage: the project sources (the generated src component: main.cpp with plug_ext.h, the local components and
ESPHome's own sources) are compiled with -fstack-usage, so GCC writes one .su file per translation unit next to its
object file (function, frame bytes, static/dynamic/bounded); the option is a report only.
scripts/build.sh reads them after the compile (tests/stack_report.py). A native ESP-IDF build passes only -D, -W and
-Wl, flags of esphome->build_flags, so the option is set on the src component's CMake target here.
"""

import esphome.config_validation as cv
from esphome.components.esp32 import add_src_cmake

DEPENDENCIES = ["esp32"]

CONFIG_SCHEMA = cv.Schema({})


async def to_code(config):
    add_src_cmake("target_compile_options(${COMPONENT_LIB} PRIVATE -fstack-usage)")
