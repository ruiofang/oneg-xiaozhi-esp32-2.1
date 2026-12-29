"""Exercise the ONE-G data interface with the IDF DMA sizing code and no hardware."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class FixedI2s(unittest.TestCase):
    def test_idle_wake_and_duplex_without_dma_reallocation(self):
        board = Path(__file__).resolve().parents[1]
        main = board.parents[1]
        codec = main.parent / "managed_components/espressif__esp_codec_dev"
        idf = Path(os.getenv("IDF_PATH", Path.home() / "esp/v5.5.2/esp-idf"))
        driver = idf / "components/esp_driver_i2s/i2s_common.c"
        if not driver.exists() or not (codec / "interface/audio_codec_data_if.h").exists():
            self.skipTest("Use an ESP-IDF 5.5.2 checkout with esp_codec_dev installed")
        src = driver.read_text()
        start = src.index("uint32_t i2s_get_buf_size(")
        sizing = src[start:src.index("\n}", start) + 2]
        counts = "\n".join(line for line in (main / "audio/audio_codec.h").read_text().splitlines()
                           if line.startswith("#define AUDIO_CODEC_DMA_"))
        with tempfile.TemporaryDirectory() as folder:
            work = Path(folder)
            (work / "driver").mkdir()
            for name in ("driver/i2s_std.h", "driver/i2s_tdm.h", "esp_check.h"):
                (work / name).touch()
            (work / "esp_err.h").write_text("""
#pragma once
enum { ESP_FAIL = -1, ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_NO_MEM, ESP_ERR_NOT_SUPPORTED,
       ESP_ERR_NOT_FOUND, ESP_ERR_INVALID_STATE };
""")
            (work / "esp_log.h").write_text("#define ESP_LOGI(...)\n#define ESP_LOGE(...)\n")
            (work / "sizes.h").write_text(counts + "\n" + sizing)
            exe = work / "reopen"
            includes = ["-I", work, "-I", board, "-I", codec / "include", "-I", codec / "interface"]
            # Exercise the real dispatch path in esp_codec_dev_open/read/write/close.
            obj = work / "device.o"
            subprocess.run(["gcc", "-std=c11", "-include", "stdlib.h", *includes,
                            "-c", codec / "esp_codec_dev.c", "-o", obj], check=True)
            subprocess.run(["g++", "-std=c++17", "-Wall", "-Werror", *includes, obj,
                            "-x", "c++", board / "tests/fixed_i2s.inc", "-o", exe], check=True)
            subprocess.run([exe], check=True)
