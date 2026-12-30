// Included by the host build in test_inputs.py. ControlPort, Execute, Exchange,
// ReadReply, and the STC command parser all run their production implementations.
void check_lights() {
    using one_g_control::Execute;
    cfg = BuildDefaults();
    for (const auto& port : cfg.channels) {
        assert(port.light.effect == 1 && port.light.brightness == 30);
        assert(port.light.led_count == 60);
    }
    // Simulate a saved io1 configuration. Only unused placeholders migrate.
    cfg.channels[1].mode = cfg.channels[2].mode = PortMode::Rgb;
    for (auto& port : cfg.channels) port.light = {255, 128, 0, 0, 60, 0};
    cfg.channels[2].light = {255, 128, 0, 45, 16, 2};
    // Earlier NVS records used the same named channel fields as the web API.
    Json old(cJSON_Parse(SerializeConfig(cfg, true).get()), cJSON_Delete);
    cJSON *channels = cJSON_GetObjectItem(old.get(), "channels");
    for (int i = 0; i < 4; ++i) {
        for (auto* key : {"rise_ms", "fall_ms", "on_ms", "off_ms"})
            cJSON_DeleteItemFromObject(cJSON_GetArrayItem(channels,i), key);
    }
    cJSON_DeleteItemFromObject(cJSON_GetArrayItem(channels, 1), "effect");
    cfg = ParseConfig(JsonText(cJSON_PrintUnformatted(old.get()), cJSON_free).get(), true);
    auto& a = cfg.channels[0];
    auto& b = cfg.channels[1];
    auto& c = cfg.channels[2];
    assert(a.light.effect == 1 && a.light.brightness == 30);
    assert(!b.light.effect && !b.light.brightness);
    assert(c.light.breathe.on_ms == 1920 && c.light.breathe.off_ms == 1920);
    a.mode = PortMode::Rgb;
    InitializePorts();
    assert(stc.rgb_mask == 7 && stc.rgb[0].effect == 1 && stc.rgb[0].brightness == 30);
    assert(stc.rgb[1].brightness == 0 && stc.rgb[1].effect == 0);
    assert(stc.rgb[2].effect == 2 && !stc.rgb[2].on_ms && stc.rgb[2].brightness == 45);
    assert(CheckField(RequestRgb(3, nullptr), "off_ms", 100,30000) == 1920);

    c.light = {34,211,171,30,60,2,{650,1350},{200,800}};
    for (bool web : {true,false}) {
        auto data = SerializeConfig(cfg,web);
        assert(data && strlen(data.get()) <= kMaxConfigBytes);
        cfg = ParseConfig(data.get(), !web);
        assert(c.light.effect == 2 && c.light.breathe.on_ms == 650 && c.light.breathe.off_ms == 1350);
        assert(c.light.blink.on_ms == 200 && c.light.blink.off_ms == 800);
    }
    InitializePorts();
    auto& rgb = stc.rgb[2];
    assert(rgb.on_ms == 650 && rgb.off_ms == 1350);
    for (auto pair : {LightTiming{99,500}, {500,30001}, {200,299}}) {
        auto bad = cfg;
        bad.channels[2].light.blink = pair;
        try { ParseConfig(SerializeConfig(bad,false).get(),true); assert(false); }
        catch (const std::invalid_argument&) {}
    }
    auto partial = cJSON_GetArrayItem(channels, 0);
    cJSON_AddNumberToObject(partial, "rise_ms", 900);
    try { ReadLight(partial); assert(false); } catch (const std::invalid_argument&) {}
    assert(Execute("L 3322d3ab1e00c80320") == "OK L");
    assert(rgb.r==34 && rgb.g==211 && rgb.b==171 && rgb.brightness==30 && rgb.count==60);
    assert(rgb.effect==3 && rgb.on_ms==200 && rgb.off_ms==800);
    assert(Execute("T 3 500 1500") == "OK T");
    assert(rgb.effect==3 && rgb.on_ms==500 && rgb.off_ms==1500 && rgb.g==211);
    for (auto* cmd : {"T 3 100 300", "T 3 99 499", "T 3 1.5 800", "T 3 30001 500",
                      "L 3322d3ab6500c80320", "L 3322d3ab1e006400ff", "L 3322d3ab1e00c8032z",
                      "L 4322d3ab1e00c80320", "L 3122d3ab1e00c80320"}) {
        assert(Execute(cmd) == "ERR ARG");
        assert(rgb.effect==3 && rgb.on_ms==500 && rgb.off_ms==1500);
    }
    assert(Execute("L 3322d3ab1e00c80320\n")=="ERR SIZE");
    assert(Execute("L 32ffffff6475307530")=="OK L");
    assert(rgb.effect==2 && rgb.brightness==100 && rgb.on_ms==30000 && rgb.off_ms==30000);
    // Longest possible echo, adjacent to an asynchronous input event.
    wire = "{\"event\":\"io\",\"input_mask\":8,\"levels\":8,\"changed\":0}\n";
    auto previous=wire.size();
    const std::string query = "{\"cmd\":\"rgb_get\",\"id\":65535,\"channel\":3}\n";
    uart_write_bytes(1,query.data(),query.size());
    assert(wire.size()-previous == 127);
    assert(CheckField(ReadReply(65535), "on_ms", 100,30000) == 30000 && wire.empty());
    assert(Execute("L 3 ff8000 30 3")=="OK L" && rgb.effect==3 && rgb.off_ms==500);
    assert(Execute("L 3 ff8000 30 2")=="OK L" && rgb.effect==2 && !rgb.on_ms);
    assert(Execute("L 3 ff8000 30 1")=="OK L" && rgb.effect==1);
    assert(Execute("T 3 100 400")=="ERR ARG");
    assert(Execute("L 3 ff8000 30")=="OK L" && rgb.effect==0);
    assert(Execute("L 3 000000 0")=="OK L" && !rgb.brightness);
    LightTools voice;
    RegisterLights(voice);
    assert(voice.call("self.rgb.set", {{"channel",3}}));
    assert(rgb.effect==1 && rgb.brightness==30);
    assert(voice.call("self.rgb.set", {{"channel",3},{"r",255},{"g",0},{"b",0}}));
    assert(!rgb.effect && rgb.r==255 && !rgb.g && !rgb.b);
    assert(voice.call("self.rgb.set", {{"channel",3},{"r",255},{"effect",1}}));
    assert(rgb.effect==1);
    assert(voice.call("self.rgb.set", {{"channel",3},{"effect",2}}));
    assert(rgb.effect==2 && rgb.on_ms==650 && rgb.off_ms==1350);
    assert(voice.call("self.rgb.set", {{"channel",3},{"effect",3},{"on_ms",111},{"off_ms",666}}));
    assert(rgb.effect==3 && rgb.on_ms==111 && rgb.off_ms==666);
    assert(CheckField(voice.call("self.rgb.get", {{"channel",3}}),"off_ms",100,30000)==666);
    try {
        voice.call("self.rgb.set", {{"channel",3},{"effect",3},{"on_ms",500}});
        assert(false);
    } catch (const std::invalid_argument&) {}
    assert(rgb.on_ms==111 && rgb.off_ms==666);
    // Remote edits are temporary, even after a new boot.
    InitializePorts();
    assert(rgb.effect==2 && rgb.brightness==30 && rgb.on_ms==650 && rgb.off_ms==1350);
}
