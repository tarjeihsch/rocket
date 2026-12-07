#include "UIUtils.h"

#include <Graphics.h>
#include <GraphicsUtils.h>
#include <Math/MathUtils.h>

namespace
{
    std::unordered_map<u64, Font> g_fonts;
}

// The loader moves the font into its own storage once this returns, so the font is kept by value.
Task<bool> Font::OnLoaded(u64 id, Font& font, const BulkReader& bulk)
{
    g_fonts.insert_or_assign(id, font);
    co_return true;
}

void Font::OnUnloaded(u64 id)
{
    g_fonts.erase(id);
}

const Font* FindFont(u64 key)
{
    const auto existing = g_fonts.find(key);

    return existing != g_fonts.end() ? &existing->second : nullptr;
}

const FontGlyph* FindGlyph(const Font& font, char character)
{
    const u32 index = static_cast<u8>(character) - FontFirstGlyph;

    return index < FontGlyphCount ? &font.glyphs[index] : nullptr;
}

void AddRectQuad(std::vector<UIQuadData>& quads, const Vector4& rect, const UINode& node)
{
    UIQuadData quad = {};
    quad.rect = rect;
    quad.color = node.base_color;
    quad.border_color = node.border_color;
    quad.border_radius = node.border_radius;
    quad.border_width = node.border_width;
    quad.kind = UIQuadKind::Rect;

    quads.push_back(quad);
}

void AddImageQuad(std::vector<UIQuadData>& quads, const Vector4& rect, const UINode& node)
{
    const Texture2D* texture = Graphics::FindTexture(node.image_id);
    if (texture == nullptr)
    {
        return;
    }

    UIQuadData quad = {};
    quad.rect = rect;
    quad.uv_rect = Vector4(0.0f, 0.0f, 1.0f, 1.0f);
    quad.color = node.image_tint;
    // A UI image is color art, so it is read through the sRGB view that follows its slot.
    quad.texture = { texture->texture_index + 1, texture->sampler_index };
    quad.kind = UIQuadKind::Image;

    quads.push_back(quad);
}

void AddTextQuads(std::vector<UIQuadData>& quads, const Vector2& position, const UINode& node)
{
    const Font* font = FindFont(node.font);
    if (font == nullptr)
    {
        return;
    }

    const Texture2D* atlas = Graphics::FindTexture(font->atlas);
    if (atlas == nullptr)
    {
        return;
    }

    const FontData& data = font->data;
    const float size = node.text_size;
    const LinearColor& color = node.text_color;

    UIQuadData quad = {};
    quad.color = Vector4(color.R, color.G, color.B, color.A);
    quad.texture = { atlas->texture_index, atlas->sampler_index };
    quad.unit_range = Vector2(data.range / data.width, data.range / data.height);
    quad.kind = UIQuadKind::Text;

    // The baseline is an ascender below the top of the line. The bounds of a glyph
    // are in ems up from the baseline, and its bounds in the atlas are pixels up
    // from the bottom of the atlas.
    const float baseline = position.y + data.ascender * size;
    float pen = position.x;

    for (const char character : node.text)
    {
        const FontGlyph* glyph = FindGlyph(*font, character);
        if (glyph == nullptr)
        {
            continue;
        }

        quad.rect = Vector4(
            pen + glyph->plane_bounds_left * size,
            baseline - glyph->plane_bounds_top * size,
            (glyph->plane_bounds_right - glyph->plane_bounds_left) * size,
            (glyph->plane_bounds_top - glyph->plane_bounds_bottom) * size);

        quad.uv_rect = Vector4(
            glyph->atlas_bounds_left / data.width,
            1.0f - glyph->atlas_bounds_top / data.height,
            (glyph->atlas_bounds_right - glyph->atlas_bounds_left) / data.width,
            (glyph->atlas_bounds_top - glyph->atlas_bounds_bottom) / data.height);

        quads.push_back(quad);

        pen += glyph->advance * size;
    }
}

Vector2 MeasureText(const Font& font, std::string_view text, float size)
{
    float advance = 0.0f;

    for (const char character : text)
    {
        if (const FontGlyph* glyph = FindGlyph(font, character))
        {
            advance += glyph->advance;
        }
    }

    return Vector2(advance * size, (font.data.ascender - font.data.descender) * size);
}

std::string_view GetLabelText(std::string_view label)
{
    return label.substr(0, label.find("##"));
}

bool ContainsPoint(const UIRect& rect, const Vector2& point)
{
    return point.x >= rect.position.x && point.x < rect.position.x + rect.size.x
        && point.y >= rect.position.y && point.y < rect.position.y + rect.size.y;
}

UIRect IntersectRects(const UIRect& a, const UIRect& b)
{
    const float left = Math::Max(a.position.x, b.position.x);
    const float top = Math::Max(a.position.y, b.position.y);
    const float right = Math::Max(left, Math::Min(a.position.x + a.size.x, b.position.x + b.size.x));
    const float bottom = Math::Max(top, Math::Min(a.position.y + a.size.y, b.position.y + b.size.y));

    return { Vector2(left, top), Vector2(right - left, bottom - top) };
}
