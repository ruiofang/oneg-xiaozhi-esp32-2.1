#!/usr/bin/env python3
"""Run the actual compatibility driver's init/start/descriptor code on the host.

Only ESP-IDF includes are replaced by the stub definitions below. Descriptor
construction and allocation arithmetic are compiled from the shipping C file.
"""

import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile


STUBS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define IRAM_ATTR
#define MIN(a,b) ((a)<(b)?(a):(b))
#define MAX(a,b) ((a)>(b)?(a):(b))
#define SOC_GDMA_BUS_AHB 1
#define SOC_GDMA_TRIG_PERIPH_CAM0_BUS SOC_GDMA_BUS_AHB
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_DMA 2
#define DMA_DESCRIPTOR_BUFFER_OWNER_DMA 1
#define ESP_CAM_CTLR_DVP_DMA_DESC_BUFFER_MAX_SIZE 4092
#define GDMA_CHANNEL_DIRECTION_RX 0
#define GDMA_MAKE_TRIGGER(a,b) 0
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M 1
#define ESP_CACHE_MSYNC_FLAG_DIR_M2C 2
#define ESP_CACHE_MSYNC_FLAG_INVALIDATE 4
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_NO_MEM 2
#define ESP_LOGD(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_RETURN_ON_ERROR(expr, ...) do { int e_=(expr); if(e_)return e_; } while(0)
#define ESP_RETURN_ON_ERROR_ISR ESP_RETURN_ON_ERROR
#define ESP_RETURN_ON_FALSE_ISR(expr, err, ...) do { if(!(expr))return err; } while(0)
#define ESP_GOTO_ON_ERROR(expr, label, ...) do { ret=(expr); if(ret)goto label; } while(0)
#define ESP_GOTO_ON_FALSE(expr, err, label, ...) do { if(!(expr)){ret=err;goto label;} } while(0)
typedef int esp_err_t;
typedef void *gdma_channel_handle_t;
typedef struct { int direction; } gdma_channel_alloc_config_t;
typedef struct { bool auto_update_desc, owner_check; } gdma_strategy_config_t;
typedef struct { uint32_t max_data_burst_size; bool access_ext_mem; } gdma_transfer_config_t;
typedef struct descriptor {
    struct { unsigned size, length, err_eof, suc_eof, owner; } dw0;
    uint8_t *buffer;
    struct descriptor *next;
} esp_cam_ctlr_dvp_dma_desc_t;
typedef struct {
    gdma_channel_handle_t dma_chan;
    size_t size;
    esp_cam_ctlr_dvp_dma_desc_t *desc;
    size_t desc_count, desc_size, int_mem_align, ext_mem_align;
} esp_cam_ctlr_dvp_dma_t;
static uint8_t *external_begin;
static size_t external_size, requested_alignment;
static unsigned start_calls, sync_calls;
static bool sync_fail, expect_external;
static int esp_cache_get_alignment(int caps,size_t *a) { *a=4;return 0; }
static int gdma_new_ahb_channel(void *cfg,void **channel) { *channel=(void *)1;return 0; }
static int gdma_connect(void *channel,int trigger) { return 0; }
static int gdma_apply_strategy(void *channel,void *cfg) { return 0; }
static int gdma_config_transfer(void *channel,const gdma_transfer_config_t *cfg) {
    requested_alignment=cfg->max_data_burst_size;return 0;
}
static int gdma_get_alignment_constraints(void *channel,size_t *i,size_t *e) {
    *i=4;*e=requested_alignment;return 0;
}
static void *heap_caps_aligned_alloc(size_t alignment,size_t size,int caps) {
    void *p=NULL;
    assert(posix_memalign(&p,MAX(alignment,sizeof(void *)),size)==0);
    memset(p,0xA5,size);
    return p;
}
static void heap_caps_free(void *p) { free(p); }
static int gdma_disconnect(void *channel) { return 0; }
static int gdma_del_channel(void *channel) { return 0; }
static bool esp_ptr_external_ram(const void *p) {
    return external_begin && (uintptr_t)p >= (uintptr_t)external_begin &&
           (uintptr_t)p < (uintptr_t)external_begin + external_size;
}
static int esp_cache_msync(void *p,size_t size,int flags) {
    assert(p==external_begin && size<=external_size);
    assert(flags==ESP_CACHE_MSYNC_FLAG_DIR_M2C);
    ++sync_calls;
    return sync_fail ? ESP_ERR_INVALID_ARG : 0;
}
static int gdma_start(void *channel,intptr_t desc) {
    assert(sync_calls==(expect_external ? 1U : 0U));
    ++start_calls;return 0;
}
static int gdma_stop(void *channel) { return 0; }
static int gdma_reset(void *channel) { return 0; }
"""

TESTS = r"""
static void check_layout(size_t frame_size,size_t alignment,bool external) {
    esp_cam_ctlr_dvp_dma_t dma={0};
    assert(esp_cam_ctlr_dvp_dma_init(&dma,alignment,frame_size)==ESP_OK);
    void *allocation=NULL;
    assert(posix_memalign(&allocation,128,frame_size+128)==0);
    uint8_t *frame=allocation;
    external_begin=external ? frame : NULL;
    external_size=frame_size+128;
    expect_external=external;
    start_calls=sync_calls=0;
    assert(esp_cam_ctlr_dvp_dma_start(&dma,frame,frame_size)==ESP_OK);
    assert(start_calls==1);
    size_t effective_alignment=external ? alignment : 4;
    size_t offset=0,count=0;
    esp_cam_ctlr_dvp_dma_desc_t *d=dma.desc;
    while(d) {
        assert(count<dma.desc_count);
        assert(d==&dma.desc[count]);
        assert(d->buffer==frame+offset);
        assert((uintptr_t)d->buffer%effective_alignment==0);
        assert(d->dw0.size>0 && d->dw0.size<=4095);
        assert(d->dw0.size%effective_alignment==0);
        assert(d->dw0.length==0 && d->dw0.err_eof==0 && d->dw0.suc_eof==0);
        assert(d->dw0.owner==DMA_DESCRIPTOR_BUFFER_OWNER_DMA);
        offset+=d->dw0.size;
        assert(offset<=frame_size);
        d->dw0.length=d->dw0.size;
        if(!d->next)d->dw0.suc_eof=1;
        d=d->next;
        ++count;
    }
    assert(offset==frame_size);
    assert(esp_cam_ctlr_dvp_dma_get_recv_size(&dma)==frame_size);
    // Hardware-independent expectations for the 64-byte burst case.
    if(external && alignment==64) {
        assert(dma.desc[0].dw0.size==4032);
        assert(count==(frame_size==614400 ? 153 : 239));
        assert(dma.desc_count==count);
    }
    start_calls=sync_calls=0;
    assert(esp_cam_ctlr_dvp_dma_start(&dma,frame+1,frame_size)==ESP_ERR_INVALID_ARG);
    assert(esp_cam_ctlr_dvp_dma_start(&dma,frame,frame_size-1)==ESP_ERR_INVALID_ARG);
    assert(esp_cam_ctlr_dvp_dma_start(&dma,frame,0)==ESP_ERR_INVALID_ARG);
    assert(esp_cam_ctlr_dvp_dma_start(&dma,frame,frame_size+128)==ESP_ERR_INVALID_ARG);
    assert(esp_cam_ctlr_dvp_dma_start(&dma,NULL,frame_size)==ESP_ERR_INVALID_ARG);
    assert(start_calls==0 && sync_calls==0);
    size_t saved_count=dma.desc_count;
    dma.desc_count=1;
    assert(esp_cam_ctlr_dvp_dma_start(&dma,frame,frame_size)==ESP_ERR_INVALID_ARG);
    dma.desc_count=saved_count;
    assert(start_calls==0 && sync_calls==0);
    if(external) {
        sync_fail=true;
        assert(esp_cam_ctlr_dvp_dma_start(&dma,frame,frame_size)==ESP_ERR_INVALID_ARG);
        assert(sync_calls==1 && start_calls==0);
        sync_fail=false;
    }
    assert(esp_cam_ctlr_dvp_dma_deinit(&dma)==ESP_OK);
    free(frame);
    external_begin=NULL;
}
int main(void) {
    const size_t sizes[]={640*480*2,800*600*2};
    const size_t alignments[]={4,16,32,64,128};
    unsigned cases=0;
    for(size_t s=0;s<2;s++)for(size_t a=0;a<5;a++)for(int external=0;external<2;external++) {
        check_layout(sizes[s],alignments[a],external);
        ++cases;
    }
    puts("PASS: 20 actual-driver layouts; aligned coverage, descriptor capacity, pre-RX cache ordering and invalid-input rejection");
    return cases==20 ? 0 : 1;
}
"""


ORIGINAL_TEST = r"""
int main(int argc,char **argv) {
    assert(argc==2);
    const size_t frame_size=strtoul(argv[1],NULL,10);
    esp_cam_ctlr_dvp_dma_t dma={0};
    assert(esp_cam_ctlr_dvp_dma_init(&dma,64,frame_size)==ESP_OK);
    void *allocation=NULL;
    assert(posix_memalign(&allocation,128,frame_size)==0);
    // Original driver has no pre-RX cache operation; isolate the layout check.
    expect_external=false;
    assert(esp_cam_ctlr_dvp_dma_start(&dma,allocation,frame_size)==ESP_OK);
    unsigned unaligned=0;
    for(esp_cam_ctlr_dvp_dma_desc_t *d=dma.desc;d;d=d->next) {
        if((uintptr_t)d->buffer%64)++unaligned;
    }
    printf("Original driver: frame=%zu bytes, unaligned node addresses=%u\n",frame_size,unaligned);
    assert(esp_cam_ctlr_dvp_dma_deinit(&dma)==ESP_OK);
    free(allocation);
    return unaligned ? 1 : 0;
}
"""


def compile_test(source, tests, directory, name):
    source = re.sub(r"^#include[^\n]*\n", "", source, flags=re.MULTILINE)
    test = Path(directory) / f"{name}.c"
    binary = Path(directory) / name
    test.write_text(STUBS + source + tests)
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=gnu17", "-g", "-Wall", "-Wextra",
        "-Werror", "-Wno-unused-parameter", "-Wno-sign-compare",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        str(test), "-o", str(binary),
    ], check=True)
    return binary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--original", type=Path, help="also verify an original IDF 5.5.2 driver fails the alignment requirement")
    args = parser.parse_args()
    source = Path(__file__).with_name("esp_cam_ctlr_dvp_gdma.c").read_text()
    env = os.environ.copy()
    # LeakSanitizer cannot operate under the execution sandbox's ptrace.
    # Address/undefined-behavior checks remain enabled; tests free allocations.
    env["ASAN_OPTIONS"] = "detect_leaks=0"
    with tempfile.TemporaryDirectory(prefix="one-g-dvp-test-") as work:
        binary = compile_test(source, TESTS, work, "test_dma")
        subprocess.run([str(binary)], check=True, env=env)
        if args.original:
            original = compile_test(args.original.read_text(), ORIGINAL_TEST, work, "original_dma")
            for size in (640 * 480 * 2, 800 * 600 * 2):
                result = subprocess.run([str(original), str(size)], env=env)
                if result.returncode != 1:
                    raise RuntimeError(f"expected original driver's alignment rejection, got {result.returncode}")
            print("PASS: both original-driver frame sizes reproduce the unaligned descriptor regression")


if __name__ == "__main__":
    main()
