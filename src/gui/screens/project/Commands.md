# PROJECT screens: commands

`scene.copyTo` copies the current scene (a) into the confirmed destination (b). Both indices are zero-based.
The action leaves the clipboard intact and can be undone in one step.

The project lifecycle (create / open / save / save as / rename / duplicate / delete, name
validation) needs names and progress callbacks, so the screens call the `ProjectSource` interface
(`ProjectSource.h`) that the app hands over in the `"project"` view (`ProjectView::source`). Without it the screens
show the untitled project and empty lists, and every action reports "Project storage is not available".

OPEN, DELETE and IMPORT SCENE request a background listing. A late result is ignored after leaving the table.
Tap NAME, TIME, SIZE, SCENES or LOCATION to sort, tap again to reverse it, or drag to scroll. TIME starts with the newest save.
SCENES counts named scenes, loaded tracks and populated patterns once per scene. A dash means the count is unavailable.
The selection follows the path across sorts and refreshes. OPEN exposes the selector shortcut's actions on the touchscreen.
CREATE NEW, OPEN and IMPORT SCENE check for a take in the way before their question (`ProjectSource::blocked`,
`importBlocked`) and show the reason instead. With unsaved changes, the question before CREATE NEW and OPEN names what
is lost. If the project has unsaved takes, it adds that the recordings stay in the Recordings folder.
OPEN is cancellable while reading the file. After the document changes, PREPARING AUDIO waits for workers,
plug-in mounts and the engine queue. PLAY requests one start when ready. STOP cancels that request.
OPEN imports a stock project as a native copy in the projects folder. When that copy cannot be saved, on a full or
read-only disk, the project opens unsaved and PROJECT NOT SAVED says why. The first SAVE writes the copy with the
original stock file, also after a restart. SAVE AS PACKAGE also works before the first SAVE, to a disk that can be
written. A `.tpkg` or another app's project is refused with its name and the reason, because its samples need a place on
the disk. These messages and a failed SAVE name the disk that refused: the DriftOS stick or the USB stick.
PROJECT IMPORTED names what an opened stock project or package holds that DriftOS does not use, such as EMBER16's own
settings, or could not match with its own. `source/import-report.json` in the project lists all of it.
First SAVE and SAVE AS both offer SAVE TO USB for a native copy under `Projects/` at the stick root.
When booted from USB, normal SAVE AS and CREATE NEW use the boot stick's `Projects/` folder. OPEN still lists
the earlier library and USB project folders.
SAVE AS PACKAGE offers SAVE TO USB for a `.tpkg` in `PIONEER DJ SAMPLER/Projects/` on the selected stick, where the
stock software lists it. Both accept the boot stick.
After changing sticks, tap REFRESH. A row from an earlier scan cannot open, rename, duplicate or delete
a native project on a replacement stick.
