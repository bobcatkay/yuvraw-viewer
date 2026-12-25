#include "UI/FImageViewer.h"

#include <array>
#include <cstdio>

namespace
{
    int GFailures = 0;

    void Check(bool bCondition, const char* Message)
    {
        std::printf("%-64s %s\n", Message, bCondition ? "OK" : "**FAIL**");

        if (!bCondition)
        {
            ++GFailures;
        }
    }

    void CheckModeSynchronization(EDisplayMode Mode, int32_t Marker)
    {
        FImageViewSettings source;
        source.DisplayMode = Mode;
        source.ManualScale = 0.25f * static_cast<float>(Marker);
        source.PanOffsetX = 13.0f * static_cast<float>(Marker);
        source.PanOffsetY = -7.0f * static_cast<float>(Marker);
        source.RotationQuarters = 2;
        source.bFlipH = false;
        source.bFlipV = true;

        FImageViewSettings target;
        target.DisplayMode = EDisplayMode::AutoFit;
        target.ManualScale = 4.0f;
        target.PanOffsetX = -100.0f;
        target.PanOffsetY = 200.0f;
        target.RotationQuarters = 3;
        target.bFlipH = true;
        target.bFlipV = false;

        CopyPanZoomViewSettings(source, target);

        Check(
            target.DisplayMode == source.DisplayMode &&
            target.ManualScale == source.ManualScale &&
            target.PanOffsetX == source.PanOffsetX &&
            target.PanOffsetY == source.PanOffsetY,
            "display mode, zoom and pan are copied together");
        Check(
            target.RotationQuarters == 3 && target.bFlipH && !target.bFlipV,
            "target rotation and mirroring remain independent");
        Check(
            source.RotationQuarters == 2 && !source.bFlipH && source.bFlipV,
            "source view settings remain unchanged");
    }

    void CheckAnchoredZoom()
    {
        constexpr float kSourceWidth = 50000.0f;
        constexpr float kSourceHeight = 2000.0f;
        constexpr float kPaneWidth = 500.0f;
        constexpr float kPaneHeight = 300.0f;
        constexpr float kFit = kPaneWidth / kSourceWidth;
        constexpr float kTwoPercent = 0.02f;
        constexpr float kMouseX = 395.0f;
        constexpr float kMouseY = 155.0f;
        const auto sourceAt = [](float Mouse, float Pane, float Size, float Pan, float Scale) {
            return (Mouse - (Pane - Size * Scale) / 2 - Pan) / Scale;
        };
        for (float scale : { kFit, kTwoPercent, 1.0f })
        {
            for (float wheel : { -1.0f, 1.0f })
            {
                FImageViewSettings view;
                view.PanOffsetX = 1.0f;
                view.PanOffsetY = -1.0f;
                const float x = sourceAt(kMouseX, kPaneWidth, kSourceWidth, view.PanOffsetX, scale);
                const float y = sourceAt(kMouseY, kPaneHeight, kSourceHeight, view.PanOffsetY, scale);
                const float next = FViewerZoom::WheelScale(scale, kFit, wheel);
                Check(wheel > 0.0f ? next > scale : (scale == kFit ? next == kFit : next < scale),
                      "wheel direction is preserved even below two percent");
                FViewerZoom::ApplyAtAnchor(view, scale, next, kMouseX - kPaneWidth / 2, kMouseY - kPaneHeight / 2);
                Check(std::fabs(sourceAt(kMouseX, kPaneWidth, kSourceWidth, view.PanOffsetX, view.ManualScale) - x) <= 1 &&
                      std::fabs(sourceAt(kMouseY, kPaneHeight, kSourceHeight, view.PanOffsetY, view.ManualScale) - y) <= 1,
                      "source pixel remains under the pointer");
            }
        }
        Check(FViewerZoom::WheelScale(kFit, 1.0f, -1.0f) == kFit,
              "zooming out preserves a cached sub-two-percent scale on a larger canvas");
        Check(FViewerZoom::WheelScale(kTwoPercent, 1.0f, -1.0f) == kTwoPercent,
              "ordinary image retains the two percent lower bound");
    }
}

int main()
{
    constexpr std::array<EDisplayMode, 4> modes = {
        EDisplayMode::AutoFit,
        EDisplayMode::Fill,
        EDisplayMode::OneToOne,
        EDisplayMode::Manual,
    };

    int32_t marker = 1;

    for (const EDisplayMode mode : modes)
    {
        CheckModeSynchronization(mode, marker++);
    }
    CheckAnchoredZoom();

    std::printf("\n%s\n", GFailures == 0 ? "ALL TESTS PASSED" : "TESTS FAILED");
    return GFailures == 0 ? 0 : 1;
}
