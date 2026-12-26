# UTILITY (SettingsList): commands and popups

Values go through the ParamSource by key (gui/screens/utility/SettingsColumns.h); what is not a value:

- SYSTEM › DATE & TIME opens `utility.dateTime`. CLOCK DISPLAY and CLOCK STATUS are common to both platforms.
  With a settable clock, SYNC NOW (`clock.syncNow`) requests network time once, even with NETWORK TIME off.
  SET DATE & TIME (`clock.set`) takes a local 24-hour time using the selected UTC OFFSET.
- AUDIO › NETWORK AUDIO shows PROTOCOL as FROM MAC when CONNECTION is AUTO. The receiver selects the
  transport and layout. OFF and MAC IP show MAC IP 1–4. Editing them under MAC IP sets CONNECTION to OFF, so
  audio never goes to a half-entered address. Manual DriftNet routes offer STEREO TRACKS and
  STEREO BUSES. VBAN / EMBERLINE always sends the full layout. An explicit launch route locks the destination.
- `system.webDisplay` toggles the Ethernet browser display for this session.
- AUDIO › AUDIO DEVICE shows the running master and its actual rate and buffer. AUDIO INTERFACE chooses a
  secondary device with `audio.selectInterface` (0 for INTERNAL, then the view's `interfaces` in order).
  The next launch starts on INTERNAL. Select the interface again to recall its OUTPUT CHANNEL MAP.
  A confirmed assignment swaps occupied pairs. OFF disconnects that bus from USB. Direct track assignments
  take priority on their channels. The SP-16's physical outputs and analog filter loop keep their fixed wiring.
- AUDIO › SP-16 AUDIO groups the internal audio options that take effect after relaunch. BUFFER SIZE (`audio_buffer`) is
  an index into `app::kCodecBuffers`; a launch `audio_period` or `audio_periods` replaces it and shows as CONFIG.
- SYSTEM › DEBUG opens `utility.debug`: experimental features, every one OFF by default. EFFECTS REST BELOW
  (`dsp.fxRest`, `fx::FxProcessor::setRestLevel`) applies at once.
- `library.selectLocation` — a = the index into the view's `savedLocations` of the location LIBRARY LOCATIONS is about to remove (sent just before the popup `utility.library.remove`); the view reports it as `selectedLocation`.
- `library.removeLocation` — a = the index into `savedLocations`: removes it from the preference list `library.locations` (sent by REMOVE).
- SYSTEM › SONG DATA (`utility.songData`, SongDataScreen.cpp) shows the view `songData.view`. `songData.read` reads the list again on a worker (sent when the page opens), `songData.mark` — a = a row, b = 1 selected, 0 not, `songData.markAll` — a = 0 none, 1 all, 2 the songs whose file is not found, `songData.delete` deletes the data of the selected rows and reads the list again (sent by DELETE, after the page's question).
- `midi.resetChannels` — a = 0 MIDI IN, 1 MIDI OUT: track t's channel = t + 1, one undo step (sent by RESET).
- `ribbon.pitchRange` — a = bottom cents, b = top cents: `ribbon.pitchBottom` / `ribbon.pitchTop` as one undo step (the PITCH RANGE popup tries it first).
- The view's `addLocation(folder)` — ADD LOCATION's folder, appended to `library.locations` (trailing / dropped, no duplicates).

Popups opened by id (the popup layer's; v1 built them inline as Message / Dialog / List requests):

- `utility.touchStrip.pitchRange` — TOUCH STRIP SETTING (PITCH RANGE)'s list (v1 registered it with this id); it sets `ribbon.pitchTop` / `ribbon.pitchBottom` to ±N × 100.
- `utility.channelMapReset.in` / `utility.channelMapReset.out` — "Reset the MIDI IN (OUT) channel mapping? Track n will receive (send) on channel n." CANCEL / RESET; RESET sets `midi.in.channel` (`midi.out.channel`) of track t (scope t) to t + 1, one undo step.
- `utility.library.add` — ADD LOCATION: "Folder to add to the library" (hint /media/usb/Samples), CANCEL / ADD; ADD appends the folder to the preference list `library.locations`.
- `utility.library.remove` — "Remove <path> from the library locations? The files stay where they are." CANCEL / REMOVE.
