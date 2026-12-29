"""Exercise the actual LAN session, lease, task slot and radio policy without hardware."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class LanDrive(unittest.TestCase):
    def test_drive_lease(self):
        board = Path(__file__).resolve().parents[1]
        source = (board/"one_g_lan.cc").read_text()
        def section(a,b):
            return source[source.index(a):source.index(b,source.index(a))]
        fixture = r"""
#include "one_g_control.h"
#include <array>
#include <cassert>
#include <atomic>
#include <charconv>
#include <cstring>
#include <functional>
#include <mutex>
#include <utility>
#define ESP_LOGW(...) ((void)0)
#define pdMS_TO_TICKS(n) (n)
using esp_timer_handle_t=int*;
using SemaphoreHandle_t=int;
using esp_err_t=int;
constexpr int ESP_OK=0,ESP_FAIL=-1,pdTRUE=1;
enum wifi_ps_type_t { WIFI_PS_NONE,WIFI_PS_MIN_MODEM };
wifi_ps_type_t radio=WIFI_PS_MIN_MODEM;
int esp_wifi_set_ps(wifi_ps_type_t mode){radio=mode;return 0;}
int esp_wifi_get_ps(wifi_ps_type_t* mode){*mode=radio;return 0;}
int64_t clock_us=10,alarm_us=0;
int64_t esp_timer_get_time(){return clock_us;}
int esp_timer_start_once(int*,int64_t delay){alarm_us=clock_us+delay;return 0;}
uint32_t esp_random(){static uint32_t seed=9;return seed+=2;}
void esp_fill_random(uint8_t* a,size_t n){memset(a,15,n);}
int xSemaphoreTake(int& done,int){return std::exchange(done,0);}
void xSemaphoreGive(int& done){assert(!done);done=1;}
namespace one_g_servo {
    constexpr int kWebDriveMs=400;
    struct Config{bool bluetooth=false;int pin=123456;};
    Config GetRemoteConfig(){return {};}
}
int executed=0;
std::string one_g_control::Execute(std::string_view text) {
    ++executed;return "OK "+std::string(text.substr(0,1));
}
struct Application {
    static Application& GetInstance(){static Application app;return app;}
    bool delayed=false;
    std::function<void()> callback;
    void Schedule(std::function<void()> f){if(delayed)callback=f;else f();}
};
struct httpd_req_t {
    size_t content_len=0;
    std::string pin="123456",key,token,body,result;
};
int Send(httpd_req_t* r,const char* text,const char* status="200 OK"){r->result=text;return 0;}
int httpd_req_get_hdr_value_str(httpd_req_t* r,std::string_view name,char* out,size_t size){
    auto s=name=="X-Drive"?r->token:name=="X-ONE-G-Key"?r->key:r->pin;
    if(s.size()+1>size)return -1;
    strcpy(out,s.c_str());return 0;
}
int httpd_req_recv(httpd_req_t* r,char* out,size_t len){memcpy(out,r->body.data(),len);return len;}
namespace {
""" + section("char session[","esp_err_t Send(") + section("esp_err_t Login(","void one_g_control::StartLan()") + r"""
int main(){
    httpd_req_t r;
    int timer=1;restore_timer=&timer;lan_running=true;
    auto run=[&](std::string cmd){
        r.body=cmd;r.content_len=cmd.size();Command(&r);return r.result;
    };
    assert(run("ARM")=="ERR LOGIN");
    r.content_len=0;r.pin="222222";Login(&r);assert(r.result=="ERR PIN");
    r.pin="123456";Login(&r);r.key=r.result;assert(r.key.size()==32);
    assert(run("D F 25")=="ERR EXPIRED" && !executed);
    r.token=run("ARM");assert(radio==WIFI_PS_NONE);
    for(int i=0;i<8;++i){clock_us+=290000;assert(run("D F 25")=="OK D");}
    assert(executed==8);
    RestorePower(nullptr);assert(radio==WIFI_PS_NONE && alarm_us>clock_us);
    assert(run("S")=="OK S");
    assert(run("D F 25")=="ERR EXPIRED" && executed==9);
    clock_us=alarm_us;RestorePower(nullptr);assert(radio==WIFI_PS_MIN_MODEM);
    r.token=run("ARM");clock_us+=400000;assert(run("D F 25")=="ERR EXPIRED");
    assert(one_g_control::LanPowerSave(false));
    clock_us=alarm_us;RestorePower(nullptr);assert(radio==WIFI_PS_NONE);
    r.token=run("ARM");
    auto& app=Application::GetInstance();
    app.delayed=true;
    assert(run("D F 25")=="ERR TIMEOUT");
    assert(run("S")=="ERR BUSY");
    clock_us+=900000;app.callback();app.delayed=false;
    assert(executed==9 && run("S")=="OK S" && executed==10);
    assert(run("D F 25")=="ERR EXPIRED");
    clock_us+=901000000;assert(run("ARM")=="ERR LOGIN");
}
"""
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp)/"drive"
            subprocess.run(["c++","-std=c++20","-I",board,"-x","c++","-","-o",exe],
                           input=fixture,text=True,check=True)
            subprocess.run([exe],check=True)
