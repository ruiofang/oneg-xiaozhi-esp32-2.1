# ONE-G 公共表情资源

本目录存放 `one-g-s3cam-4g-v2.1` 的表情和眼睛资源。
两板显示驱动、引脚配置和控制逻辑仍保留在各自目录。

| 目录 | 内容 | 使用方式 |
| --- | --- | --- |
| `cat_eye_gifs/` | 矢量猫眼导出的单眼、双眼 GIF，各 33 种 | V2.1 选择 GIF 动态猫眼时打包对应布局 |
| `nezha_faces/` | 21 种 240×240 单帧哪吒 GIF | 选择哪吒时打包到 assets |
| `one_g_faces/` | 21 种 240×240 单帧 ONE-G GIF | 选择 ONE-G 时打包到 assets |
| `eye_data/160/` | 160 屏幕位图眼睛头文件和预览 | 由位图显示头文件引用 |
| `eye_data/240/` | 240 屏幕位图眼睛头文件和预览 | 由位图显示头文件引用 |

`main/CMakeLists.txt` 按所选风格打包对应的一套 GIF。GIF 文件名及内部资源名称保持不变。
位图资源通过已有的 `boards/common` 包含目录引用 `one_g_assets/eye_data/...`。

在项目根目录运行以下命令，生成结果默认写入本目录：

```bash
python3 scripts/one_g_faces/generate_one_g_cat_eye_gifs.py
./scripts/one_g_faces/generate_one_g_nezha_faces.sh
python3 scripts/one_g_faces/generate_one_g_faces.py
```

素材源文件保留在 `docs/ONE-G/sucai/`；ONE-G 预览及下载包在
`docs/ONE-G/sucai/ONE-G/generated/`。位图生成工具为
`docs/ONE-G/tools/eye_data_generator.py`，其内置参考数据也从本目录读取。
猫眼 GIF 导出需要工程已下载的 LVGL 和字体组件、CMake、主机 C/C++ 编译器和 Python Pillow。

修改共享资源会同时影响两种 ONE-G 板型。更新 GIF 后需重新构建并烧录 assets；
更新位图头文件后需重新编译应用。迁移本身没有改变任何资源文件的内容。
