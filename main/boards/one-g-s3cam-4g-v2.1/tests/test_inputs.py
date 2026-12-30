"""Exercise ESP control and STC protocol together, replacing only the hardware."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

BOARD = Path(__file__).resolve().parents[1]
PROJECT = BOARD.parents[2]
STC = PROJECT/"SERVO_STC32G12K128/SERVO_PWM_STC32G12K128"


class Inputs(unittest.TestCase):
    def test_controller(self):
        build = Path(os.getenv("BUILD_DIR", PROJECT/"build"))
        sdk = Path(os.getenv("IDF_PATH", Path.home()/"esp/v5.5.2/esp-idf"))
        json = sdk/"components/json/cJSON"
        if not (json/"cJSON.c").is_file() or not (build/"config/sdkconfig.h").is_file():
            self.skipTest("Build the ONE-G target first and set IDF_PATH")
        config = (BOARD/"one_g_servo_config.cc").read_text()
        servo = (BOARD/"one_g_servo.cc").read_text()
        mcp = (PROJECT/"main/mcp_server.h").read_text()
        def section(src, begin, end):
            return src[src.index(begin):src.index(end, src.index(begin))]
        # Host GCC 11 lacks constexpr std::string. The IDF build checks the
        # static_assert, while this fixture uses the same defaults at runtime.
        config = config.replace("constexpr DollConfig BuildDefaults", "DollConfig BuildDefaults")
        config = config.replace(section(config, "static_assert([]", "int ReadInt("), "")
        code = r"""
#include "sdkconfig.h"
#include "one_g_servo_config.h"
#include "one_g_control.h"
#include "one_g_foil.h"
extern "C" {
#include "servo_protocol.h"
}
#include <charconv>
#include <variant>
#include <functional>
#include <map>
#include <cassert>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <optional>
#include <memory>
#include <mutex>
#include <vector>
#include <tuple>
using namespace one_g_servo;
""" + section(config, "constexpr char kTag", "DollConfig LoadConfig") + section(
            config, "bool WriteRule", "esp_err_t SendJson") + r"""
namespace one_g_servo {
using nvs_handle_t=int;
constexpr int ESP_OK=0, ESP_ERR_INVALID_ARG=1, ESP_ERR_INVALID_STATE=2, ESP_ERR_INVALID_SIZE=3,
              ESP_ERR_NO_MEM=4, ESP_ERR_NVS_NOT_FOUND=5, NVS_READWRITE=1, NVS_READONLY=0;
static std::string committed, pending;
static bool fail_commit=false;
static size_t contiguous_bytes=4000;
constexpr int ESP_ERR_NVS_NOT_ENOUGH_SPACE=0x1105;
static int commits=0;
int nvs_open(const char*,int mode,int* handle) { *handle=mode;return ESP_OK; }
int nvs_get_str(int,const char*,char* buf,size_t* len) {
    if (committed.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (buf) {assert(*len>committed.size());memcpy(buf,committed.c_str(),*len);}
    *len=committed.size()+1;
    return ESP_OK;
}
int nvs_set_str(int,const char*,const char* text) {
    if (strlen(text)+1>contiguous_bytes) return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    pending=text;return ESP_OK;
}
int nvs_commit(int) {
    if (fail_commit) return 99;
    committed=pending; ++commits; return ESP_OK;
}
void nvs_close(int) {}
#define ESP_LOGW(...) ((void)0)
""" + section(config, "DollConfig LoadConfig", "bool WriteRule") + section(
            config, "DollConfig GetDollConfig", "esp_err_t SetReleaseAfterMotion") + r"""
}
DollConfig& cfg = State().config;
constexpr int kMaxMask=15, kUart=1;
using TickType_t = int;
#define pdMS_TO_TICKS(x) (x)
#define ESP_LOGW(...) ((void)0)
static int64_t now = 0;
int64_t esp_timer_get_time() {return ++now;}
unsigned esp_random(){return 32;}
std::string wire;
int drain_delay_us=0;
int uart_read_bytes(int, char* buf, size_t n, int) {
    if(n>1){now+=drain_delay_us;drain_delay_us=0;}
    n = std::min(n, wire.size());
    memcpy(buf, wire.data(), n);
    wire.erase(0,n);
    return n;
}
enum AppState { boot, kDeviceStateIdle, kDeviceStateListening, kDeviceStateSpeaking };
struct Application {
    static Application& GetInstance(){static Application a;return a;}
    AppState state=boot;
    int wake=0;
    AppState GetDeviceState(){return state;}
    void ToggleChatState(){++wake;}
};
struct Board {
    static Board& GetInstance(){static Board b;return b;}
    Board* GetDisplay(){return this;}
    std::string face;
    void SetEmotion(const char* name){face=name;}
};
std::vector<std::tuple<int,int,int>> moves;
cJSON* PositionServo(int i, int deg, bool enabled, std::optional<int> rest={}){
    assert(enabled); moves.emplace_back(i,deg,rest.value_or(999));return nullptr;
}
void EnsureServoUart(){}
ServoSettings stc{};
std::map<std::string,int> counts;
int uart_write_bytes(int, const char* line, size_t n) {
    char out[SERVO_RESPONSE_MAX];
    ServoUpdate update{};
    assert(n>1 && line[n-1]=='\n' && n-1<=SERVO_REQUEST_MAX);
    Json request(cJSON_ParseWithLength(line,n),cJSON_Delete);
    ++counts[cJSON_GetStringValue(cJSON_GetObjectItem(request.get(),"cmd"))];
    auto length=servo_process_request(&stc, (const unsigned char*)line, n-1, out, 0, &update);
    assert(length && length<=sizeof(out) && out[length-1]=='\n');
    wire.append(out,length);
    return n;
}
cJSON* MoveDoll(std::string_view,int){assert(false);return nullptr;}
""" + section(servo, "constexpr std::array<const char*, 5> kFields", "constexpr char kTag") + section(
            servo, "std::mutex uart_mutex", "void EnsureServoUart() {") + section(
            servo, "Json Exchange(", "cJSON* SendRequest") + section(
            servo, "int VibrationMask(", "int ReadEnableMask()") + section(
            servo, "cJSON* one_g_servo::ControlVibration(", "namespace {") + section(
            servo, "namespace {\n// Serialize voice", "void CenterActiveOneGDollMotion") + section(
            servo, "void ProcessInputs()", "cJSON* ReadAngles()") + r"""
""" + section(config, "int drive_token = 0;", "enum class PostKind") + r"""
""" + section(mcp, "enum PropertyType", "class McpTool") + r"""
using ReturnValue=cJSON*;
struct LightTools {
    using Handler = std::function<cJSON*(const PropertyList&)>;
    std::map<std::string,std::pair<PropertyList,Handler>> tools;
    void AddTool(std::string name, const char*, PropertyList p,Handler f) {
        tools.emplace(name, std::make_pair(p,f));
    }
    Json call(const char* name, std::map<std::string,int> fields) {
        auto [props,fn]=tools.at(name);
        for (auto& p:props) {
            if(fields.contains(p.name())) p.set_value(fields.at(p.name()));
            else assert(p.has_default_value());
        }
        return Json(fn(props),cJSON_Delete);
    }
};
void RegisterDrive(LightTools& server) {
    const auto config=GetDollConfig();
    if(config.car_mode) {
""" + section(servo, 'server.AddTool("self.car.move"', 'server.AddTool("self.rgb.set"') + r"""
}
void RegisterLights(LightTools& server) {
""" + section(servo, 'server.AddTool("self.rgb.set"', 'server.AddTool("self.io.get"') + r"""
}
#include "tests/light_protocol.inc"
#include "tests/drive_protocol.inc"
#include "tests/config_storage.inc"
void event(int level, int changed) {
    wire += "{\"event\":\"io\",\"input_mask\":6,\"levels\":"+std::to_string(level)+
            ",\"changed\":"+std::to_string(changed)+"}\n";
}
int main() {
    assert(!cfg.remote.bluetooth && cfg.remote.pin==123456 && cfg.car_speed==50);
    assert(!ActiveCarSpeed() && one_g_control::Execute("SPEED 50")=="ERR ARG");
    auto &a=cfg.channels[1], &b=cfg.channels[2];
    a.mode=b.mode=PortMode::Input;
    a.input={true,false,InputAction::Servo,4,45,0};
    b.input={false,true,InputAction::Loving};
    cfg.remote={true,785236};
    std::string web=SerializeConfig(cfg,true).get();
    assert(web.find("785236")==std::string::npos);
    assert(ParseConfig(web,false,cfg.remote).remote.pin==785236);
    assert(ParseConfig(web,true).remote.pin==123456);
    const auto saved=SerializeConfig(cfg,false);
    assert(strlen(saved.get()) < kMaxConfigBytes);
    cfg=ParseConfig(saved.get(),true);
    assert(cfg.remote.pin==785236 && cfg.remote.bluetooth);
    assert(a.input.target==4 && a.input.follow && b.input.high);
    auto reject=[](DollConfig bad){
        try { ParseConfig(SerializeConfig(bad,false).get(),true); assert(false); }
        catch (const std::invalid_argument&) {}
    };
    for(auto mode:{PortMode::Spin,PortMode::Input,PortMode::Rgb}){
        auto bad=cfg; bad.channels[3].mode=mode;reject(bad);
    }
    auto bad=cfg;bad.channels[2].input=a.input;reject(bad);
    bad=cfg;bad.channels[3].max_deg=40;reject(bad);
    bad=cfg;bad.remote.pin=123;reject(bad);
    monitor_uart=true;
    auto& app=Application::GetInstance();
    auto& face=Board::GetInstance().face;
    app.state=kDeviceStateIdle;
    event(6,0); ProcessInputs(); // AP remains passive even if idle
    assert(moves.empty() && face.empty());
    actions_enabled=true; ProcessInputs();
    assert(moves.size()==1 && moves.back()==std::make_tuple(3,0,999) && face.empty());
    event(0,6); ProcessInputs();
    assert(moves.size()==2 && moves.back()==std::make_tuple(3,45,999));
    event(0,6); ProcessInputs(); assert(moves.size()==2);
    wire=std::string(140,'x')+"\n{\"event\":\"io\",\"levels\":1}\n";
    event(6,6);
    wire+="{\"id\":8,\"ok\":true}\n{\"id\":9,\"ok\":true}\n";
    assert(ReadReply(9)); ProcessInputs();
    assert(face=="loving" && moves.back()==std::make_tuple(3,0,999));
    now+=2100000;ProcessInputs();assert(face=="neutral");
    b.input.action=InputAction::Wake;
    event(2,4);event(6,4);ProcessInputs();assert(app.wake==1);
    event(6,4);ProcessInputs();assert(app.wake==1);
    app.state=kDeviceStateSpeaking;
    event(2,4);event(6,4);ProcessInputs();assert(app.wake==1);
    app.state=kDeviceStateIdle;
    a.input.follow=false;a.input.rest_deg=-12;
    event(4,2);event(6,2);ProcessInputs();
    assert(moves.size()==4 && moves.back()==std::make_tuple(3,45,-12));
    assert(input_events.falls[1]==2 && input_events.rises[2]==3);
    event(0,0);ProcessInputs();assert(moves.size()==4 && app.wake==1);
    assert(!cfg.foil.enabled);
    one_g_foil::Detector pad;
    for(int i=0;i<25;++i) assert(!pad.Sample(10000,15));
    assert(!pad.Sample(10300,15) && !pad.Sample(10000,15)); // noise
    assert(!pad.Sample(10200,15) && pad.Sample(10200,15));
    for(int i=0;i<200;++i) assert(!pad.Sample(10100,15));
    assert(pad.down && pad.presses==1);
    assert(!pad.Sample(10000,15) && !pad.Sample(10000,15) && !pad.down);
    assert(!pad.Sample(10200,15) && pad.Sample(10200,15) && pad.presses==2);
    assert(!pad.Sample(0,15) && !pad.down && !pad.warmup);

    cfg.channels[0].mode=PortMode::Vibration;
    cfg.channels[0].vib_ms=260;
    cfg.foil.enabled=true;
    cfg.foil.input.action=InputAction::Happy;
    cfg.foil.input.vib_target=1;
    b.input.vib_target=1;
    for (bool labels:{true,false}){
        auto encoded=SerializeConfig(cfg,labels);
        assert(strlen(encoded.get())<kMaxConfigBytes);
        cfg=ParseConfig(encoded.get(),!labels,cfg.remote);
        assert(cfg.foil.enabled && cfg.foil.threshold==15 && cfg.foil.input.vib_target==1);
        assert(b.input.vib_target==1 && cfg.channels[0].vib_ms==260);
    }
    bad=cfg;bad.channels[0].vib_ms=31;reject(bad);
    bad=cfg;bad.channels[0].vib_ms=101;reject(bad);
    bad=cfg;bad.foil.threshold=0;reject(bad);
    bad=cfg;bad.foil.input.vib_target=4;reject(bad);
    bad=cfg;bad.foil.input=a.input;reject(bad);
    InitializePorts();
    using one_g_control::Execute;
    assert(stc.vib_mask==1 && Execute("CFG")=="CFG HIIP 0");
    assert(Execute("H 2 1")=="ERR ARG" && Execute("H 1 2")=="ERR ARG");
    assert(Execute("H 1 1")=="OK H" && Execute("H 1 0")=="OK H");
    counts.clear();
    actions_enabled=false;foil_pending=true;ProcessInputs(); // portal
    assert(!counts["vibrate"]);
    actions_enabled=true;ProcessInputs();
    event(4,4); ProcessInputs(); // high edge wakes and vibrates
    assert(counts["vibrate"]==1 && app.wake==2);
    event(4,4); ProcessInputs();
    assert(counts["vibrate"]==1);
    monitor_uart=false; foil_pending=true; ProcessInputs(); ProcessInputs();
    assert(counts["vibrate"]==2 && face=="happy");
    cfg.foil.input.vib_target=0;
    cfg.foil.input.action=InputAction::Wake;
    counts.clear();foil_pending=true;ProcessInputs();
    assert(counts.empty() && app.wake==3);
    check_lights();
    check_drive();
    check_storage();
}
"""
        with tempfile.TemporaryDirectory() as d:
            tmp = Path(d)
            (tmp/"esp_http_server.h").write_text("using esp_err_t=int;using httpd_handle_t=void*;\n")
            subprocess.run(["cc", "-c", json/"cJSON.c", "-o", tmp/"json.o"],check=True)
            subprocess.run(["cc", "-c", STC/"servo_protocol.c", "-o", tmp/"stc.o"],check=True)
            (tmp/"inputs.cc").write_text(code)
            subprocess.run(["c++","-std=c++20","-I",tmp,"-I",BOARD,"-I",build/"config","-I",json,
                            "-I",STC,tmp/"inputs.cc",tmp/"json.o",tmp/"stc.o","-o",tmp/"test"],check=True)
            subprocess.run([tmp/"test"],check=True)
