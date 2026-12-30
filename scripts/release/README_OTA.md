# 静态 OTA 发布

ONE-G 板保留小智原版 OTA 的 JSON 响应格式，但为适配静态文件服务器，
使用 `GET /OTA/latest.json` 检查版本。其他板仍按原版逻辑向 OTA 地址
`POST` 系统信息。响应中的 `firmware.version` 和 `firmware.url`
用于判断和下载新固件。

ONE-G 板同时兼容 `{"version":"2.1.5","url":"http://.../xiaozhi.bin"}`
这种扁平静态清单；项目生成器仍默认输出小智原版的 `firmware` 包装格式。

主控版本来自根目录 `CMakeLists.txt` 中的 `PROJECT_VER`。生成器从 `build/xiaozhi.bin` 读取实际版本，V2.1.5 默认生成 `xiaozhi-v2.1.5.bin` 和 `latest.json`。静态 OTA 只更新主控应用。STC 扩展板和资源分区的升级方式见[更新记录](../../docs/ONE-G/doc/更新记录.md#选择升级方式)。

编译完成后，在项目根目录生成本地文件。该命令不会上传到服务器。

```bash
python3 scripts/release/generate_ota_manifest.py
```

如果服务器固定使用 `xiaozhi.bin` 这个文件名，执行：

```bash
python3 scripts/release/generate_ota_manifest.py --firmware-name xiaozhi.bin
```

默认输出：

```text
releases/ota/
├── latest.json
└── xiaozhi-v<firmware-version>.bin
```

将两个文件上传到与板型对应的目录。V2.1 使用：

```text
http://120.27.145.121:8090/xiaozhi/AI_Board_V2.1/CAA/OTA/
```

默认地址由 `CONFIG_ONE_G_OTA_URL` 控制，可在 `menuconfig` 的 `ONE-G S3CAM 4G`
菜单中修改 `ONE-G firmware OTA URL`。也可在设备配网页的「固件升级」中填写静态目录，
例如将末尾的 `CAA/OTA/` 换成 `CAA/4G/`，或直接填写完整的 `latest.json` 地址。
设备用 `GET` 读取清单。自定义目录经探测没有有效清单时，设备再按原地址尝试动态 OTA。

以下示例展示 V2.1.5 使用默认文件名时的版本字段和下载地址。

```json
{
  "firmware": {
    "version": "2.1.5",
    "url": "http://120.27.145.121:8090/xiaozhi/AI_Board_V2.1/CAA/OTA/xiaozhi-v2.1.5.bin",
    "force": 0
  }
}
```

生成器还会写入文件大小、SHA-256 和编译元数据，方便核对发布物。当前设备端仍依赖
ESP-IDF 在 OTA 写入结束时的镜像校验，不会比对 JSON 里的 `sha256`。

仅在需要所有设备强制重装该版本时使用 `--force`。可用 `--help` 修改固件路径、
输出目录、公网基础 URL 或发布文件名。

## 服务器要求

- `latest.json` 和 JSON 指向的 BIN 必须允许匿名 `GET`，不能返回
  `401` 或网页登录页。
- 使用 HTTP 时下载内容可能在传输中被替换。对生产设备，建议使用 HTTPS，
  并启用 ESP-IDF 的安全启动/签名固件校验。
- 小智原 OTA 响应还可以下发 `mqtt`、`websocket`、`activation` 和
  `server_time`。ONE-G 板的静态清单只负责固件升级；设备随后会向官方
  `https://api.tenclass.net/xiaozhi/ota/` 动态获取语音服务配置，因此静态
  `latest.json` 不需要包含 MQTT/WebSocket 凭据。
