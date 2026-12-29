"""Standalone ONE-G GIF editor with native file dialogs and USB write access."""
import base64
import json
import os
from pathlib import Path
import sys

from PySide6.QtCore import QFile, QIODevice, QObject, QStandardPaths, QUrl, Slot
from PySide6.QtWebChannel import QWebChannel
from PySide6.QtWebEngineCore import (
    QWebEnginePage, QWebEngineProfile, QWebEngineScript, QWebEngineSettings,
)
from PySide6.QtWebEngineWidgets import QWebEngineView
from PySide6.QtWidgets import QApplication, QFileDialog, QMainWindow, QMessageBox

from eye_gif_usb import ASSETS_CAPACITY, DEFAULT_BACKUP_DIR, EDITOR, FlashJobs, list_usb_devices

TITLE = "ONE-G 猫眼 GIF"


class UsbBridge(QObject):
    def __init__(self, jobs, parent):
        super().__init__(parent)
        self.jobs = jobs

    @Slot(result=str)
    def devices(self):
        try:
            return json.dumps(list_usb_devices(), ensure_ascii=False)
        except (ImportError, OSError) as error:
            return json.dumps({"error": str(error)}, ensure_ascii=False)

    @Slot(result=str)
    def status(self):
        return json.dumps(self.jobs.snapshot(), ensure_ascii=False)

    @Slot(str, str, str, str, str, result=str)
    def start(self, action, serial, target, encoded, layout):
        try:
            if len(encoded) > 4 * ((ASSETS_CAPACITY + 2) // 3):
                raise ValueError("文件大小无效。")
            data = base64.b64decode(encoded, validate=True) if encoded else None
            return json.dumps({"id": self.jobs.start_job(action, serial, target, data, layout)})
        except (ValueError, OSError, ImportError) as error:
            return json.dumps({"error": str(error)}, ensure_ascii=False)

    @Slot(int, result=str)
    def backupFile(self, job_id):
        try:
            image = self.jobs.backup_bytes(job_id)
            return json.dumps({"data": base64.b64encode(image).decode("ascii")})
        except ValueError as error:
            return json.dumps({"error": str(error)}, ensure_ascii=False)


def channel_script():
    source = QFile(":/qtwebchannel/qwebchannel.js")
    if not source.open(QIODevice.OpenModeFlag.ReadOnly):
        raise RuntimeError("找不到 Qt WebChannel 脚本。")
    javascript = bytes(source.readAll()).decode("utf-8")
    source.close()
    script = QWebEngineScript()
    script.setName("ONE-G desktop USB connection")
    script.setWorldId(QWebEngineScript.ScriptWorldId.MainWorld)
    script.setInjectionPoint(QWebEngineScript.InjectionPoint.DocumentCreation)
    script.setSourceCode(javascript + """
window.oneGDesktopBridge = new Promise((resolve, reject) => {
    if (!window.qt?.webChannelTransport) {
        reject(new Error('USB 通道初始化失败，请重新打开应用。'));
        return;
    }
    new QWebChannel(qt.webChannelTransport, channel => resolve(channel.objects.oneGUsb));
});
""")
    return script


class EditorPage(QWebEnginePage):
    def __init__(self, profile, editor_url, window):
        super().__init__(profile, window.view)
        self.editor_url = editor_url
        self.window = window
        self.settings().setAttribute(QWebEngineSettings.WebAttribute.LocalContentCanAccessRemoteUrls, False)

    def acceptNavigationRequest(self, url, _kind, is_main_frame):
        return is_main_frame and url == self.editor_url

    def javaScriptConfirm(self, _origin, message):
        return QMessageBox.question(
            self.window, "ONE-G · 确认操作", message,
            QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
            QMessageBox.StandardButton.No,
        ) == QMessageBox.StandardButton.Yes


class EditorWindow(QMainWindow):
    def __init__(self, jobs, editor=EDITOR):
        super().__init__()
        self.jobs = jobs
        self.save_dir = QStandardPaths.writableLocation(QStandardPaths.StandardLocation.DownloadLocation)
        self.setWindowTitle(TITLE)
        self.resize(1180, 950)
        self.setMinimumSize(440, 520)

        self.view = QWebEngineView(self)
        self.setCentralWidget(self.view)
        # The application owns the anonymous profile and it outlives this page.
        profile = QWebEngineProfile(QApplication.instance())
        profile.downloadRequested.connect(self.save_download)
        url = QUrl.fromLocalFile(str(Path(editor).resolve()))
        self.page = EditorPage(profile, url, self)
        self.view.setPage(self.page)

        self.bridge = UsbBridge(jobs, self.page)
        self.channel = QWebChannel(self.page)
        self.channel.registerObject("oneGUsb", self.bridge)
        self.page.setWebChannel(self.channel)
        self.page.scripts().insert(channel_script())
        self.page.loadFinished.connect(self.load_finished)
        self.page.load(url)

    def load_finished(self, ok):
        if not ok:
            QMessageBox.critical(self, TITLE, "无法打开编辑页面，请检查应用文件是否完整。")

    def save_download(self, request):
        suggested = Path(request.suggestedFileName()).name
        suffix = Path(suggested).suffix
        filter_text = {
            ".gif": "GIF 图片 (*.gif)",
            ".json": "编辑参数 (*.json)",
            ".bin": "ONE-G 资源备份 (*.bin)",
            ".ogeyes": "ONE-G 表情清单 (*.ogeyes)",
        }.get(suffix, "所有文件 (*)")
        filename, _ = QFileDialog.getSaveFileName(
            self, "保存 " + suggested, str(Path(self.save_dir) / suggested), filter_text,
        )
        if not filename:
            request.cancel()
            return
        path = Path(filename)
        if path.suffix.lower() != suffix:
            path = path.with_name(path.name + suffix)
        self.save_dir = str(path.parent)
        request.setDownloadDirectory(self.save_dir)
        request.setDownloadFileName(path.name)
        request.accept()

    def closeEvent(self, event):
        if self.jobs.snapshot()["running"]:
            event.ignore()
            QMessageBox.information(self, TITLE, "USB 操作正在进行，请等写入和校验结束后再关闭。")
        else:
            super().closeEvent(event)


def main():
    # pythonw and windowed builds can have no streams. esptool flushes stdout.
    for stream in ("stdout", "stderr"):
        if getattr(sys, stream) is None:
            setattr(sys, stream, open(os.devnull, "w", encoding="utf-8"))
    if sys.argv[1:] == ["--check"]:
        import esptool
        import hashlib
        from eye_gif_usb import ESPTOOL_VERSION
        page = EDITOR.read_bytes()
        if esptool.__version__ != ESPTOOL_VERSION or b'usb-flash-batch' not in page:
            raise RuntimeError("编辑器或 USB 组件版本不正确")
        print("ONE-G-GIF", hashlib.sha256(page).hexdigest(), "esptool", esptool.__version__)
        return 0
    # The small Canvas preview works in software on systems with older GPUs.
    os.environ.setdefault("QTWEBENGINE_CHROMIUM_FLAGS", "--disable-gpu")
    app = QApplication(sys.argv)
    app.setApplicationName(TITLE)
    if not EDITOR.is_file():
        QMessageBox.critical(None, TITLE, "找不到 eye_gif_studio.html，请完整解压工具包。")
        return 1
    try:
        window = EditorWindow(FlashJobs(DEFAULT_BACKUP_DIR))
    except RuntimeError as error:
        QMessageBox.critical(None, TITLE, str(error))
        return 1
    window.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
