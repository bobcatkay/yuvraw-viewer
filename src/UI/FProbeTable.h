#pragma once

#include "Core/FLocalization.h"
#include "Image/FImageFormatDesc.h"
#include "Image/FImageSampler.h"

#include <array>
#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

/** 平铺探针与剪贴板共用已经配对、带单位的单元格，避免 UI 和复制各自推断差值。 */
struct FProbeTable
{
    struct FSource
    {
        const FPixelSample& Sample;
        const FFormatDesc& Desc;
        const FDisplaySettings& Display;
        EBayerPattern Pattern;
    };

    enum EColumn { Channel, MainValue, CompareValue, Difference, ColumnCount };
    using FRow = std::array<std::string, ColumnCount>;
    static constexpr EUiText Headers[ColumnCount] = {
        EUiText::ProbeChannel, EUiText::MainImage, EUiText::CompareImage, EUiText::Difference };
    std::vector<FRow> Rows;
    bool bHasUnpairedChannels = false;

    static std::string FormatHex(const FPixelSample& Sample)
    {
        const auto toByte = [](float Value) {
            constexpr float kByteMax = 255.0f;
            constexpr float kRoundNearest = 0.5f;
            return static_cast<unsigned int>(Value * kByteMax + kRoundNearest);
        };
        char buffer[sizeof("#RRGGBB")];
        std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X",
                      toByte(Sample.Rgb[0]), toByte(Sample.Rgb[1]), toByte(Sample.Rgb[2]));
        return buffer;
    }

    void Build(const FSource& Main, const FSource& Compare)
    {
        Rows.clear();
        Rows.reserve(Main.Sample.Count + Compare.Sample.Count + 1);
        for (int32_t i = 0; i < Main.Sample.Count; ++i)
        {
            Rows.push_back({ Label(Main, i), std::to_string(Main.Sample.Values[i]), "-", "-" });
        }

        // 采样器已将 NV21 等格式还原为逻辑通道。按含义匹配，保留另一侧独有的 Alpha 等分量。
        for (int32_t j = 0; j < Compare.Sample.Count; ++j)
        {
            const std::string value = std::to_string(Compare.Sample.Values[j]);
            int32_t i = 0;
            while (i < Main.Sample.Count && !CanSubtract(Main, i, Compare, j))
            {
                ++i;
            }
            if (i == Main.Sample.Count)
            {
                Rows.push_back({ Label(Compare, j), "-", value, "-" });
                continue;
            }
            const int32_t delta = Main.Sample.Values[i] - Compare.Sample.Values[j];
            Rows[i][CompareValue] = value;
            Rows[i][Difference] = (delta > 0 ? "+" : "") + std::to_string(delta);
        }
        bHasUnpairedChannels = Rows.size() != static_cast<size_t>(Main.Sample.Count)
            || Main.Sample.Count != Compare.Sample.Count;
        Rows.push_back({ "SDR RGB8", FormatHex(Main.Sample), FormatHex(Compare.Sample), "-" });
    }

    // 非重叠区仍用平铺表格。空侧既没有原始码值，也没有可用于显示或计算差值的 RGB。
    void BuildPartial(const FSource& Source, EColumn Side,
                      const std::string& MainFile, const std::string& CompareFile)
    {
        Rows.clear();
        bHasUnpairedChannels = false;
        Rows.push_back({ FLocalization::Text(EUiText::File), MainFile, CompareFile, "-" });
        for (int32_t i = 0; i < Source.Sample.Count; ++i)
        {
            Rows.push_back({ Label(Source, i), "-", "-", "-" });
            Rows.back()[Side] = std::to_string(Source.Sample.Values[i]);
        }
        Rows.push_back({ "SDR RGB8", "-", "-", "-" });
        Rows.back()[Side] = FormatHex(Source.Sample);
        Rows.back()[Side == MainValue ? CompareValue : MainValue] = FLocalization::Text(EUiText::ProbeOutOfBounds);
    }

    void AppendTsv(std::string& OutText) const
    {
        for (int32_t column = 0; column < ColumnCount; ++column)
        {
            OutText += FLocalization::Text(Headers[column]);
            OutText += column == Difference ? "\r\n" : "\t";
        }
        for (const FRow& row : Rows)
        {
            for (int32_t column = 0; column < ColumnCount; ++column)
            {
                OutText += row[column];
                OutText += column == Difference ? "\r\n" : "\t";
            }
        }
    }

private:
    static bool CanSubtract(const FSource& A, int32_t I, const FSource& B, int32_t J)
    {
        const std::string_view channel = A.Sample.Labels[I];
        if (A.Desc.ColorModel != B.Desc.ColorModel || channel != B.Sample.Labels[J]
            || A.Sample.GetComponentMaxValue(I) != B.Sample.GetComponentMaxValue(J))
        {
            return false;
        }

        // 两个 G 也可能属于不同的 CFA 相位，不能只检查分量名。RAW 读数在校正和插值之前取得。
        if (A.Desc.ColorModel == EColorModel::Bayer)
        {
            return A.Pattern == B.Pattern && A.Desc.BayerBlockSize == B.Desc.BayerBlockSize;
        }
        if (A.Desc.ColorModel == EColorModel::YUV &&
            (A.Display.ColorRange != B.Display.ColorRange || A.Display.ColorSpace != B.Display.ColorSpace))
        {
            return false;
        }
        // 曝光和色调映射只影响预览，Alpha 也不经过颜色编码。
        return channel == "A" || (A.Display.Transfer == B.Display.Transfer
            && A.Display.Primaries == B.Display.Primaries);
    }

    static std::string Label(const FSource& Source, int32_t Index)
    {
        std::string name = Source.Sample.Labels[Index];
        if (Source.Desc.ColorModel == EColorModel::Bayer)
        {
            constexpr const char* kPatterns[] = { "RGGB", "BGGR", "GRBG", "GBRG" };
            const size_t pattern = static_cast<size_t>(Source.Pattern);
            name = std::string(Source.Desc.BayerBlockSize > 1 ? "Quad " : "") +
                (pattern < std::size(kPatterns) ? kPatterns[pattern] : "?") + " " + name;
        }
        else if (Source.Desc.ColorModel == EColorModel::Gray)
        {
            name = FLocalization::Text(EUiText::ProbeGray);
        }
        else if (Source.Desc.ColorModel == EColorModel::YUV)
        {
            name += Source.Display.ColorRange == EColorRange::Full ? " Full" : " Limited";
        }

        // RGB10_A2 的 Alpha 只有 2 位，逐分量读取码值上限，不能用整图位深。
        const int32_t maximum = Source.Sample.GetComponentMaxValue(Index);
        int32_t bits = 0;
        for (int32_t value = maximum; value > 0; value >>= 1) { ++bits; }
        constexpr size_t kLabelBytes = 64;
        char label[kLabelBytes];
        std::snprintf(label, sizeof(label), FLocalization::Text(EUiText::ProbeCodeRange),
                      name.c_str(), bits, maximum);
        return label;
    }
};
