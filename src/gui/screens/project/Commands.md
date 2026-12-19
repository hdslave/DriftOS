# PROJECT screens: commands

`scene.copyTo` copies the current scene (a) into the confirmed destination (b). Both indices are zero-based.
The action leaves the clipboard intact and can be undone in one step.

The project lifecycle (create / open / save / save as / rename / duplicate / delete, name
validation) needs names and progress callbacks, so the screens call the `ProjectSource` interface
(`ProjectSource.h`) that the app hands over in the `"project"` view (`ProjectView::source`). Without it the screens
show the untitled project and empty lists, and every action reports "Project storage is not available".
