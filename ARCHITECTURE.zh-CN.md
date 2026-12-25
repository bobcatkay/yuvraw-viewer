[English](ARCHITECTURE.md) | 简体中文

# YUVRaw 架构

YUVRaw 是 C++17 / MSVC v145 的 Windows 桌面程序。窗口由 GLFW 管理，界面使用 Dear ImGui docking，渲染最低请求 OpenGL 3.3 core。GLAD 生成文件暴露更多 API，不代表应用要求 OpenGL 4.6。构建入口是 `YUVRaw.sln`，依赖版本和配方由 vcpkg 清单及源码锁固定。

## 模块职责

| 目录 / 模块 | 职责 |
|---|---|
| `Application.cpp`、`Core/FApplication` | WinMain、生命周期、事件循环、拖放入口、显式关闭 |
| `Core/FWindow`、`FRenderer`、`FUiResources` | GLFW/GL 上下文、ImGui、字体/DPI、帧渲染；基于程序目录的资源定位与用户目录的布局持久化 |
| `Core/FLocalization`、`FUiText.inl` | 中英文 UI 资源与翻译无关的固定窗口 ID；默认英文 |
| Core/FMainDockSpace | 面板布局、主图/对比图/差值图协调、快捷键与用户意图路由 |
| `Core/FImageDocument` | 单幅图的路径、加载参数、显示设置、CPU 像素与 GPU 纹理 |
| `Core/FAsyncImageLoader`、`FAsyncJob` | 有界异步加载，后台差值/导出，主线程提交结果 |
| `Core/FUserSettings`、`FImageConfigCache` | 跨会话设置及有界图片属性 LRU；`FDirectoryImagePropertyHistory` 只保存当前会话目录偏好 |
| `Image/FImageFormatDesc` | 格式、平面几何、stride、位深、采样布局、可编辑属性的描述表 |
| `Image/FRawImageLoader` | 无头 RGB/灰度/YUV/Bayer 首帧读取，packed RAW 解包及字节序转换 |
| `Image/FWicImageLoader`、`FDngImageLoader` | 常规图片首帧解码、LibRaw DNG 解码 |
| `Image/FImageLimits` | 尺寸、像素数、单帧字节数与防溢出算术 |
| `Image/FColorTransform`、`FImageSampler` | CPU 色彩参考实现、源 RGB 采样、像素探针、SDR RGB8 转换 |
| `Image/FCodeHistogram.h` | 纯逻辑头文件：完整位深分桶、越界计数及保留全部计数的绘图聚合 |
| `Image/FImageCompare`、`FImageExporter`、`FWebpEncoder` | 差值和统计、SDR RGB8 导出、自研 VP8L 无损编码 |
| `UI/` | 文件浏览、查看器、属性、直方图、对比、导出、主题、图标和提示 |
| `gl/FTexture`、`FTextureData` | 单纹理资源、按格式表建立和上传多平面纹理 |
| `gl/FShader`、`FShaderManager`、`FShaders.h` | GLSL 源码、按格式首次使用编译并缓存 |
| `Core/FHdrDisplay`、`FHdrPresenter` | 显示器 HDR 能力、GL/D3D11 互操作及 scRGB 呈现 |
| `tests/`、`tools/` | 公共回归、发布验证、源码与许可交付 |

磁盘目录为 `src/gl/`；现有项目文件中的 `src\GL\` 与它在 Windows 上指向相同位置。

## 从打开文件到显示

```mermaid
flowchart LR
    Input[菜单 / 拖放 / 文件列表 / 命令行] --> Dock[FMainDockSpace]
    Dock --> Request[路径与参数快照 / 请求代际]
    Request --> Loader[FAsyncImageLoader]
    Loader --> Factory[FImageLoaderFactory]
    Factory --> RAW[FRawImageLoader]
    Factory --> WIC[FWicImageLoader]
    Factory --> DNG[FDngImageLoader / LibRaw]
    RAW --> Pixels[FImageData]
    WIC --> Pixels
    DNG --> Pixels
    Pixels --> Upload[共享 GL Context 上传 / 主线程回退]
    Upload --> Commit[主线程同时提交像素与纹理]
    Commit --> Document[FImageDocument]
    Document --> Viewer[FImageViewer / GLSL]
    Document --> CPU[探针 / 直方图 / 差值 / 导出]
```

自描述图片优先使用文件头；裸图综合显式参数、图片缓存、目录偏好和文件名候选，所有入口复用相同解析规则。文件列表可根据当前对比槽位替换对应图像；菜单、最近文件和系统拖放保持打开主图的语义。

加载邮箱只保留一个执行中请求和一个最新待处理请求。新请求递增代际；过期解码不得覆盖新图。后台上传创建新纹理，在共享 Context 中 `fence + flush` 后交给主线程零等待轮询。函数表不一致或共享 Context 不可用时，退回后台解码、主线程上传。CPU 像素和纹理同一时刻换代，加载期间仍显示旧图。

加载失败时，查看器清空对应槽位的画布，重置图像来源并释放该槽位持有的 CPU 像素和 GPU 纹理。属性面板保留失败文件的路径和参数，用户可修正参数并点击错误信息下方的“重试”。对比图加载失败时，有效主图仍正常显示。空工作区收到的第一张对比图会作为主图打开。

后台差值和导出期间延后提交新文档。工作线程不操作 ImGui 或面板对象。差值计算对两图统一使用主图的 RGB8 转换参数。修改这些参数会清除差值图和统计，增益只影响可视化。平铺探针和剪贴板共用一份表格，仅对含义和量程一致的原始分量求差。

## 格式与色彩

`FImageFormatDesc` 同时驱动帧字节数、平面尺寸、纹理格式、着色器选择及属性面板。新增枚举必须追加，保留已持久化的数值；UI 展示顺序独立配置。packed RAW 在加载时解包为内部 Bayer16，字节序转换也在读取阶段完成。

YCbCr 矩阵、原色和传输函数是三个独立属性，不能由位深互相推断。CPU `FColorTransform` 与 GLSL `FShaders.h` 共用解码和各色彩阶段的数学约定，只有同一取样域、同一输出目标的结果才应保持一致。`FPixelSample::Rgb` 为探针色块、差值与导出提供 SDR 预览值；`SourceRgb` 在 YUV 范围还原和矩阵转换后、传输函数、曝光、映射与裁剪前保留源码值。Bayer 在传感器码值域做双线性去马赛克。DNG 由 LibRaw 使用元数据处理成 sRGB RGBA8。

直方图统一使用 `SourceRgb`，保留 HLG/PQ 编码。`GetSourceBitDepth()` 决定 `0..2^depth-1` 的完整码值桶：P010 按 10 位而非 16 位容器统计；可配置 RAW 按有效位深；RGB10_A2 的 RGB 按 10 位，独立的 2 位 alpha 不影响范围；已经解码为 RGBA8 的图像按 8 位统计。Luma 是源编码值的亮度代理，YUV 使用所选矩阵系数，不是 nit 亮度。

`FSourceHistogramTask` 在后台读取图像的只读快照。超过 25 万像素时，面板先显示可复现的分层采样预览和采样比例，全量统计完成后自动替换预览。换图或修改源码值的解读参数会取消旧计算。调整曝光等仅影响显示的参数时，统计继续运行。

`FCodeHistogram` 使用 64 位整数统计全部码值桶，将低于和高于范围的计数单列。面板按可见宽度汇总每个码值区间内的所有桶，再应用可选的纵轴对数刻度。悬浮提示显示真实码值区间及未经对数变换的采样点数。

导出当前图片时，系统会核对打开弹窗时选中的像素快照。从文件列表导出时复用查看器的解码和 RAW 校正规则，可选择整批套用主图参数。写入前先为所有输入和输出预留路径，即使开启覆盖也会自动避让冲突。

导出先转为 SDR RGB8，按所选角度旋转，再等比例重采样并编码。缩小时按覆盖面积加权并使用 64 位累加，放大时使用双线性插值。输出不保留输入 alpha、传感器位深和 HDR 元数据。

## HDR 与资源生命周期

HDR 主窗口通过 fp16 FBO 合成整帧，使用 `WGL_NV_DX_interop2` 共享纹理给 D3D11，再通过 scRGB 交换链呈现。呈现层、显示器能力与用户启用意愿分别管理；失败回退 SDR，独立 ImGui 视口也按 SDR 处理。实际 HDR 显示正确性需要支持该通路的硬件，fp16 GPU 数值测试不能替代显示器验收。

关闭顺序由应用显式执行：停止后台加载并等待任务 → 销毁文档/DockSpace → 清空 shader → 清空 loader → 销毁 Renderer/HDR/ImGui → 销毁主窗口/GLFW → 关闭日志。GL 资源必须在对应上下文仍有效时销毁，不能依赖静态对象的隐式析构顺序。

## 扩展与验证

- 新格式：追加枚举及描述，补 CPU 几何/采样测试和 GPU 格式测试；需要新文件解码器时再扩展工厂。
- 新面板：明确文档目标与回调边界；注册中英文资源，面板标题与 DockBuilder key 使用同一稳定窗口 ID。
- 色彩改动：CPU 与 GLSL 同步，运行色彩参考与 fp16 GPU 对照。
- 新源码：显式加入 `.vcxproj` 与 `.filters`，同步源码交付白名单。

完整命令见[构建与测试](docs/BUILDING.zh-CN.md)。内部工作指引位于 `.agents/skills/yuvraw/references/`，公开开发流程不依赖安装任何 AI 工具。
