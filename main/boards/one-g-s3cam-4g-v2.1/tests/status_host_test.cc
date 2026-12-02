#include "status_fixture.h"
#include "one_g_face_status.h"
#include "production_methods.inc"

inline void ExpectVisible(const FixtureFields& display, bool visible) {
    Check(!display.face_status_box_->hidden == visible, "unexpected badge visibility");
}

// The same acceptance scenarios exercise both real display implementations.
template<class Display> void RunCases(const char* name) {
    auto& app = Application::GetInstance();
    for (const bool listening : {false, true}) {
        ResetFixture();
        Display display;
        app.state = listening ? kDeviceStateListening : kDeviceStateIdle;
        const auto* text = listening ? Lang::Strings::LISTENING : Lang::Strings::STANDBY;
        display.SetStatus(text);
        ExpectVisible(display, true);
        Check(display.status_timeout_timer_->period == 3000, "badge must last 3000 ms");
        Check(app.sounds.empty(), "audio must be deferred outside LVGL");
        app.Drain();
        Check(app.sounds.size() == 1, "initial status must sound exactly once");
        Check(app.sounds.front() == (listening ? "popup" : "success"), "wrong status sound");
        const auto* original_timer = display.status_timeout_timer_;
        Advance(2999);
        ExpectVisible(display, true);
        display.SetStatus(text);
        Check(display.status_timeout_timer_ == original_timer, "duplicate status restarted timer");
        Check(app.tasks.empty(), "duplicate status queued a second sound");
        Advance(1);
        ExpectVisible(display, false);
        Check(display.status_timeout_timer_ == nullptr, "expired timer pointer not cleared");
        display.SetStatus(text);
        ExpectVisible(display, false);
        Check(app.tasks.empty(), "expired duplicate status replayed sound");
    }
    ResetFixture();
    {
        Display display;
        display.SetStatus(Lang::Strings::STANDBY);
        auto* old_timer = display.status_timeout_timer_;
        auto old_token = display.status_sound_token_;
        Advance(1000);
        app.state = kDeviceStateListening;
        display.SetStatus(Lang::Strings::LISTENING);
        Check(old_timer->deleted, "state change retained old timer");
        Check(!old_token->load(), "state change did not cancel old sound");
        old_timer->callback(old_timer); // Simulated stale callback must be ignored.
        ExpectVisible(display, true);
        app.Drain();
        Check(app.sounds == std::vector<std::string>{"popup"}, "stale state sound played");
        Advance(2999);
        ExpectVisible(display, true);
        Advance(1);
        ExpectVisible(display, false);
    }
    ResetFixture();
    {
        Display display;
        display.ShowNotification("版本信息", 9000);
        display.SetStatus(Lang::Strings::STANDBY);
        ExpectVisible(display, false);
        Check(!display.status_timeout_timer_ && app.tasks.empty(), "covered status started early");
        Advance(8999);
        Check(!display.status_timeout_timer_, "notification cover consumed status lifetime");
        Advance(1);
        ExpectVisible(display, true);
        Check(display.status_timeout_timer_->deadline == 12000, "timer not relative to first visibility");
        app.Drain();
        Check(app.sounds == std::vector<std::string>{"success"}, "uncovered status did not sound once");
        Advance(3000);
        ExpectVisible(display, false);
    }
    ResetFixture();
    {
        Display display;
        display.SetChatMessage("activation", "123456");
        display.SetStatus(Lang::Strings::STANDBY);
        Advance(10000);
        ExpectVisible(display, false);
        Check(!display.status_timeout_timer_ && app.tasks.empty(), "activation priority lost");
        display.SetChatMessage("system", "");
        ExpectVisible(display, true);
        app.Drain();
        Check(app.sounds.size() == 1, "clearing persistent message should begin one cue");
    }
    ResetFixture();
    {
        Display display;
        display.SetChatMessage("assistant", "现有字幕");
        auto* timer = display.message_timeout_timer_;
        Check(!display.overlay_box_->hidden && timer, "enabled subtitles did not display");
        display.SetChatTextEnabled(false);
        Check(!display.IsChatTextEnabled() && !saved_chat_text, "disabled setting was not saved");
        Check(display.overlay_box_->hidden && display.overlay_label_->text.empty() &&
              timer->deleted && !display.message_timeout_timer_, "disabling retained an old subtitle");
        display.SetChatMessage("user", "用户对话");
        display.SetChatMessage("assistant", "助手对话");
        Check(display.overlay_box_->hidden && !display.message_timeout_timer_, "disabled subtitles were still rendered");

        display.ShowNotification("音量", 500);
        Check(!display.notification_box_->hidden, "disabled subtitles suppressed notifications");
        display.SetChatMessage("activation", "123456");
        display.SetChatTextEnabled(true);
        display.SetChatTextEnabled(false);
        Check(!display.overlay_box_->hidden && display.overlay_label_->text == "123456",
              "subtitle toggle removed activation instructions");
        display.SetChatMessage("system", "");
        display.SetChatMessage("wifi_config", "配网提示");
        Check(!display.overlay_box_->hidden && display.overlay_label_->text == "配网提示",
              "disabled subtitles suppressed Wi-Fi instructions");
        display.SetChatMessage("system", "");

        display.SetChatTextEnabled(true);
        Check(display.IsChatTextEnabled() && saved_chat_text && display.overlay_box_->hidden,
              "reenabling subtitles did not save or replayed stale content");
        display.SetChatMessage("assistant", "后续字幕");
        Check(!display.overlay_box_->hidden && display.overlay_label_->text == "后续字幕",
              "reenabled subtitles did not display");
    }
    ResetFixture();
    {
        Display display;
        display.SetStatus(Lang::Strings::STANDBY);
        app.Drain();
        display.SetChatMessage("assistant", "普通字幕");
        ExpectVisible(display, true);
        Advance(3000);
        ExpectVisible(display, false);
        display.SetChatMessage("assistant", "另一句字幕");
        LvglTheme theme;
        display.SetTheme(&theme);
        display.ShowNotification("音量", 500);
        Advance(500);
        ExpectVisible(display, false);
        Advance(2500);
        ExpectVisible(display, false);
        Check(app.tasks.empty() && app.sounds.size() == 1, "subtitle/theme/notification revived expired cue");
    }
    ResetFixture();
    {
        Display display;
        display.SetStatus(Lang::Strings::STANDBY);
        app.state = kDeviceStateListening;
        display.SetStatus(Lang::Strings::LISTENING);
        app.state = kDeviceStateIdle;
        display.SetStatus(Lang::Strings::STANDBY);
        Check(app.tasks.size() == 3, "fixture must retain three pending generations");
        app.Drain();
        Check(app.sounds == std::vector<std::string>{"success"}, "idle-listening-idle replayed old generation");
    }
    ResetFixture();
    {
        auto display = std::make_unique<Display>();
        display->SetStatus(Lang::Strings::STANDBY);
        auto* timer = display->status_timeout_timer_;
        auto token = display->status_sound_token_;
        display.reset(); // Actual production destructor.
        Check(timer->deleted && !token->load(), "destructor did not cancel timer and sound");
        app.Drain();
        Advance(10000);
        Check(app.sounds.empty(), "destroyed display played a queued sound");
    }
    ResetFixture();
    {
        Display display;
        display.SetStatus(Lang::Strings::STANDBY);
        Advance(3000); // Main loop was busy for the entire badge lifetime.
        app.Drain();
        Check(app.sounds.empty(), "expired queued cue played late");
    }
    ResetFixture();
    {
        Display display;
        display.SetStatus(Lang::Strings::CONNECTING);
        Advance(10000);
        ExpectVisible(display, true);
        Check(!display.status_timeout_timer_ && app.tasks.empty(), "non-transient status was timed/sounded");
        display.SetStatus(nullptr);
        ExpectVisible(display, false);
        display.SetStatus(Lang::Strings::STANDBY);
        ExpectVisible(display, true);
        Check(display.status_timeout_timer_ != nullptr, "new transient status did not rearm");
    }
    ResetFixture();
    {
        Display display;
        display.SetStatus(Lang::Strings::STANDBY);
        app.state = kDeviceStateSpeaking;
        app.Drain();
        Check(app.sounds.empty(), "sound ignored application state mismatch");
    }
    ResetFixture();
    {
        Display display;
        display.SetStatus(Lang::Strings::STANDBY);
        app.Drain();
        Advance(1000);
        display.ShowNotification("通知", 5000);
        Advance(2000);
        Check(display.status_expired_, "later notification extended deadline");
        Advance(3000);
        ExpectVisible(display, false);
        Check(app.tasks.empty(), "covered expired status queued a new sound");
    }
    std::cout << name << ": status and subtitle scenarios passed\n";
}

int main() {
    try {
        RunCases<OneGMaterialEyeDisplay>("GIF/Nezha/ONE-G");
        RunCases<OneGEyeDisplay>("Vector");
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
