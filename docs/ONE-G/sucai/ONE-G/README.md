# ONE-G 240×240 静态表情包

本目录是 ONE-G 素材当前位置：`docs/ONE-G/sucai/ONE-G`。
两份 `ONE-G Logo文件-*.jpg` 原始标志保持原样。

## 成品

- `generated/preview.html`：21 种表情的本地预览，按 240×240 原始像素显示，可下载单个 GIF。
- `generated/overview.png`：从最终 GIF 提取的全部表情总览。
- `generated/ONE-G表情包.zip`：全部 21 个单帧 GIF。
- 固件资源目录：`main/boards/common/one_g_assets/one_g_faces/`。
- 每个文件为 240×240、1 帧、纯黑背景的 GIF，规格与 nz 的固件表情一致。

此次重新制作了干净的静态原画，采用纯色图形；编码前清理近黑杂点和近白纹理，
一次缩放到 240×240，并关闭调色板抖色。未放大原来的 160×160 动画。
源原画及最终内置 imagegen 提示词保存在 `generated/expression_atlas.png` 和
`generated/imagegen_prompt.txt`。

原先的生成文件和 160×160 动画 ZIP 已归档到 `archive/animated_160/`，不参与固件打包。

## 配置

在项目目录运行 `idf.py menuconfig`：

`Xiaozhi Assistant → ONE-G S3CAM 4G → Eye rendering style → ONE-G logo emotions (ONE-G 静态表情包)`

保持 `Enable animated eye face` 启用（这是所有自定义表情共用的总开关，ONE-G 文件本身为静态），
并选择 `Flash Assets → Flash Default Assets`。

运行 `idf.py build flash`，同时更新应用和 assets：应用中 ONE-G 源尺寸已由 160 改为 240，
因此更新素材时也应更新应用。此次没有修改用户的 `sdkconfig` 或 `sdkconfig.old`。

21 种情绪名称沿用现有接口，未知名称、`idle`、`microchip_ai` 回落到 `neutral`。
继续沿用字幕开关、充电提示，以及 V2.1 的激活码、配网和 IP 提示。

## 重新生成

```bash
python3 scripts/one_g_faces/generate_one_g_faces.py
```

依赖 Python 3、FFmpeg、FFprobe，无需再次调用图像服务。
默认读取本目录 `generated/expression_atlas.png`，更新固件 GIF、预览、清单、总览及 ZIP。
原画为 7 列 × 3 行，顺序与脚本的 `EMOTIONS` 一致。实际裁切位置和对齐中心保存于
`generated/layout.json`，按原画的真实间隔裁切后统一留边，避免等分裁切带入邻图。
生成器要求每个原画格至少为 240×240，避免将低分辨率旧文件放大。

最终检查结果见 `generated/validation.json`。真机显示和烧录仍需在设备上验证。

## 本次验证

21 个 GIF 合计 140,848 字节（约 138 KiB）。全部为 240×240 单帧，不含循环扩展，四边最外侧像素均为纯黑。
使用项目原始解码器验证缓存开/关、首帧、结束后保留画面及重复 rewind，共 126 次解码，
与 Pillow 逐像素比对差异为 0，AddressSanitizer/UBSan 检查通过。

当前配置的完整 assets 包为 3,648,052 字节，9.5 MiB 分区剩余 6,313,420 字节。
资源索引与源文件内容、预览链接、ZIP 内容检查通过；V2.1 相关源文件语法检查通过。
未进行完整固件构建或真机烧录。
