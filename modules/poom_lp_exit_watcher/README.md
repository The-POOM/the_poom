# poom_lp_exit_watcher

`poom_lp_exit_watcher` lets the user quit an external game and return to the POOM menu by holding **LEFT + A + B** for **2 seconds**. The game needs no code for this: the watcher runs on the LP core of the ESP32-C5 or ESP32-C6, which keeps running while the game in `ota_1` owns the HP core.

## Purpose

- Give every game started from `ota_1` (GAME SLOT or Game Store) a way back to the menu without a power cycle.
- Work with prebuilt game binaries, so store games need no rebuild.

## Structure

```text
modules/poom_lp_exit_watcher/
├── CMakeLists.txt
├── README.md
├── include/
│   └── poom_lp_exit_watcher.h
├── poom_lp_exit_watcher.c          # HP side: load, start, stop
├── poom_lp_exit_watcher_layout.h   # LP RAM layout shared with the LP program
└── ulp/
    ├── poom_lp_exit_watcher_main.c # LP entry: relocates the loop
    └── poom_lp_exit_watcher_loop.S # LP watcher loop
```

## Public API

```c
esp_err_t poom_lp_exit_watcher_start(void);
bool poom_lp_exit_watcher_fired(void);
void poom_lp_exit_watcher_stop(void);
```

`poom_boot_policy` calls `poom_lp_exit_watcher_start()` in `poom_boot_policy_boot_game()`, right before the caller restarts into the game, and `poom_lp_exit_watcher_fired()` then `poom_lp_exit_watcher_stop()` at the start of `poom_boot_policy_apply_startup_policy()`.

## Runtime Behavior

1. The base app loads the LP program into the ULP-reserved start of LP RAM and starts the LP core.
2. The LP program copies a small register-only loop to the top of LP RAM (`0x50003E00`) and jumps there.
3. The base app restarts into the game. That is a CPU reset, which leaves the LP core running.
4. The game overwrites the start of LP RAM with its own heap, which the loop no longer needs. A heap hands out the top of LP RAM last.
5. Every 10 ms the loop reads the HP GPIO input register. When LEFT, A and B have been held for 2 s, it marks its status block as fired and arms the LP watchdog for a full chip reset.
6. The bootloader starts the base app in `ota_0` (the `poom_boot_policy` bootloader hook already selects it after a game boot).
7. The base app reads the fired mark (LP RAM keeps its contents across the reset), stops the watcher and opens THE GAMER menu.

```mermaid
flowchart TD
    A[poom_boot_policy_boot_game] --> B[poom_lp_exit_watcher_start]
    B --> C[LP core: copy loop to top of LP RAM]
    C --> D[esp_restart into ota_1 game]
    D --> E{LEFT+A+B held 2 s?}
    E -- No --> E
    E -- Yes --> F[LP watchdog: full chip reset]
    F --> G[Bootloader starts ota_0]
    G --> H[poom_lp_exit_watcher_fired + stop]
    H --> I[Menu opens THE GAMER]
```

## Configuration

- Combo and hold time: `POOM_LP_EXIT_WATCHER_COMBO_PINS` and `POOM_LP_EXIT_WATCHER_HOLD_MS` in `include/poom_lp_exit_watcher.h`. Pins come from `bsp_pong.h` and must be GPIO 0-31.
- `sdkconfig.defaults` enables the LP core with `CONFIG_ULP_COPROC_RESERVE_MEM=2048`.
- The base app reserves `0x50003E00-0x50003FC0` from its heap with `SOC_RESERVE_MEMORY_REGION`.

## Limits

- A game that fills its LP RAM heap, uses the LP core itself, or drives LEFT/A/B as outputs can stop the watcher. Power cycling still returns to the menu.
- The exit is a full chip reset, so unsaved game progress is lost, as with a power cycle.
- Tested on ESP32-C5 hardware. ESP32-C6 builds use the C6 register map but are not verified on hardware.
