# 界面截图

截图由当前 `draw_app()`、真实封面缓存和 aino CPU 渲染器生成，使用
`tools/fixtures/ui.json` 中固定的公开推荐数据。详情剧集和搜索结果为演示数据；
不读取个人配置、历史记录或网盘凭据，也不发起视频播放。

`mobile-*.png` 是 Windows 上 390×844 逻辑像素的窄屏布局预览，**不是 Android 真机截图**。
桌面预览为 1280×800。字体由 Windows 字体回退决定，Android 字形可能不同。
`manifest.json` 记录尺寸、渲染后端和数据文件摘要。

Windows 下重建全部截图：

```powershell
python -m pip install Pillow
python tools/capture_ui.py
```

首次需要联网下载封面，后续复用 `build/ui-data/JuYing/poster_cache`。
`--refresh-data` 会更新公开推荐快照；默认使用固定快照。
`--original --output build/original-screenshots` 可生成原效果的对照截图。

| 页面 | 桌面 | 窄屏 |
|---|---|---|
| 首页 | [浅色](home.png)、[深色](home-dark.png) | [首页](mobile-home.png) |
| 榜单 | [榜单](charts.png) | [榜单](mobile-charts.png) |
| 搜索 | [搜索](search.png) | [搜索](mobile-search.png) |
| 详情与选集 | [详情](detail-play.png) | [详情](mobile-detail.png) |
| 网盘接入 | [网盘](cloud.png) | [网盘](mobile-cloud.png) |
| 收藏与记录 | [我的](library.png) | — |
| 设置 | [设置](settings.png) | [设置](mobile-settings.png) |
| 加载中且有历史记录 | [加载状态](loading-history.png) | [加载状态](mobile-loading-history.png) |
| 自动优选与手动选源（演示测速值） | [播放源](source-quality.png) | [播放源](mobile-source-quality.png) |
