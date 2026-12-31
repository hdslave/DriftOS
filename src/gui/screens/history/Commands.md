# UNDO / REDO: view and commands

SHIFT + the UTILITY key opens the page and closes it again. View `history.view` = `HistoryView` (`HistoryView.h`): the
undo and redo steps, the newest first, how many of them are undone, and whether a pass is being recorded.

- `history.go` a = steps: negative undoes, positive redoes that many, one after the other as SHIFT + BACK and SHIFT + HOME
  do. It stops at a step that may not run now, and the part that refuses it says why ("Save the take on that track
  first"). Refused while a pass is recorded.
