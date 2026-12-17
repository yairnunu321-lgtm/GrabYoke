# Yoke Grab

Grab and drag the yoke with your mouse in Microsoft Flight Simulator 2020 / 2024 (PC).

> Early version. Tested under Wine with a fake sim window and a mock SimConnect, not yet verified in the real game.

## Controls

| Action | Result |
|---|---|
| Hold left click in the grab circle and drag | Pitch and roll |
| Also hold right click and drag sideways | Rudder |
| Scroll while grabbing | Throttle |
| `[` (in MSFS) | Open or close the menu |

The menu has toggles for each feature, axis inversion, sensitivity, circle size and setting the yoke position.

## Usage

1. Put `YokeGrab.exe` and `SimConnect.dll` (64-bit) in the same folder. `SimConnect.dll` is Microsoft's and is included in the MSFS SDK.
2. Start MSFS, then run `YokeGrab.exe`.
3. Press `[` in MSFS, click **Set yoke position**, then click the middle of the yoke.

Requires the Microsoft Visual C++ Redistributable (x64) for `SimConnect.dll`.

## Building

With mingw-w64:

```sh
x86_64-w64-mingw32-gcc -O2 -municode -mwindows -static -o YokeGrab.exe YokeGrab.c -lgdi32 -luser32
```

## Known limitations

- The grab circle is fixed on screen. Set the position again after moving the camera.
- The menu may not show over exclusive fullscreen. Use windowed mode.
