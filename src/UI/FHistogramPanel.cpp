#include "Core/FLocalization.h"
#include "FHistogramPanel.h"

#include "Core/FUserSettings.h"
#include "FUiScale.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <utility>

namespace
{
    constexpr double kPercentageScale = 100.0;
    constexpr int32_t kHistogramChannelCount = 4;
    constexpr float kHistogramPlotHeight = 80.0f;
    constexpr float kMinimumPlotExtent = 1.0f;
    constexpr float kBinCenterOffset = 0.5f;
    constexpr float kOverlayLumaLineThickness = 2.0f;
    constexpr float kOverlayColorLineThickness = 1.5f;
    constexpr float kGuideLineThickness = 1.0f;
    constexpr float kTooltipWrapCharacters = 28.0f;
    constexpr size_t kAxisLabelCapacity = 32;

    constexpr uint32_t kRedPlotColor = IM_COL32(220, 80, 80, 255);
    constexpr uint32_t kGreenPlotColor = IM_COL32(80, 200, 80, 255);
    constexpr uint32_t kBluePlotColor = IM_COL32(90, 130, 230, 255);
    constexpr uint32_t kLumaPlotColor = IM_COL32(160, 160, 160, 255);

    int64_t CountRange(const FCodeHistogram& Histogram, const FCodeHistogram::FCodeRange& Range)
    {
        const auto& bins = Histogram.GetBins();
        return std::accumulate(bins.begin() + Range.First, bins.begin() + Range.Last + 1, int64_t{0});
    }
}

FHistogramPanel::FHistogramPanel()
    : bOverlay(FUserSettings::GetHistogramOverlayEnabled())
    , bLogScale(FUserSettings::GetHistogramLogScaleEnabled())
{
}

void FHistogramPanel::ResetPreferences()
{
    bOverlay = FUserSettings::kDefaultHistogramOverlayEnabled;
    bLogScale = FUserSettings::kDefaultHistogramLogScaleEnabled;
}

void FHistogramPanel::Rebuild(
    std::shared_ptr<const FImageData> ImageData,
    const FDisplaySettings& Display,
    EBayerPattern BayerPattern)
{
    Task.SetInput(FSourceHistogramInput(std::move(ImageData), Display, BayerPattern));
}

FHistogramPanel::FPlotBins FHistogramPanel::BuildDisplayBins(
    const FCodeHistogram& Histogram, int32_t PlotCount) const
{
    // 高位深的全部码值先汇总到可见列，再转换纵轴；不能抽取少数码值导致窄面板漏峰。
    FPlotBins display = Histogram.BuildPlotBins(PlotCount);
    if (bLogScale)
    {
        for (float& value : display)
        {
            value = std::log10(value + 1.0f);
        }
    }
    return display;
}

void FHistogramPanel::RenderAxis() const
{
    char maximumLabel[kAxisLabelCapacity];
    std::snprintf(maximumLabel, sizeof(maximumLabel),
                  FLocalization::Text(EUiText::HistogramAxisCode), Task.GetResult().Red.GetMaxCode());
    const float startX = ImGui::GetCursorPosX();
    const float rightX = startX + ImGui::GetContentRegionAvail().x
        - ImGui::CalcTextSize(maximumLabel).x;

    ImGui::TextDisabled(FLocalization::Text(EUiText::HistogramAxisCode), 0);
    // 窄窗口下让末端标签换行，避免为了放刻度而撑出水平滚动区域。
    if (rightX >= startX + ImGui::GetItemRectSize().x + ImGui::GetStyle().ItemSpacing.x)
    {
        ImGui::SameLine();
        ImGui::SetCursorPosX(rightX);
    }
    ImGui::TextDisabled("%s", maximumLabel);
}

void FHistogramPanel::RenderRangeCounts(const FCodeHistogram& Histogram, const char* Label) const
{
    ImGui::PushTextWrapPos();
    if (Histogram.GetBelowRangeCount() > 0 || Histogram.GetAboveRangeCount() > 0)
    {
        ImGui::TextDisabled(FLocalization::Text(EUiText::HistogramOutOfRangeCounts), Label,
                            static_cast<long long>(Histogram.GetBelowRangeCount()),
                            static_cast<long long>(Histogram.GetAboveRangeCount()));
    }
    if (Histogram.GetInvalidCount() > 0)
    {
        ImGui::TextDisabled(FLocalization::Text(EUiText::HistogramInvalidCount), Label,
                            static_cast<long long>(Histogram.GetInvalidCount()));
    }
    ImGui::PopTextWrapPos();
}

void FHistogramPanel::RenderPlot(const char* Id, const FCodeHistogram* Channel, uint32_t Color)
{
    const ImVec2 plotSize(
        std::max(ImGui::GetContentRegionAvail().x, kMinimumPlotExtent),
        FUiScale::Apply(kHistogramPlotHeight));
    ImGui::InvisibleButton(Id, plotSize);
    if (!ImGui::IsItemVisible())
    {
        RenderAxis();
        return;
    }
    const bool bHovered = ImGui::IsItemHovered();
    const ImVec2 plotMin = ImGui::GetItemRectMin();
    const ImVec2 plotMax = ImGui::GetItemRectMax();
    const ImGuiStyle& style = ImGui::GetStyle();
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(plotMin, plotMax, ImGui::GetColorU32(ImGuiCol_FrameBg), style.FrameRounding);
    if (style.FrameBorderSize > 0.0f)
    {
        drawList->AddRect(plotMin, plotMax, ImGui::GetColorU32(ImGuiCol_Border),
                          style.FrameRounding, ImDrawFlags_None, style.FrameBorderSize);
    }

    const ImVec2 graphMin(plotMin.x + style.FramePadding.x, plotMin.y + style.FramePadding.y);
    const ImVec2 graphMax(plotMax.x - style.FramePadding.x, plotMax.y - style.FramePadding.y);
    const float graphWidth = graphMax.x - graphMin.x;
    const float graphHeight = graphMax.y - graphMin.y;
    if (graphWidth <= 0.0f || graphHeight <= 0.0f)
    {
        return;
    }

    const auto& histogram = Task.GetResult();
    const int32_t plotCount = std::clamp(static_cast<int32_t>(graphWidth), 1,
                                         static_cast<int32_t>(histogram.Red.GetBins().size()));
    const FCodeHistogram* channels[kHistogramChannelCount] = {
        Channel ? Channel : &histogram.Luma, &histogram.Red, &histogram.Green, &histogram.Blue
    };
    const uint32_t colors[kHistogramChannelCount] = {
        Channel ? Color : kLumaPlotColor, kRedPlotColor, kGreenPlotColor, kBluePlotColor
    };
    const EUiText labels[kHistogramChannelCount] = {
        EUiText::Luma, EUiText::HistogramRed, EUiText::HistogramGreen, EUiText::HistogramBlue
    };
    const int32_t channelCount = Channel ? 1 : kHistogramChannelCount;
    std::array<FPlotBins, kHistogramChannelCount> display;
    float scaleMax = 0.0f;
    for (int32_t channel = 0; channel < channelCount; ++channel)
    {
        display[channel] = BuildDisplayBins(*channels[channel], plotCount);
        scaleMax = std::max(scaleMax, *std::max_element(display[channel].begin(), display[channel].end()));
    }
    scaleMax = scaleMax > 0.0f ? scaleMax : 1.0f;

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool bHoveringGraph = bHovered
        && mouse.x >= graphMin.x && mouse.x <= graphMax.x
        && mouse.y >= graphMin.y && mouse.y <= graphMax.y;
    const float mouseRatio = std::clamp((mouse.x - graphMin.x) / graphWidth, 0.0f, 1.0f);
    const int32_t hoveredBin = std::min(static_cast<int32_t>(mouseRatio * plotCount), plotCount - 1);
    const float columnWidth = graphWidth / static_cast<float>(plotCount);

    drawList->PushClipRect(graphMin, graphMax, true);
    for (int32_t channel = 0; channel < channelCount; ++channel)
    {
        const ImU32 color = ImGui::GetColorU32(ImColor(colors[channel]).Value);
        if (Channel)
        {
            for (int32_t index = 0; index < plotCount; ++index)
            {
                const float top = graphMax.y - display[channel][index] / scaleMax * graphHeight;
                drawList->AddRectFilled(
                    ImVec2(graphMin.x + index * columnWidth, top),
                    ImVec2(graphMin.x + (index + 1) * columnWidth, graphMax.y),
                    bHoveringGraph && index == hoveredBin
                        ? ImGui::GetColorU32(ImGuiCol_PlotHistogramHovered) : color);
            }
        }
        else
        {
            std::vector<ImVec2> points(static_cast<size_t>(plotCount));
            for (int32_t index = 0; index < plotCount; ++index)
            {
                points[index] = ImVec2(
                    graphMin.x + (index + kBinCenterOffset) * columnWidth,
                    graphMax.y - display[channel][index] / scaleMax * graphHeight);
            }
            const float thickness = FUiScale::Apply(
                channel == 0 ? kOverlayLumaLineThickness : kOverlayColorLineThickness);
            if (plotCount == 1)
            {
                drawList->AddLine(ImVec2(graphMin.x, points[0].y),
                                  ImVec2(graphMax.x, points[0].y), color, thickness);
            }
            else
            {
                drawList->AddPolyline(points.data(), plotCount, color, ImDrawFlags_None, thickness);
            }
        }
    }
    if (bHoveringGraph)
    {
        const float guideX = graphMin.x + (hoveredBin + kBinCenterOffset) * columnWidth;
        drawList->AddLine(ImVec2(guideX, graphMin.y), ImVec2(guideX, graphMax.y),
                          ImGui::GetColorU32(ImGuiCol_PlotLinesHovered),
                          FUiScale::Apply(kGuideLineThickness));
    }
    drawList->PopClipRect();

    if (bHoveringGraph)
    {
        const auto range = histogram.Red.GetCodeRange(hoveredBin, plotCount);
        ImGui::BeginTooltip();
        if (range.First == range.Last)
        {
            ImGui::Text(FLocalization::Text(EUiText::HistogramCode), range.First);
        }
        else
        {
            ImGui::Text(FLocalization::Text(EUiText::HistogramCodeRange), range.First, range.Last);
        }
        ImGui::Separator();
        for (int32_t channel = 0; channel < channelCount; ++channel)
        {
            const auto count = static_cast<long long>(CountRange(*channels[channel], range));
            if (Channel)
            {
                ImGui::Text(FLocalization::Text(EUiText::HistogramCount), count);
            }
            else
            {
                ImGui::TextColored(ImColor(colors[channel]).Value,
                    FLocalization::Text(EUiText::HistogramChannelCount),
                    FLocalization::Text(labels[channel]), count);
            }
        }
        ImGui::EndTooltip();
    }
    RenderAxis();
}

void FHistogramPanel::Render()
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    const bool bVisible = ImGui::Begin(FLocalization::WindowTitle(EUiText::Histogram));
    ImGui::PopStyleColor();
    Task.Poll(bVisible);
    if (!bVisible)
    {
        ImGui::End();
        return;
    }
    const auto& histogram = Task.GetResult();
    if (Task.HasFailed())
    {
        ImGui::TextWrapped("%s", FLocalization::Text(EUiText::HistogramFailed));
    }
    if (histogram.SampleCount == 0)
    {
        if (!Task.HasFailed())
        {
            ImGui::TextUnformatted(FLocalization::Text(Task.HasImage()
                ? EUiText::HistogramComputing : EUiText::NoImageData));
        }
        ImGui::End();
        return;
    }

    if (ImGui::Checkbox(FLocalization::Text(EUiText::HistogramOverlay), &bOverlay))
    {
        FUserSettings::SetHistogramOverlayEnabled(bOverlay);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(FLocalization::Text(EUiText::HistogramLogScale), &bLogScale))
    {
        FUserSettings::SetHistogramLogScaleEnabled(bLogScale);
    }
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip(FLocalization::Text(EUiText::HistogramLogScaleHelp));
    }

    ImGui::PushTextWrapPos();
    ImGui::TextDisabled(FLocalization::Text(EUiText::HistogramSourceCodes),
                        histogram.Red.GetBitDepth(), histogram.Red.GetMaxCode());
    ImGui::PopTextWrapPos();
    if (ImGui::IsItemHovered())
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * kTooltipWrapCharacters);
        ImGui::TextUnformatted(FLocalization::Text(EUiText::HistogramSourceCodesHelp));
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    ImGui::PushTextWrapPos();
    if (histogram.IsPreview())
    {
        ImGui::TextDisabled(FLocalization::Text(EUiText::HistogramSampleCount),
                            static_cast<long long>(histogram.SampleCount),
                            kPercentageScale * static_cast<double>(histogram.SampleCount)
                                / static_cast<double>(histogram.PixelCount));
        if (!Task.HasFailed())
        {
            ImGui::TextDisabled("%s", FLocalization::Text(EUiText::HistogramComputing));
        }
    }
    else
    {
        ImGui::TextDisabled(FLocalization::Text(EUiText::HistogramFullCount),
                            static_cast<long long>(histogram.SampleCount));
    }
    ImGui::PopTextWrapPos();
    ImGui::Separator();

    if (bOverlay)
    {
        RenderPlot("##OverlayHistogram");
        RenderRangeCounts(histogram.Luma, FLocalization::Text(EUiText::Luma));
        RenderRangeCounts(histogram.Red, FLocalization::Text(EUiText::HistogramRed));
        RenderRangeCounts(histogram.Green, FLocalization::Text(EUiText::HistogramGreen));
        RenderRangeCounts(histogram.Blue, FLocalization::Text(EUiText::HistogramBlue));
    }
    else
    {
        ImGui::TextUnformatted(FLocalization::Text(EUiText::Luma));
        RenderPlot("##Luma", &histogram.Luma, kLumaPlotColor);
        RenderRangeCounts(histogram.Luma, FLocalization::Text(EUiText::Luma));
        ImGui::TextUnformatted(FLocalization::Text(EUiText::HistogramRed));
        RenderPlot("##R", &histogram.Red, kRedPlotColor);
        RenderRangeCounts(histogram.Red, FLocalization::Text(EUiText::HistogramRed));
        ImGui::TextUnformatted(FLocalization::Text(EUiText::HistogramGreen));
        RenderPlot("##G", &histogram.Green, kGreenPlotColor);
        RenderRangeCounts(histogram.Green, FLocalization::Text(EUiText::HistogramGreen));
        ImGui::TextUnformatted(FLocalization::Text(EUiText::HistogramBlue));
        RenderPlot("##B", &histogram.Blue, kBluePlotColor);
        RenderRangeCounts(histogram.Blue, FLocalization::Text(EUiText::HistogramBlue));
    }
    ImGui::End();
}
