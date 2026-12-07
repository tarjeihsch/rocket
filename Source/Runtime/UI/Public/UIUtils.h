#pragma once

#include <string_view>
#include <vector>

#include <GraphicsTypes.h>
#include <Math/Vector.h>

#include "UITypes.h"

// A loaded font, or null.
const Font* FindFont(u64 key);

// The glyph of a character, or nullptr for a character the font does not hold.
const FontGlyph* FindGlyph(const Font& font, char character);

// The size of text set on one line at size pixels per em: the advances of its
// glyphs across, and the ascender to the descender down.
Vector2 MeasureText(const Font& font, std::string_view text, float size);

// Append the quads of what an element draws to a draw list. The image quad is
// left out while the image is not resident, and the text quads while the font is
// not.
void AddRectQuad(std::vector<UIQuadData>& quads, const Vector4& rect, const UINode& node);
void AddImageQuad(std::vector<UIQuadData>& quads, const Vector4& rect, const UINode& node);

// A quad per glyph of the text, set on one line from position, its top left.
void AddTextQuads(std::vector<UIQuadData>& quads, const Vector2& position, const UINode& node);

// The part of a label that is shown: everything before "##". The whole label
// names the widget, so "Delete##item" and "Delete##folder" are two widgets.
std::string_view GetLabelText(std::string_view label);

bool ContainsPoint(const UIRect& rect, const Vector2& point);

// The overlap of two rects, which is empty when they do not overlap.
UIRect IntersectRects(const UIRect& a, const UIRect& b);
