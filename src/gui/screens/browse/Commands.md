# BROWSE commands (UiCommand ids; the domain's library adapter keeps the "browse" view current)

- `browse.resume` — a = track 0–15, sent on every entry (TRACK MENU › BROWSE, SHIFT + selector push on HOME, the `ext.browse` key): FAVORITES and RECENT refresh from connected locations and keep the selected path when possible. Project matches refresh when the tempo or master key changes. Other searches keep their hits and focus. FOLDERS follows `browse.open`, but a sample in the project's own folder ("$Bundle/…") gets the tree as it was last left.
- `browse.open` — a = track 0–15: when the track's sample is a file that exists inside a location (its "$Lib/…" / "$Ext:<name>/…" path, or a "$Bundle/…" or absolute path that lies in one), (re)builds the tree from the locations (LIB-001/002), collapsed, then opens it down to that file and asks the screen to focus it (`BrowseView::focusRow` + `focusSerial`; LIB-018). An empty track, or a file that was moved, deleted or is outside every location, gets the tree as it was last left (its open folders and focused row, kept for the app's run, not across a power-off), or the collapsed roots on the first entry. A sample that a SAVE copied into the project since it was opened counts as the file it was loaded from. Sent by ASSIGNED SAMPLE.
- `browse.focus` — a = row: the focused row changed (the view's free space follows its location, LIB-004; INFO its length).
- `browse.preview` — a = row, or −1 = stop: plays the row's file (LIB-011, UI-313). The screen sends −1 when it leaves, when PREVIEW goes off and when the focus moves to a folder.
- `browse.toggle` expands or collapses row a in the current sort order. An empty folder has one “Empty” row.
- `browse.rename` opens RENAME FILE for row a through the same service as FILES. After a rename the selection follows the file in the open folder.
- SORT uses 0 for A–Z, 1 for Z–A, 2 for smallest first, 3 for largest first, and 4 for time order. It reorders open folders and search results in place. RECENT keeps load order, so its sort controls are disabled.
- `browse.load` — a = track, b = row, c = LOAD TO (0 TRACK, 1 SLICES, 2 FOLDER → TRACKS): loads the row's file onto the track (undoable). In search results, FOLDER → TRACKS loads matches from the selected folder only. Progress shows in `BrowseView::loading` / `loadingRow`; a failure is the domain's "Can't load" message (error glyph, OK).
- `browse.unload` — a = track: removes the track's sample (undoable). The screen toasts "Unloaded" (UID-683).
- `browse.trash` — a = row: SAMPLE ACTIONS → MOVE TO TRASH uses the same confirmation and project-reference checks as Utility → System → Files.
- `browse.setting` — a = setting (0 BROWSE BY, 1 SORT, 2 PREVIEW, 3 PREVIEW VOLUME, 4 LOAD TO), b = value: a browse preference changed (v1 kept them as Global parameters; v2 has no catalogue row, so the screen keeps the value unless the ParamSource knows the `browse.*` key).

- `browse.pick` — a = 1 when the screen `plugin.browse` opens (before its `browse.resume`), 0 when it closes: the tree chooses a file for the selected track's plug-in (`track/SamplePick.h`). Its file is the assigned one, types it cannot read are disabled and `BrowseView::onlyTypes` says which load.
- `browse.loadPick` — a = row: hands the row's file to that plug-in. The screen stays. A refusal is the "Can't load" message with the plug-in's reason. The track, its sample and the undo history are untouched.

- `browse.search.<text>` — the search dialog's GO: BROWSE BY › SEARCH, the hits of `<text>` over every location (the text rides on the id: UiCommand carries none; an empty text = back to FOLDERS).

- `browse.collection` opens FAVORITES (2), RECENT (3), MATCH PROJECT BPM (4), MATCH BPM + KEY (5), DRUMS (6), BASS (7), LOOPS (8) or VOCALS (9).
- `browse.favorite` toggles the selected sample in FAVORITES. Use SHIFT with selector push or choose TOGGLE FAVORITE in SAMPLE ACTIONS.

The `browse.filterType` popup opens on the last completed filter. Instrument-only pickers offer FOLDERS and SEARCH. Audio pickers also offer the collection filters. Typing S selects SEARCH. Pressing Enter opens the Search samples dialog with CANCEL and GO. The result title is `SEARCH: "<query>"`. An empty result shows `No samples match "<query>"`.

The `browse.setting` popup offers PREVIEW MONITOR (MASTER + HEADPHONES or HEADPHONES) and PREVIEW VOLUME (0–127).

View read: `browse` (BrowseView.h).
