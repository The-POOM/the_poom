# poom_ir_aircon

Stateful air conditioner IR encoders. An aircon remote sends its whole state
(power, mode, temperature, fan and airflow) in every frame, so this component
builds each frame from an `ir_aircon_state_t` into an `ir_raw_signal_t` for
the `ir` driver to send.

It has no UI: the aircon screens live in `poom_app_pack`
(`menu_ir_aircon.c`, used by IR Discovery and Remote Suite).
