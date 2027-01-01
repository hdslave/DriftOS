// The Frame area's larger parts (app/views/FrameArea.cpp registers them): PROJECT / OPEN / DELETE (the ProjectSource
// over app::Document) and RENDER AUDIO (the RenderHost over domain::render and the render.* preferences).
#pragma once

namespace app
{
class UiRouter;
struct AppContext;

namespace frame
{
void registerProjectViews(UiRouter&, AppContext&);
void registerRenderViews(UiRouter&, AppContext&);
void registerXyFxViews(UiRouter&, AppContext&); // XY FX (freesp16)
void registerXfaderViews(UiRouter&, AppContext&); // XFADER (freesp16)
void registerMasterMeterViews(UiRouter&, AppContext&); // MASTER METER: view meter.master, meter.* commands
void registerScopeViews(UiRouter&, AppContext&);       // OSCILLOSCOPE: view meter.scope
void registerHistoryViews(UiRouter&, AppContext&);     // UNDO / REDO: view history.view, command history.go
} // namespace frame
} // namespace app
