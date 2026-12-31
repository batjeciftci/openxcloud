// Pure UI icon and Settings row definitions (zero SDL dependencies) shared by UI and shell tests.
#pragma once

#include <string>

namespace xs::ui {

enum class Icon {
    Home, Cloud, Console, XboxSeriesX, XboxSeriesS, XboxOne, Search, Settings, Play, Controller,
    ControllerDisconnected, Audio, Display, Signal, Gauge, Layout, Target, Reset, SignOut,
    Warning, Info, Pause, PictureInPicture, Check, Power, ChevronRight, ChevronLeft, User, Globe,
    Brand, Keyboard, Library, Clock, Close, Trophy, Users,
    Bell, Wifi, Plus, Backspace, BadgeEAPlay, BadgeUbisoftPlus,
    Star, StarOutline, Sort, Cast
};

}  // namespace xs::ui

namespace xs::screens {

// Settings categories: 0 Audio & video, 1 Streaming, 2 Input, 3 Account.
enum SettingGroup : int { kGroupAudioVideo = 0, kGroupStreaming = 1, kGroupInput = 2, kGroupAccount = 3 };

struct SettingRow {
    std::string label, value, help;
    bool action = false;  // OK triggers the action instead of cycling Left/Right
    ui::Icon icon = ui::Icon::Settings;
    int group = kGroupAudioVideo;
    int value_index = -1;  // >=0 renders a slider for continuous ranges
    int value_count = 0;
    bool toggle = false;   // boolean On/Off switch; other rows keep slider/choice rendering
};

}  // namespace xs::screens
