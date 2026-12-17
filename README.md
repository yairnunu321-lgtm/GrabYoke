# GrabYoke

Grab and drag the yoke with your mouse in Microsoft Flight Simulator 2020 and 2024.

> Early version. Not fully verified in the real game yet. If something breaks, [open an issue](https://github.com/yairnunu321-lgtm/GrabYoke/issues).

## Features

- Grab the yoke and drag it for pitch and roll
- Rudder and throttle on the mouse
- Menu on the `[` key to turn features on and off
- Auto-center, axis inversion, adjustable sensitivity and grab area
- Remembers your settings

## Requirements

- Windows 10 or 11 (64-bit)
- MSFS 2020 or 2024 on PC (not Xbox)
- [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe)

I 
## Install

1. Download `YokeGrab.exe` from the [latest release](https://github.com/yairnunu321-lgtm/GrabYoke/releases/latest) and put it in a new folder.
2. Get `SimConnect.dll` from the official MSFS SDK:
   - In MSFS, turn on **Developer Mode** and choose **Help > SDK Installer**
   - Install the SDK and find `SimConnect SDK\lib\SimConnect.dll` inside it
3. Copy `SimConnect.dll` into the same folder as `YokeGrab.exe`.
4. Start MSFS, then double click `YokeGrab.exe`. If Windows warns you, click **More info > Run anyway**.

You don't need to put anything in the Community folder.

## How to use

1. Sit in the cockpit and press `[`
2. Click **Set yoke position**, then click the middle of the yoke
3. Fly:

| You do | It does |
|---|---|
| Hold left click in the circle and drag | Move the yoke |
| Also hold right click and drag sideways | Rudder |
| Scroll while holding the yoke | Throttle |
| Press `[` | Open or close the menu |

## Troubleshooting

- **"SimConnect.dll is missing"**: check that the DLL is next to the exe and that Visual C++ (above) is installed.
- **"Waiting for MSFS..."**: make sure the sim is running and loaded.
- **Controls go the wrong way**: turn on the matching Invert option in the menu.
- **Menu doesn't show over the game**: switch MSFS to windowed mode.
- **Circle isn't on the yoke**: it stays fixed on screen, so click **Set yoke position** again after moving the camera.

## Build from source
made with Claude 
With mingw-w64:

```sh
x86_64-w64-mingw32-gcc -O2 -municode -mwindows -static -o YokeGrab.exe YokeGrab.c -lgdi32 -luser32
```

## License

[MIT](LICENSE)
