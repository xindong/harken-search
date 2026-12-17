# Harken Loopback

Records what this computer plays, so that you can pick a piece of it and drag it away. A plugin for Harken Search on Windows; everything it needs from Harken goes through [`harken_plugin.h`](../../sdk/include/harken_plugin.h).

Open it from the View menu and press the red button. Closing the panel stops recording and keeps what was recorded. It never records a microphone, and nothing leaves the computer.

The gear opens its settings, under Plugins.

- **Recording source** is the system default output or one playback device. **Preview output** shows the device Harken itself plays on; it is chosen under Audio. Mono and stereo outputs can be recorded.
- **A number of seconds**, from 5 to 600, keeps that much of the latest sound and goes round. The timeline stands still and the write head moves along it. Drag over it to select; the selection stays as it was while recording goes on. A short loop shows more detail.
- **Continuous** writes to disk without a time limit. You can select while it records. Recording again, closing Harken or switching the plugin off asks first when it has not been saved.
- The wheel zooms around the pointer, Shift and the wheel move along.
- Show the spectrogram, the waveform or both. The waveform has the highest and lowest sample of every pixel, at any zoom. Its height follows the vertical zoom of the main waveform and changes nothing in the sound.
- The button between record and the gear exports the whole recording, whatever is selected. Recording goes on.

With a selection:

| Do this | Result |
| --- | --- |
| Drag with the left button, from any height | Into a DAW or a folder. Harken steps aside as it does for the main waveform, after the delay chosen in Settings |
| Drag with the right button | Stays within Harken: onto the main waveform to listen, onto the list to add it to the library, or onto a playlist. Nothing plays by itself |
| Right-click | Export WAV, audition, add to the library, export to a playlist |

Without a selection the right button carries the whole recording.

Files are WAV, 48 kHz, 24 bit, stereo. Long ones are split below 2 GB. Files dragged to other programs go to Harken's export folder, files for the library go to the folder in its settings, next to the library by default. Uninstalling leaves them alone.

## Building

```powershell
cmake -S plugins/loopback -B build/loopback
cmake --build build/loopback --config Release
```

`tests/plugins/test_loopback.cpp` covers recording and exporting, `test_loopback_panel.cpp` the panel with a signal instead of a sound card, and `tools/qa_loopback.py` the whole thing in a real window with a real device.
