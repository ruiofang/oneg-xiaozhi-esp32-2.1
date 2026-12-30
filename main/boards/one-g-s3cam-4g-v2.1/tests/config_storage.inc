// The portal and the flash record share validation, but only the latter may
// contain a private PIN and packed channel values.
void check_storage() {
    auto previous = BuildDefaults();
    previous.car_mode = true;
    previous.channels[0].mode = previous.channels[1].mode = PortMode::Spin;
    previous.channels[0].spin = {Wheel::Left, false, 1495, 275};
    previous.channels[1].spin = {Wheel::Right, true};
    previous.channels[2].custom_name = "右臂";
    previous.foil.enabled = true;
    Json legacy(cJSON_Parse(SerializeConfig(previous, true).get()), cJSON_Delete);
    cJSON_AddNumberToObject(legacy.get(), "control_pin", 794612);
    committed = JsonText(cJSON_PrintUnformatted(legacy.get()), cJSON_free).get();
    cfg = LoadConfig();
    assert(cfg.remote.pin == 794612 && cfg.channels[0].spin.stop_us == 1495);

    auto edit = cfg;
    edit.foil.input.vib_target = 3;
    edit.channels[2].mode = PortMode::Vibration;
    edit.channels[3].mode = PortMode::Rgb;
    const std::string web = SerializeConfig(edit, true).get();
    assert(web.find("794612") == std::string::npos && web.find("\"v1\"") == std::string::npos);
    edit = ParseConfig(web, false, GetRemoteConfig());
    const auto saved = SerializeConfig(edit, false);
    contiguous_bytes = 1024;
    assert(committed.size() > contiguous_bytes);
    assert(!SaveConfigLocked(State(), edit, saved.get()));
    const auto restored = LoadConfig();
    assert(restored.remote.pin == 794612 && restored.foil.threshold == 15);
    assert(restored.foil.input.action == InputAction::Report && restored.foil.input.vib_target == 3);
    assert(restored.channels[3].light.led_count == 60 && restored.channels[3].light.brightness == 30);
    assert(restored.channels[3].light.effect == 1 && web == SerializeConfig(restored, true).get());
    try { ParseConfig(committed); assert(false); }  // Reject the deeper NVS schema over HTTP.
    catch (const std::invalid_argument&) {}

    contiguous_bytes = 64;
    assert(SetCarSpeed(27) == ESP_ERR_NVS_NOT_ENOUGH_SPACE);
    assert(ActiveCarSpeed() == edit.car_speed && LoadConfig().car_speed == edit.car_speed);
    assert(LoadConfig().remote.pin == 794612);
    Json damaged(cJSON_Parse(committed.c_str()), cJSON_Delete);
    auto* first = cJSON_GetArrayItem(cJSON_GetObjectItem(damaged.get(), "channels"), 0);
    cJSON_DeleteItemFromArray(cJSON_GetObjectItem(first, "v1"), 0);
    committed = JsonText(cJSON_PrintUnformatted(damaged.get()), cJSON_free).get();
    assert(LoadConfig().remote.pin == 0);
    edit.remote.pin = 0;
    committed = SerializeConfig(edit, false).get();
    assert(LoadConfig().remote.pin == 0);
}
