#pragma once

#include "menus/mm_instant_layers.h"

// The editor's screen was drawn for 640x480: the map on the left, panels 192
// wide on the right, a bar of buttons above. With the full-resolution interface
// the panels keep that layout at the right edge of a wider frame, and the map
// fills everything else.
namespace dk::me_layout {

// Between Enter and Leave the frame follows the window.
void Enter();
void Leave();
// Move the panels, built for 640x480, to their places in the current frame.
void Arrange();
// Call between frames. True when everything must be drawn again.
bool FitWindow();

// Zoom in and out is a matter of the map's scale on the window. Without the
// full-resolution interface the editor draws its own small terrain overview.
void SetZoom(int zoom); // Keeps the middle of the view in place.
int OverviewZoom(); // 1 unless that overview is showing.

int FrameWidth();
int FrameHeight();
// The map in the coordinates it is drawn in. These differ from the pointer's.
mm_instant::NativeRect MapView();
double MapDistance(double screen);    // From pointer pixels to map pixels.
double ScreenDistance(double map);

} // namespace dk::me_layout
