# Export a song with its visualiser

1. Hard. In `src/play/vis.c`, `vis.h`, `vis_draw.h`, `vis_phonk.c` and `vis_face.c/.h`, keep the source, stream, names, cover and options at selection.
   Resolve the Phonk preset with the same rule as the live picture.
2. Hard. In `src/play/vis_export.c/.h`, `play.c` and `cmake/play.cmake`, run the same renderer in a hidden copy of the player.
   Use the sample clock and send each frame to ffmpeg. Publish the MP4 only after success. Never replace a file.
3. Normal. In `src/play/ui.c`, add Export to the player menu, with quality choices, progress and cancel.
4. Normal. Use `tests/bare_player/export*.test` and `tools/test_player.py` to check the menu, output streams, preset, cancellation and existing files.
   Update the code map, README, visualiser note and handoff log. Build both apps and run the tests.

## GPU encoding

1. Test hardware H.264 encoders at the selected quality inside the hidden worker. Show the active encoder during export.
2. When hardware fails, discard the partial file and retry on the CPU with the original settings.
3. Check the resulting video, audio and fallback using synthetic audio and hidden player tests.

## Song covers in the file manager

1. Normal. In `src/ui_files.c`, keep the results for songs whose keys share a cache slot. Use the same lookup in
   `src/ui_details.c` for the Details pane. Declare the shared extension check in `src/app.h`.
2. Normal. In `tools/test_song_covers.py`, check a disposable folder with colliding keys across the five-second retry.
