# Harken Loopback

Records what this computer plays, so that you can pick a piece of it and drag it away. A plugin for Harken Search on Windows; everything it needs from Harken goes through [`harken_plugin.h`](../../sdk/include/harken_plugin.h).

Open it from the View menu and press the red button. Closing the panel stops recording and keeps what was recorded. It never records a microphone, and nothing leaves the computer.

The gear opens its page in Settings.

- **Recording source** is the system default output or one playback device. **Preview output** shows the device Harken itself plays on; it is chosen under Audio. Mono and stereo outputs can be recorded.
- **Loop** keeps the last 60 or 120 seconds. The timeline stands still and the write head moves along it. Drag over it to select; the selection stays as it was while recording goes on.
- **Continuous** writes to disk without a time limit. You can select while it records. Recording again, closing Harken or switching the plugin off asks first when it has not been saved.
- The wheel zooms around the pointer, Shift and the wheel move along.
- Show the spectrogram, the waveform or both. The waveform height follows the vertical zoom of the main waveform and changes nothing in the sound.

With a selection:

| Do this | Result |
| --- | --- |
| Drag from the top of the selection | Leaves Harken at once, into a DAW or a folder, like the main waveform |
| Drag from below that | Onto the library list or a playlist; or out of Harken |
| Drag with the right button onto the main waveform | Loaded there for listening. Nothing plays by itself and nothing is added to the library |
| Right-click | Export WAV, audition, add to the library, export to a playlist |

Files are WAV, 48 kHz, 24 bit, stereo. Long ones are split below 2 GB. Files dragged to other programs go to Harken's export folder, files for the library go to the folder on the settings page, next to the library by default. Uninstalling leaves them alone.

## Building

```powershell
cmake -S plugins/loopback -B build/loopback
cmake --build build/loopback --config Release
```

`tests/plugins/test_loopback.cpp` covers recording and exporting, `test_loopback_panel.cpp` the panel with a signal instead of a sound card, and `tools/qa_loopback.py` the whole thing in a real window with a real device.
