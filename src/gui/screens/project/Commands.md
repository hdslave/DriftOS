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
Without a file SAVE asks for a name and a place, as SAVE AS does, and confirms replacements.
Each SAVE and SAVE AS checks the samples in use before writing. Missing files offer CANCEL or SAVE ANYWAY.
A save copies the samples the project uses into it (setting
`storage.copySamples`), and its message names those not found and says when some did not fit. A file that is another
recording than the project's, as another stick can have by the same name, counts as not found.
CREATE NEW opens an untitled project at once and writes nothing. It asks first only when there are unsaved changes.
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
First SAVE and SAVE AS both offer SAVE TO USB, and SAVE TO INTERNAL where a launcher gave DriftOS a place there. The
selector's press uses the one SAVE TO points to. OPEN still lists
the earlier library and USB project folders.
SAVE AS PACKAGE first asks which player the package is for and starts on the last answer.

**DRIFTOS** writes one `.driftos` file beside the projects of the place chosen in the name dialog, which offers the places
that SAVE AS offers. It holds the project with all its scenes, the samples that its tracks play, the recordings of frozen
tracks, and the plug-ins in use with their settings, their own files and their licence texts. What would be missing is named
before anything is written: samples and plug-ins that cannot be found, damaged scenes, and what a newer version of DriftOS
wrote. CANCEL, or SAVE ANYWAY without it. The open project stays open and still needs SAVE. OPEN lists the file with the
projects and unpacks it as a new project where SAVE TO points. PLUG-INS then names what the package brings that is not
installed: INSTALL puts it into the Plugins folder, NOT NOW opens the project without it. It says when a plug-in is not from
a DriftOS release. An installed plug-in is never replaced, whatever its version. Files that a plug-in plays from folders of
the player's own are not in the package.
CANCEL while a package is saved leaves no package. While plug-ins are installed, it keeps those that are done.

**STOCK SP-16** offers the same destinations. SAVE TO USB and SAVE TO INTERNAL put the `.tpkg` in
`PIONEER DJ SAMPLER/Projects/` at the root of that disk so the stock software can list it.
After changing sticks, tap REFRESH. A row from an earlier scan cannot open, rename, duplicate or delete
a native project on a replacement stick.

After confirmation DELETE shows MOVING TO TRASH while the worker moves the selected project. The popup blocks repeat presses until the list refreshes. Stock originals stay read-only.
