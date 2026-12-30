#pragma once

#include <d3d9.h>

namespace VisualSettings {

bool IsWireframeEnabled();
void SetWireframeEnabled(bool enabled);

// Marks the ImGui render interval so D3D9 wireframe hooks leave UI geometry solid.
void SetOverlayRendering(bool rendering);
bool IsOverlayRendering();

// The D3D9 BeginScene, SetRenderState, and geometry draw hooks must all be
// installed before the option is enabled. Game fill-mode requests are tracked
// and rewritten while wireframe is active.
void SetDrawHooksInstalled(bool installed);
bool AreDrawHooksInstalled();

} // namespace VisualSettings
