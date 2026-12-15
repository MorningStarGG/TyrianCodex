#pragma once
// -------------------------------------------------------------------------------------------------
// Gw2Ui INTERNAL shared core -- NOT part of the public API (src/ui/Gw2Ui.h). The widget framework was
// split out of one oversized Gw2Ui.cpp into per-area module .cpp files under src/ui/gw2ui/; this header
// holds the cross-module internals every module needs so the split is clean (one definition, in
// Gw2UiInternal.cpp): the texture helper, the GW2 font/text-render engine, and the keybind-capture flag.
// Each module .cpp does `using namespace Gw2Ui::detail;` after including this, so the carved code keeps
// referring to T/Asset/UiFont/DrawLabelCore/... unqualified exactly as it did inside the monolith.
// -------------------------------------------------------------------------------------------------
#include <cstdint>
#include <vector>
#include <imgui.h>

#include "ui/Gw2Ui.h" // Gw2Ui::HAlign / VAlign for DrawLabelCore

namespace Gw2Ui
{
    namespace detail
    {
        // Custom draw-list primitives obey the same scoped opacity as ImGui widgets.
        inline ImU32 StyleColor(ImU32 color)
        {
            return Gw2Ui::Alpha(color, (int)(((color >> IM_COL32_A_SHIFT) & 0xFFu) * ImGui::GetStyle().Alpha));
        }

        // --- texture helper (srv + native pixel size) -- the one local-first GW2/CDN image loader ----------
        struct T
        {
            void *srv = nullptr;
            float w = 0.f, h = 0.f;
        };
        T Asset(uint32_t id);        // local-first gw2dat asset (bundled under data/textures/ui/dat, else CDN)
        T File(const char *relPath); // a bundled data/ texture by path
        void Img(ImDrawList *dl, const T &t, ImVec2 a, ImVec2 b,
                 ImVec2 uv0 = ImVec2(0, 0), ImVec2 uv1 = ImVec2(1, 1), ImU32 col = IM_COL32_WHITE);
        void Img3H(ImDrawList *dl, const T &t, ImVec2 a, ImVec2 b, float capPx, ImU32 col = IM_COL32_WHITE);

        // --- GW2 font + text-render engine (Menomonia, faux-bold stroke) -----------------------------------
        // g_gw2Regular/g_gw2Italic are the TOP-OF-LADDER (24px) faces -- the back-compat default + the value
        // Gw2Italic()/UiFontResolved() hand out, AND the sentinels ResolveFace recognizes as "GW2 font, pick the
        // nearest rung". g_fontLadder is the full native-size ladder (set by SetGw2FontLadder); EMPTY = no GW2
        // font (revert to the Nexus font). The ladder is always callback-maintained -- any rung may be null after
        // a Nexus atlas rebuild, and the picker tolerates null rungs / an empty ladder (falls back).
        extern ImFont *g_gw2Regular; // the real Menomonia (24px rung), set by SetGw2Font*; null = Nexus font
        extern ImFont *g_gw2Italic;
        extern std::vector<Gw2Ui::FontBake> g_fontLadder; // native-size ladder, sorted ascending by px
        extern int g_fontRevision;
        extern float g_globalScale;            // Config::uiScale, clamped; applies to every Gw2Ui text measurement/draw
        extern std::vector<float> g_textScale; // PushTextScale stack; 1.0 = no scaling
        float CurTextScale();
        ImFont *UiFont(ImFont *f); // resolve the face (NO size): caller font > Menomonia 24 > Nexus > ImGui

        // Pick the ladder bake NEAREST a requested px (exact-match wins; else min |log(px/rung)|). Returns the
        // italic slot when italic (falling back to that rung's regular). null when the ladder is empty.
        const Gw2Ui::FontBake *LadderBakeFor(float px, bool italic); // the bake itself (px + faces)
        ImFont *FontForSizePx(float px, bool italic);                // just its face

        // ---- The ONE place a text size is decided --------------------------------------------------------
        // RequestedPx resolves the caller's size (0 = the default face size), applies CurTextScale(), then SNAPS
        // the result to a baked rung. Snapping is what keeps text crisp: the scale multipliers (uiScale x
        // PushTextScale) otherwise land almost every size BETWEEN two bakes, and the leftover few-percent stretch
        // is the per-glyph aliasing that reads as "wavy". Because measure and draw both call this, the snapped
        // size is shared and wrap/clip cannot drift. NOTE this snaps the FONT px only -- Gw2Ui::TextScale() is
        // also used to scale icons, row heights and padding, and that geometry keeps the smooth continuous scale.
        //
        // Snapping applies to OUR ladder faces at sizes NEAR a rung. Two things pass through untouched:
        //   * a PINNED face (any caller font that is not our sentinel) -- we do not know its bakes, and it owns
        //     its own sizing, so the size is honored verbatim just as ResolveFace honors the face;
        //   * a size with no rung within half the ladder's spacing -- rounding 19.2 -> 20 is snapping, clamping
        //     54 -> 32 would be a resize.
        // Both matter: the Zone Display draws 54px hero text with its own 96px bake AND measures through Gw2Ui
        // while drawing glyphs itself, so snapping either one desynced its layout from its glyphs (issue #4).
        float SnapPx(float px);                          // nearest baked px when one is near, else px unchanged
        float RequestedPx(float fontSize, ImFont *font); // caller size -> scaled -> snapped (ladder faces only)
        // The SINGLE resolver used by BOTH measure and draw so they never diverge: our font sentinels
        // (g_gw2Regular / g_gw2Italic) -> nearest rung (regular/italic); any other non-null caller font -> verbatim;
        // null -> nearest regular rung; ladder empty -> Nexus/ImGui fallback.
        ImFont *ResolveFace(ImFont *callerFont, float requestedPx);

        // Rectangle-based text clips by default. Only flowing Label() opts out to retain natural overhang.
        void DrawLabelCore(ImDrawList *dl, ImVec2 a, ImVec2 b, const char *text, ImFont *font,
                           ImU32 color, bool stroke, Gw2Ui::HAlign h, Gw2Ui::VAlign v, float fontSize,
                           float wrap = 0.f, float weight = -1.f,
                           Gw2Ui::TextShadow shadowMode = Gw2Ui::TextShadow::Outline, float shadowStrength = 1.f,
                           bool clipToRect = true);

        void BeginControlFrame(bool reset);
        ImGuiID EndControlFrame();
    }
}
