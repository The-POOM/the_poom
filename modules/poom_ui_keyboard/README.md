# poom_ui_keyboard

`poom_ui_keyboard` is a tiny on-screen keyboard (OSK) for POOM menus using the `poom_arduboy_display` drawing API.

It provides a small reusable keyboard state machine so multiple menus can collect text without each building a custom editor.

## Structure

```text
modules/poom_ui_keyboard
├── CMakeLists.txt
├── README.md
├── poom_ui_keyboard.c
└── include/
    └── poom_ui_keyboard.h
```

## Public API

Header:
`modules/poom_ui_keyboard/include/poom_ui_keyboard.h`

Typical caller flow uses:

* `poom_ui_keyboard_init()`
* `poom_ui_keyboard_map_event()`
* `poom_ui_keyboard_handle_button()`
* `poom_ui_keyboard_draw()`

`poom_ui_keyboard_map_event()` turns a raw `input/button` event into a keyboard key:

| Event | Result |
| --- | --- |
| Single click of `B` | `POOM_UI_KEYBOARD_KEY_DELETE` (backspace) |
| Single click of any other button | That button |
| Long press start of `A` | `POOM_UI_KEYBOARD_KEY_OK` (accept) |
| Long press start of `B` | `BTN_B` (the caller's back/cancel) |
| Anything else | `POOM_UI_KEYBOARD_KEY_NONE` (ignore) |

Pass any result except `POOM_UI_KEYBOARD_KEY_NONE` and `BTN_B` to `poom_ui_keyboard_handle_button()`.

## Runtime Behavior

The keyboard provides:

* 3 rows of keys,
* D-pad navigation,
* selection with `A`,
* backspace,
* space,
* `ABC` / `123` mode switch,
* caps toggle,
* `OK` accept action,
* shortcuts: tap `B` to backspace, hold `A` to accept, hold `B` to go back.

The footer shows `B:DEL` and `HOLD A:GO`. Holds use the button driver's long-press time (1.5 s).

The caller owns the surrounding screen state and decides what going back means, usually cancel/back.

## Runtime Flow

```mermaid
flowchart TD
    A[Menu enters password state] --> B[poom_ui_keyboard_init]
    B --> C[Loop: draw]
    C --> D[poom_ui_keyboard_draw]
    D --> E[Loop: button event]
    E --> F[poom_ui_keyboard_handle_button]
    F --> G{Action?}
    G -- None --> C
    G -- Accept --> H[Caller starts connect or continues flow]
    E --> I{B held?}
    I -- Yes --> J[Caller cancels or goes back]
    I -- No --> C
```

## Integration

* `poom_ui_keyboard_draw()` renders the full modal and calls `poom_arduboy_display()`.
* Maximum text length is controlled by the caller through `text_cap`.
* While the keyboard is open, the caller's button subscription must let both `BUTTON_SINGLE_CLICK` and `BUTTON_LONG_PRESS_START` through to `poom_ui_keyboard_map_event()`.
* The same keyboard state struct can be reused across menus and apps.
