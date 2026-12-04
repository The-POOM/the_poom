idf_component_register(
    SRCS "poom_lp_exit_watcher.c"
    INCLUDE_DIRS "include"
    REQUIRES ulp # public: the LP build takes its include paths from this component
    PRIV_REQUIRES board esp_hal_wdt esp_hw_support heap soc
)

# LP-core program, embedded as _binary_poom_lp_exit_watcher_bin_*.
set(ulp_app_name poom_lp_exit_watcher)
set(ulp_sources "ulp/poom_lp_exit_watcher_main.c" "ulp/poom_lp_exit_watcher_loop.S")
set(ulp_exp_dep_srcs "poom_lp_exit_watcher.c")
ulp_embed_binary(${ulp_app_name} "${ulp_sources}" "${ulp_exp_dep_srcs}")
