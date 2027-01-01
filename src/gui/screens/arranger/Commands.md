# ARRANGER commands (UiCommand ids the domain implements; rows are 0-based)

- `arranger.insertCurrent` — a = row: insert the current scene / pattern (REPEAT 1, BPM --) before row a (UI-303).
- `arranger.move` — a = from, b = to: move a row (SHIFT + turn, ARR-003). A song that plays goes on with its row and
  its pass count wherever this or another edit puts the row.
- `arranger.duplicate` — a = row: duplicate the row directly after itself (SHIFT + COPY).
- `arranger.copy` — a = row: copy the row to the arrangement clipboard (ARR-012).
- `arranger.paste` inserts the copied row before row a, or appends at END OF ARRANGEMENT.
- `arranger.overwrite` replaces the scene, pattern, repeat and BPM of row a in one undo step. It leaves the
  referenced patterns intact. PASTE on an occupied row defaults to CANCEL and offers INSERT when space permits.
  Only OVERWRITE sends this command.
- `arranger.delete` — a = row: delete it (undoable, EDT-007). The row that plays finishes its pass, with no row marked;
  then the row now in its place starts, or the song ends. `edit.undo` before that lets it play on. A list left empty
  keeps the pattern looping, and its `edit.undo` starts the song at row 1.
- `arranger.clear` — delete every row (SHIFT + DELETE after the question, UID-582).
- `arranger.edit` — a = row, b = field (0 SCENE, 1 PATTERN, 2 REPEAT, 3 BPM), c = value (BPM × 10; 0 = "--").
- `arranger.append` — a = field, b = value (as `arranger.edit`): append the current scene / pattern row with the turned
  field (UI-302).
- `arranger.start` — a = row: start the song from that row (SHIFT + push with ARRANGEMENT on, UI-305).
- `edit.undo`, `edit.redo` — the document's undo / redo (ext.undo / ext.redo on this screen).
