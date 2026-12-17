#pragma once

class AudioPlaybackEngine;

// Initialize the Charcoal Dark Theme styling and colors in Dear ImGui
void initUITheme();

// Renders the main ImGui application layout panel
void renderUILayout(AudioPlaybackEngine& engine, void* d3dDevice = nullptr);
