# SPDX-License-Identifier: MIT

# Aircon IR protocol encoders (no UI). Used by IR Discovery and Remote Suite
# in poom_app_pack (menu_ir_aircon.c).
idf_component_register(
    SRCS "ir_aircon.c"
    INCLUDE_DIRS "include"
    REQUIRES ir
)
