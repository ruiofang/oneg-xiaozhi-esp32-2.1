"""Run the ESP-IDF NimBLE pairing preflight on the host, without a radio."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import unittest


class BlePairing(unittest.TestCase):
    def test_nimble_pairing_store(self):
        board = Path(__file__).resolve().parents[1]
        sdk = Path(os.getenv("IDF_PATH", Path.home()/"esp/v5.5.2/esp-idf"))
        nimble = sdk/"components/bt/host/nimble"
        host = nimble/"nimble/nimble/host"
        linux = nimble/"nimble/porting/examples/linux"
        if not (linux/"Makefile").exists():
            self.skipTest("Set IDF_PATH to the project's ESP-IDF 5.5.2 checkout")

        # In this IDF version the store check is compiled in even if the app
        # disables runtime bonding. Use the same function bodies as the target.
        port = (nimble/"port/include/esp_nimble_cfg.h").read_text()
        self.assertRegex(port, r"#define MYNEWT_VAL_BLE_SM_BONDING\s+\(1\)")
        sm = (host/"src/ble_sm.c").read_text()
        start = sm.index("static int\nble_sm_chk_store_overflow_by_type(")
        preflight = sm[start:sm.index("\n}", sm.index("\nble_sm_chk_store_overflow(",start))+2]
        self.assertIn("rc = ble_sm_chk_store_overflow(conn_handle);", sm)

        source = (board/"one_g_ble.cc").read_text()
        startup = source[source.index("    ble_hs_cfg.sm_io_cap"):source.index("    ble_svc_gap_init();")]
        settings = "\n".join(re.findall(r"^    ble_hs_cfg\.sm_\w+ = .*?;",startup,re.M))
        init = "\n".join(re.findall(r"^    ble_store_config_init\(\);",startup,re.M))
        fixture = r"""
#include <assert.h>
#include "host/ble_hs.h"
#include "host/ble_store.h"
extern void ble_store_config_init(void);
struct ble_hs_cfg ble_hs_cfg;
void ble_hs_lock(void) {}
void ble_hs_unlock(void) {}
void ble_hs_log_flat_buf(const void *data,int length) {}
static int ble_sm_num_procs(void) { return 0; }
""" + preflight + r"""
int main(void) {
""" + settings + r"""
    assert(ble_hs_cfg.sm_io_cap == BLE_SM_IO_CAP_DISP_ONLY);
    assert(ble_hs_cfg.sm_sc && ble_hs_cfg.sm_mitm && !ble_hs_cfg.sm_bonding);
    assert(ble_sm_chk_store_overflow(1) == BLE_HS_ENOTSUP);
""" + init + r"""
    assert(ble_sm_chk_store_overflow(1) == 0);
    assert(ble_hs_cfg.store_read_cb && ble_hs_cfg.store_write_cb && ble_hs_cfg.store_delete_cb);
}
"""
        # Use NimBLE's Linux include list with native word size. Only single
        # threaded lock, log and the number of concurrent pairings are stubbed.
        cflags = subprocess.check_output(
            ["make","-s","--no-print-directory","--eval=qa-flags: ; @echo $(CFLAGS)","qa-flags"],
            cwd=linux, text=True)
        flags = [arg for arg in shlex.split(cflags) if arg != "-m32"]
        flags += ["-DMYNEWT_VAL_BLE_GATT_CSFC_SIZE=1","-Desp_err_t=int","-DESP_OK=0",
                  "-include","stdlib.h","-ffunction-sections","-fdata-sections",
                  "-DMYNEWT_VAL_BLE_SM_BONDING=1","-DMYNEWT_VAL_BLE_STORE_MAX_BONDS=1",
                  "-DMYNEWT_VAL_BLE_STORE_MAX_CCCDS=2","-DMYNEWT_VAL_BLE_STORE_MAX_CSFCS=1",
                  "-DMYNEWT_VAL_BLE_STORE_CONFIG_PERSIST=0","-I",host/"store/config/include"]
        with tempfile.TemporaryDirectory() as d:
            tmp = Path(d)
            (tmp/"check.c").write_text(fixture)
            build = subprocess.run(
                ["cc",*flags,host/"src/ble_store.c",host/"src/ble_store_util.c",
                 host/"store/config/src/ble_store_config.c",tmp/"check.c",
                 "-Wl,--gc-sections","-o",tmp/"check"],cwd=linux, capture_output=True,text=True)
            self.assertEqual(build.returncode,0,build.stderr[-2000:])
            subprocess.run([tmp/"check"],check=True)
