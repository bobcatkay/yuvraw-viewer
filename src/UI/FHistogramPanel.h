#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "Image/FSourceHistogram.h"

/**
 * 直方图面板
 *
 * 后台按源图与有效参数计算，大图先发布分层采样预览，再替换为全量结果。
 * 统计传输函数前的源 RGB 码值，按实际有效位深分桶，绘制时汇总可见码值区间。
 */
class FHistogramPanel
{
public:
    FHistogramPanel();

    void Render();

    /// “清除全部数据”后把当前会话中的显示偏好同步恢复为默认值。
    void ResetPreferences();

    /**
     * 重新统计。传 nullptr 表示清空。
     * 调用方需在图像变化或色彩设置变化后主动调用。
     */
    void Rebuild(
        std::shared_ptr<const FImageData> ImageData,
        const FDisplaySettings& Display,
        EBayerPattern BayerPattern);

private:
    using FPlotBins = std::vector<float>;

    FPlotBins BuildDisplayBins(const FCodeHistogram& Histogram, int32_t PlotCount) const;
    /// Channel 为空时叠加四条曲线，否则绘制单通道柱状图。
    void RenderPlot(const char* Id, const FCodeHistogram* Channel = nullptr, uint32_t Color = 0);
    void RenderAxis() const;
    void RenderRangeCounts(const FCodeHistogram& Histogram, const char* Label) const;

    FSourceHistogramTask Task;

    /// 是否把四条曲线画在同一张图里
    bool bOverlay;

    /// 纵轴对数刻度：暗部/亮部的小峰在线性刻度下会被主峰压平
    bool bLogScale;
};
