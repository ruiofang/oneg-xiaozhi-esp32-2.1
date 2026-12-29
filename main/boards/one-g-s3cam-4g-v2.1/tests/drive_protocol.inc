// Use the production controller, UART JSON and STC parser in test_inputs.py.
void check_drive() {
    using one_g_control::Execute;
    cfg = BuildDefaults();
    cfg.car_mode = true;
    cfg.car_speed = 65;
    cfg.remote.pin=794612;
    auto& c = cfg.channels;
    c[0].mode = c[1].mode = PortMode::Spin;
    c[0].spin = {Wheel::Left};
    c[1].spin = {Wheel::Right, true};
    c[2].mode = PortMode::Rgb;
    c[3].mode = PortMode::Input;
    ApplyModes(cfg);
    counts.clear();
    assert(Execute("CFG") == "CFG LRBI 65" && counts.empty());
    LightTools server;
    RegisterDrive(server);
    // Preserve the user's code and other settings. A speed edit alone must
    // never touch the UART, arm a car, or commit on every drive renewal.
    for(auto cmd:{"SPEED","SPEED 0","SPEED 101","SPEED 2 5","SPEED 5.0","SPEED -1"})
        assert(Execute(cmd)=="ERR ARG");
    assert(Execute("SPEED 65")=="OK SPEED 65" && commits==0);
    assert(Execute("SPEED 50")=="OK SPEED 50" && commits==1 && ActiveCarSpeed()==50);
    assert(LoadConfig().car_speed==50 && LoadConfig().remote.pin==794612);
    assert(Execute("CFG")=="CFG LRBI 50");
    fail_commit=true;
    assert(Execute("SPEED 82")=="ERR SAVE" && ActiveCarSpeed()==50 && LoadConfig().car_speed==50);
    fail_commit=false;
    Json request(cJSON_Parse(R"({"action":"speed","speed":28})"),cJSON_Delete);
    const Json response=WebDrive(request.get());
    assert(cJSON_GetObjectItem(response.get(),"speed")->valueint==28);
    assert(LoadConfig().car_speed==28 && !drive_token && ActiveCarSpeed()==28 && counts.empty());
    assert(Execute("SPEED 1")=="OK SPEED 1" && Execute("SPEED 100")=="OK SPEED 100");
    auto voice=[&](int speed=-1){
        auto [props,fn]=server.tools.at("self.car.move");
        for (auto& p:props) {
            if (p.name()=="direction") p.set_value(std::string("forward"));
            if (p.name()=="speed" && speed>=0) p.set_value(speed);
        }
        return Json(fn(props),cJSON_Delete);
    };
    assert(Execute("SPEED 35")=="OK SPEED 35");
    assert(cJSON_GetObjectItem(voice().get(),"speed")->valueint==35);
    assert(cJSON_GetObjectItem(voice(19).get(),"speed")->valueint==19);
    voice(0);
    assert(Execute("SPEED 65")=="OK SPEED 65");
    assert(LoadConfig().car_speed==65 && LoadConfig().remote.pin==794612);
    counts.clear();
    const int written=commits;
    assert(Execute("D F 65", {now+200000, false}) == "OK D");
    assert(stc.drive_mask == 3 && stc.drive_ticks == 20 + DRIVE_SETTLE_TICKS);
    assert(stc.pulse_us[0] == 1695 && stc.pulse_us[1] == 1305);
    for (int i=0; i<20; ++i) {
        now += 140000;
        assert(Execute("D B 45", {now+200000, true}) == "OK D");
    }
    assert(counts["ports_get"] == 1 && counts["drive"] == 21 && !counts["ports_set"]);
    assert(stc.pulse_us[0] == 1365 && stc.pulse_us[1] == 1635);
    assert(Execute("S") == "OK S" && stc.drive_ticks == DRIVE_SETTLE_TICKS);
    assert(Execute("D F 65", {now, false}) == "ERR EXPIRED");
    drain_delay_us = 210000;
    assert(Execute("D F 65", {now+200000, true}) == "ERR EXPIRED");
    assert(counts["drive"] == 21 && counts["ports_get"] == 1);
    // A reset during a press must not switch ports back to PWM on its own.
    stc.spin_mask = 0;
    stc.drive_ticks = 0;
    assert(Execute("D F 65", {now+200000, true}) == "ERR BOARD");
    assert(!stc.drive_ticks && !counts["ports_set"] && counts["stop"] == 2);
    assert(Execute("D F 65", {now+200000, false}) == "OK D");
    assert(counts["ports_set"] == 1 && stc.spin_mask == 3);
    assert(Execute("V 2 -15") == "ERR WHEEL");
    assert(Execute("S") == "OK S");
    c[2].mode = c[3].mode = PortMode::Spin;
    c[2].spin = c[1].spin;
    c[3].spin = c[0].spin;
    assert(Execute("CFG") == "CFG LRRL 65");
    assert(Execute("D R 80", {now+200000, false}) == "OK D");
    assert(stc.drive_mask == 15 && commits==written);
    for (auto us : stc.pulse_us) assert(us == 1740);
    assert(Execute("S") == "OK S");
    c[3].spin.wheel = Wheel::Independent;
    assert(Execute("V 4 -20", {now+200000, false}) == "OK V");
    assert(Execute("V 4 -30", {now+200000, true}) == "OK V");
    assert(stc.drive_mask == 8 && stc.pulse_us[3] == 1410);
    one_g_servo::StopDriveIfConfigured();
    assert(stc.drive_ticks == DRIVE_SETTLE_TICKS);
}
