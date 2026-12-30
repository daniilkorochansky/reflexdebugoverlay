/*
 * Copyright(c) 2026 Daniil Korochansky
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files(the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and /or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 */

#include <windows.h>
#include <d3d9.h>

#include "visual_settings.h"

namespace VisualSettings {
namespace {
volatile LONG g_wireframeEnabled = 0;
volatile LONG g_overlayRendering = 0;
volatile LONG g_drawHooksInstalled = 0;
} // namespace

bool IsWireframeEnabled() {
  return InterlockedCompareExchange(&g_wireframeEnabled, 0, 0) != 0;
}

void SetWireframeEnabled(bool enabled) {
  InterlockedExchange(&g_wireframeEnabled, enabled ? 1 : 0);
}

void SetOverlayRendering(bool rendering) {
  InterlockedExchange(&g_overlayRendering, rendering ? 1 : 0);
}

bool IsOverlayRendering() {
  return InterlockedCompareExchange(&g_overlayRendering, 0, 0) != 0;
}

void SetDrawHooksInstalled(bool installed) {
  InterlockedExchange(&g_drawHooksInstalled, installed ? 1 : 0);
}

bool AreDrawHooksInstalled() {
  return InterlockedCompareExchange(&g_drawHooksInstalled, 0, 0) != 0;
}

} // namespace VisualSettings
