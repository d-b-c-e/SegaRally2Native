// The Wheelkit runtime's loader and call sites (wheelkit_host.h). NOT part of
// upstream SegaRally2Native (snicolast): a modified version's addition.
#include "wheelkit_host.h"
#include "wheelkit_race_picture.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <string>

#include "../video/vk_presenter.h"
#include "inputs.h"
#include "ppc_rt.h"
#include "stats.h"
#include "wheelkit.h"
#include "wheelkit_model3.h"
#include "proxy/dbce_proxy_side_black.hpp"   // the runtime's black side screens (header only)
#include "frames/frame_burst.hpp"            // the runtime's frame bursts (header only)
#include "triples/triple_views_vulkan.hpp"   // the runtime's views in a Vulkan renderer's form (header only)
#include "cameras/view_restore.hpp"         // the runtime's last view at a race's start (header only)
#include <cstdarg>
#include <cstring>
#include <vector>

namespace {

#define X(ret, name, args) ret(WK_CALL* p_##name) args = nullptr;
WK_FUNCTIONS(X)
#undef X

constexpr const char* VERSION = "0.5.25-alpha";   // this build's, by Wheelkit's scheme (not upstream's)
// The drive board's full torque (0x40 from the centre) as a part of the wheel's own maximum, at Steering strength 50.
// Set against art of rally's held corner at turn-in (0.22 to 0.25): at 0.4 SEGA Rally 2's read 0.13 to 0.17 (2026-11-14)
constexpr float FORCE_SCALE = 0.6f;
bool g_on = false, g_panel = false, g_attached = false;
int g_keys[16], g_key_count = 0;   // window thread only
wk_triples g_screens{};
std::atomic<float> g_heading{0.0f};  // radians, clockwise from above: the camera's heading (window thread)
std::atomic<WheelkitRacePicture> g_race_picture{WheelkitRacePicture::OutsideRace};   // published by the game thread
WheelkitRacePresent g_race_present;  // window thread only
bool g_draw_three = false;          // one decision for all passes of a presented frame
bool g_three = false;              // three projected views over the three screens (the rig's measurements)
bool g_redrawn_text = false;       // the Redrawn letters option (window thread, before the renderer)
std::atomic<unsigned long long> g_world_at{0};   // when the 3D world was last drawn (a course's title card has none)
std::atomic<unsigned long long> g_world_since{0};   // since when it has been drawn without a gap
std::atomic<int> g_profile_box{WK_TRANSMISSION_UNKNOWN};   // the rig profile's Transmission (window thread)
wk_model3_servo g_servo;           // game thread only
std::atomic<int> g_countdown_speed{100};
int g_countdown_credit = 0;        // game thread only, hundredths of one tick
unsigned g_frames = 0;

// Game RAM (docs/game_ram.md)
constexpr uint32_t SEQUENCE = 0x22D618, SELECT_STEP = 0x22435C, RACE_RESULT = 0x22D630, RACE_TIME = 0x22D080;
constexpr uint32_t SPEED = 0x22F3A8, HUD_GEAR = 0x13AB80, HUD_LAP = 0x13AB94, HUD_POSITION = 0x13AB74, TRANSMISSION = 0x224334;
// Upstream telemetry (353fbf4): the engine speed before needle smoothing and the player actor's world XYZ in metres.
constexpr uint32_t ENGINE_RPM = 0x22F364, PLAYER_CAR = 0x2242B0;
// The engine's limit: no run of the gate (953 of them, full throttle in first and second gear) read more than 6,976, so
// telemetry's maximum (SimHub's redline and shift lights) is 7,000 (issue sega-rally-2-0013)
constexpr float ENGINE_RPM_MAX = 7000.0f;
constexpr uint32_t PHASE = 0x22D624, CLOCK_STATE = 0x22CF84;
constexpr char COUNTDOWN_ROW[] = "controls.countdownSpeed";
constexpr uint32_t VIEW = 0x2244EC;   // VIEW CHANGE: 4 the first view, 5 the other (found by RAM dumps around presses; byte)
// The view last driven in comes back at a race's start (STD-107): the runtime's ViewRestore over the cabinet's two views,
// asked by a press of VIEW CHANGE; the last one kept in save\wheelkit.ini [Cameras] Last.
const wheelkit::cameras::View CAMERA_VIEWS[] = {{"Bumper", "Bumper", true}, {"Chase", "Chase", false}};
wheelkit::cameras::ViewRestore g_restore;              // game thread only
int g_saved_view = wheelkit::cameras::kNoView;         // game thread only, after start
std::atomic<int> g_view_press{0};                      // frames VIEW CHANGE is still held for the restore
std::atomic<unsigned long long> g_camera_at{0};        // the last press of VIEW CHANGE, the player's or the restore's

// The F6 panel's pages (the runtime owns the force and Steering strength rows). Screens and telemetry follow the
// rig profile Wheelkit writes into save\wheelkit.ini ([Triple] Screens, [Telemetry] Enabled): no row for them
constexpr char PAGES[] = R"({"settings":{"product":"SEGA Rally 2","version":"%s","keys":"F6 settings, F8 force feedback off","pages":{
"controls":[{"id":"controls.profile","kind":"status","label":"Wheel profile","text":"No wheel set up"},
{"id":"controls.countdownSpeed","kind":"percent","label":"Countdown speed","default":100,"help":"100%% arcade speed. 0%% pauses the countdown. Lap timing stays unchanged."}],
"ffb":[{"id":"ffb.status","kind":"status","text":"Off"},
{"id":"ffb.enabled","kind":"toggle","label":"Force feedback","default":true,"help":"The arcade cabinet's own force. F8 turns it off."},
{"id":"ffb.steering","kind":"percent","label":"Steering strength","default":50,"help":"50%% is the tuned strength; 100%% doubles it."}],
"display":[{"id":"display.status","kind":"status","label":"Now","text":"One screen"}],
"help":[{"id":"help.runtime","kind":"status","label":"Wheelkit runtime","text":"not loaded"}]}}})";

void WK_CALL log_line(const char* line, void*) { printf("[wheelkit] %s\n", line); }

// F6 > Controls and the log: whether the wheel is set up (Wheelkit writes [Controls] from the rig profile at Play)
void controls_status(const wk_input& s) {
    static int shown = -1;
    int now = !(s.flags & WK_INPUT_PROFILE) ? 0 : (s.flags & WK_INPUT_DEVICES) ? 2 : 1;
    if (now == shown) return;
    shown = now;
    std::string text = now == 0 ? "No wheel set up: Wheelkit sets it from your rig profile when you press Play on SEGA Rally 2 "
                                  "(the keyboard and gamepad work)"
                                : std::string(p_wk_input_profile()) + (now == 1 ? ": its wheel is not connected" : "");
    if (g_panel) p_wk_panel_set_text("controls.profile", text.c_str(), now == 2 ? WK_TONE_GOOD : WK_TONE_WARNING);
    p_wk_log(("sega-rally-2: wheel profile: " + text).c_str());
}

int adc(float v) { return std::clamp(int(std::lround(v)), 0, 255); }

void read_engine_and_position(wk_car& car) {
    if (!car.race_on) return;

    const float rpm = std::bit_cast<float>(rd32(ENGINE_RPM));
    if (std::isfinite(rpm) && rpm >= 0.0f) car.rpm = rpm;
    car.rpm_max = ENGINE_RPM_MAX;

    const uint32_t player = rd32(PLAYER_CAR);
    if (player == 0 || player > RAM_SIZE - sizeof car.position || player % sizeof(float) != 0) return;
    const float x = std::bit_cast<float>(rd32(player));
    const float y = std::bit_cast<float>(rd32(player + 4));
    const float z = std::bit_cast<float>(rd32(player + 8));
    if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) {
        car.position[0] = x;
        car.position[1] = y;
        car.position[2] = z;
    }
}

}  // namespace

bool wheelkit_on() { return g_on; }
bool wheelkit_panel_open() { return g_panel && p_wk_panel_wants_input(); }

bool wheelkit_start() {
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    while (n && exe[n - 1] != L'\\') n--;
    std::wstring dir(exe, n);
    HMODULE m = LoadLibraryW((dir + L"wheelkit.dll").c_str());
    if (!m) {
        printf("[wheelkit] wheelkit.dll is not beside the program: the game's own controls\n");
        return false;
    }
    bool all = true;
#define X(ret, name, args)                                                           \
    p_##name = reinterpret_cast<ret(WK_CALL*) args>(GetProcAddress(m, #name)); \
    all = all && p_##name;
    WK_FUNCTIONS(X)
#undef X
    if (!all || p_wk_abi_version() != WK_ABI_VERSION) {
        printf("[wheelkit] wheelkit.dll is another version (ABI %d wanted): the game's own controls\n", WK_ABI_VERSION);
        return false;
    }
    char settings[MAX_PATH * 3] = {};
    WideCharToMultiByte(CP_UTF8, 0, (dir + L"save\\wheelkit.ini").c_str(), -1, settings, sizeof settings, nullptr, nullptr);
    CreateDirectoryW((dir + L"save").c_str(), nullptr);
    wk_identity id{};
    id.size = sizeof id;
    id.game_id = "sega-rally-2";
    id.game_name = "SEGA Rally 2";
    id.game_version = VERSION;
    id.settings_file = settings;
    id.log = log_line;
    if (!p_wk_start(&id)) {
        printf("[wheelkit] not started (%s): the game's own controls\n", p_wk_last_error());
        return false;
    }
    g_on = true;
    wk_model3_reset(&g_servo);
    p_wk_log("sega-rally-2: the runtime has the wheel; the game's own SDL wheel code is off");
    char pages[sizeof PAGES + 32];
    int length = snprintf(pages, sizeof pages, PAGES, VERSION);
    g_panel = p_wk_panel_configure(pages, size_t(length)) != 0;
    g_countdown_speed = 100;
    if (g_panel) {
        p_wk_panel_set_text("help.runtime", p_wk_runtime_version(), WK_TONE_NORMAL);
        char saved[16] = {};
        if (p_wk_settings_get("Options", "countdownSpeed", saved, sizeof saved)) {
            int speed = 100;
            const auto end = saved + std::strlen(saved);
            const auto result = std::from_chars(saved, end, speed);
            if (result.ec == std::errc{} && result.ptr == end && speed >= 0 && speed <= 100)
                g_countdown_speed = speed;
        }
        p_wk_panel_set_number(COUNTDOWN_ROW, g_countdown_speed.load());
    }
    static const wk_camera_view VIEWS[] = {{"Bumper", "Bumper", 1}, {"Chase", "Chase", 0}};   // the cabinet's two views
    p_wk_cameras_configure(VIEWS, 2);
    char last[32] = {}, line[160];
    if (p_wk_settings_get("Cameras", "Last", last, sizeof last))
        for (int v = 0; v < 2; v++)
            if (!_stricmp(last, CAMERA_VIEWS[v].key)) g_saved_view = v;
    snprintf(line, sizeof line, "sega-rally-2: the view last driven in (%s) comes back at a race's start", g_saved_view >= 0 ? CAMERA_VIEWS[g_saved_view].name : "none yet");
    p_wk_log(line);
    return true;
}

// Before the window: the layout (the rig profile's [Triple] Screens, else the displays). With the rig's measurements
// the window covers the three screens and the 3D world is drawn three times at the rig's angles (wheelkit_views); the
// 2D screens and the HUD stay in the middle
void wheelkit_display(float& aspect, bool& hud_centre, bool& pixel_2d) {
    if (!g_on) return;
    // Pixel art (the app's Game options, save\wheelkit.ini [Options] pixelArt): sharp (the default, decision 0091 C) =
    // upstream's --pixel2d, the arcade's pictures and letters as even square pixels; smoothed = upstream's xBR
    char art[16] = {};
    if (!p_wk_settings_get("Options", "pixelArt", art, sizeof art) || _stricmp(art, "smoothed")) pixel_2d = true;
    p_wk_log(pixel_2d ? "sega-rally-2: pixel art: sharp square pixels (the arcade's own pixels, no xBR)"
                      : "sega-rally-2: pixel art: smoothed (xBR)");
    // Redrawn letters (on unless [Options] redrawnText = 0; decision 0091 C): the arcade screens' letters drawn from a
    // font (textures/text_wheelkit)
    char redrawn[8] = {};
    g_redrawn_text = !(p_wk_settings_get("Options", "redrawnText", redrawn, sizeof redrawn) && redrawn[0] == '0');
    p_wk_log(g_redrawn_text ? "sega-rally-2: redrawn letters: on (textures/text_wheelkit added to the port's text)"
                            : "sega-rally-2: redrawn letters: off");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // the layout is in real pixels
    g_screens.size = sizeof g_screens;
    if (!p_wk_triples_get(&g_screens)) g_screens.span = 0;
    else if (g_panel) p_wk_panel_set_text("display.status", g_screens.text, WK_TONE_NORMAL);
    g_three = g_screens.span && g_screens.rig && g_screens.height > 0;
    if (g_three) aspect = float(g_screens.width) / float(g_screens.height), hud_centre = true;
}

// On three screens without the rig's measurements the game stays on the centre one, at its own shape, and the side
// screens are black (one flat picture over three is a stretched picture)
void wheelkit_window(void* hwnd) {
    if (!g_on) return;
    p_wk_set_window(hwnd);
    if (!g_screens.span) return;
    HWND w = static_cast<HWND>(hwnd);
    const int x = g_screens.x, y = g_screens.y, cx = x + g_screens.center_x, cw = g_screens.center_width, h = g_screens.height;
    SetWindowLongA(w, GWL_STYLE, (GetWindowLongA(w, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
    if (g_three) {
        SetWindowPos(w, HWND_TOP, x, y, g_screens.width, h, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        p_wk_log("sega-rally-2: three screens: three views at the rig's angles, the 2D screens and the HUD on the centre");
        return;
    }
    SetWindowPos(w, HWND_TOP, cx, y, cw, h, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    dbce::proxy::sideblack::Options o;
    o.sides[0] = RECT{x, y, cx, y + h};
    o.sides[1] = RECT{cx + cw, y, x + g_screens.width, y + h};
    o.log = [](const char* line) { p_wk_log(line); };
    dbce::proxy::sideblack::Start(o);
    p_wk_log("sega-rally-2: three screens: the game on the centre screen, the side screens black");
}

// The three screens' projections for a full-screen 3D viewport of the game, left to right, from its projection `p`
// (column-major, Vulkan clip: y down, depth near / -z) and the widening that makes it fill one screen. The runtime's
// views take a centred Direct3D right-handed projection, row-vector and row-major: the same 16 numbers as a
// column-major one acting on columns, so rotation x projection there is this matrix here
int wheelkit_views(const float* p, float widen, float out[3][16], float ao[3][7]) {
    const unsigned long long now = GetTickCount64();
    if (now - g_world_at.load() > 250) g_world_since = now;
    g_world_at = now;
    if (!g_three) return 0;
    double c[16];
    wheelkit::triples::CentredFromVulkan(p, widen, c);   // the runtime's triples/triple_views_vulkan.hpp
    wk_triple_views tv{};
    tv.size = sizeof tv;
    if (!p_wk_triples_views(c, &tv)) return 0;
    static int logged = 0;
    if (g_draw_three && logged++ == 0) {   // once: the game's projection and the side screens' (the seams' checks read it)
        char line[300];
        snprintf(line, sizeof line, "sega-rally-2: three views from the game's projection %.4f %.4f %.4f %.4f widen %.3f; left %.4f %.4f %.4f, right %.4f %.4f %.4f",
                 p[0], p[5], p[8], p[9], widen, tv.projection[0][0], tv.projection[0][8], tv.rotation[0][2], tv.projection[2][0], tv.projection[2][8], tv.rotation[2][2]);
        p_wk_log(line);
    }
    const int count = g_draw_three ? 3 : 1;   // 1: the centre screen alone (views[1]), the sides black
    wheelkit::triples::VulkanViews(p, widen, tv.rotation, tv.projection, out, ao);
    return count;
}

bool wheelkit_hold_stalled_frame(bool full_race_world) {
    if (!g_three) return false;
    using Action = WheelkitRacePresent::Action;
    const auto action = g_race_present.next(g_race_picture.load(), full_race_world);
    g_draw_three = action == Action::ThreeViews;
    if (action != Action::Hold) return false;
    p_wk_log("sega-rally-2: held the last three-screen frame while the race world was stale");
    return true;
}

void wheelkit_frame_presented(bool three) {
    if (g_three) g_race_present.presented(three);
}
bool wheelkit_three_screens() { return g_three; }
void wheelkit_note(const char* line) { if (g_on && p_wk_log) p_wk_log(line); }
const char* wheelkit_text_more() { return g_redrawn_text ? "textures/text_wheelkit" : nullptr; }

// Frame bursts: %LOCALAPPDATA%\Wheelkit\sega-rally-2\frames.txt asks for one (a fenced test run or the developer switch)
static wheelkit::frames::HostBurst g_burst;
static void burst_log(const char* fmt, ...) {
    char line[600];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    p_wk_log(line);
}
bool wheelkit_frames_poll() {
    wk_ffb_status st{};
    st.size = sizeof st;
    return g_on && g_burst.Poll("sega-rally-2", p_wk_ffb_get_status(&st) && st.state == WK_FFB_FENCED, burst_log);
}
void wheelkit_frames_add(const unsigned char* bgra, unsigned width, unsigned height, size_t pitch) {
    g_burst.Add(bgra, width, height, pitch, g_frames, g_race_picture.load() == WheelkitRacePicture::Racing ? 3 : 1, burst_log);
}

// The camera's heading over the ground: its forward axis (view -z) in the world's x and z. The game's own heading is not
// in its known RAM; the camera rides with the car, so it turns with it
void wheelkit_camera(const float* a) {
    if (g_on && (a[2] != 0 || a[8] != 0)) g_heading = std::atan2(-a[2], -a[8]);
}

void wheelkit_frame(const VkPresenter& vk, void* cmd, void* view, unsigned width, unsigned height) {
    if (!g_panel) return;
    if (!g_attached) {
        wk_panel_vk_host host{};
        host.size = sizeof host;
        host.window = vk.hwnd();
        host.instance = vk.instance();
        host.physical_device = vk.gpu();
        host.device = vk.device();
        host.queue = vk.queue();
        host.queue_family = vk.queue_family();
        host.image_count = 3;   // one command buffer, and frame() waits for the frame before: two would do
        host.color_format = unsigned(vk.swap_format());
        g_attached = p_wk_panel_vk_attach(&host) != 0;
        if (!g_attached) { g_panel = false; return; }
    }
    p_wk_panel_vk_frame(cmd, reinterpret_cast<unsigned long long>(view), int(width), int(height));
}

bool wheelkit_controls(Inputs& in, bool driving) {
    if (!g_on) return false;
    wk_panel_event e{};
    e.size = sizeof e;
    while (g_panel && p_wk_panel_poll_event(&e)) {
        if (e.type != WK_PANEL_CHANGED || std::strcmp(e.id, COUNTDOWN_ROW) != 0 || !std::isfinite(e.number)) continue;
        const int speed = int(std::lround(std::clamp(e.number, 0.0, 100.0)));
        g_countdown_speed = speed;
        const std::string saved = std::to_string(speed);
        if (!p_wk_settings_set("Options", "countdownSpeed", saved.c_str()))
            p_wk_panel_toast("Couldn't save countdown speed", "The change lasts until you quit.", 0);
    }
    static int tick = 0;
    if (g_panel && tick++ % 30 == 0) {
        wk_ffb_status st{};
        st.size = sizeof st;
        if (p_wk_ffb_get_status(&st)) p_wk_panel_set_text("ffb.status", st.text, st.state == WK_FFB_ON ? WK_TONE_GOOD : WK_TONE_NORMAL);
    }
    wk_input s{};
    s.size = sizeof s;
    if (!p_wk_input_poll(&s)) return false;
    controls_status(s);
    if (s.flags & WK_INPUT_PROFILE) g_profile_box = s.transmission;
    if (!(s.flags & (WK_INPUT_PROFILE | WK_INPUT_INJECTED)) || (s.flags & WK_INPUT_PANEL)) return false;
    auto pressed = [&](int action) { return s.pressed[action] != 0; };
    if (!driving) {   // a menu of the port has the controls (or the window is in the background)
        static const int MENU[][2] = {{WK_ACTION_NAV_UP, VK_UP},        {WK_ACTION_NAV_DOWN, VK_DOWN},
                                      {WK_ACTION_NAV_LEFT, VK_LEFT},    {WK_ACTION_NAV_RIGHT, VK_RIGHT},
                                      {WK_ACTION_CONFIRM, VK_RETURN},   {WK_ACTION_START, VK_RETURN},
                                      {WK_ACTION_BACK, VK_ESCAPE}};
        for (const auto& k : MENU)
            if (pressed(k[0]) && g_key_count < 16) g_keys[g_key_count++] = k[1];
        // My rig's Previous and Next tab: the port's tab keys (Page Up and Page Down) on its Options and Records screens
        static const int TABS[][2] = {{WK_ACTION_PREV_TAB, VK_PRIOR}, {WK_ACTION_NEXT_TAB, VK_NEXT}};
        for (const auto& k : TABS) {
            int went_down = 0;
            p_wk_input_action(k[0], &went_down);
            if (!went_down || g_key_count >= 16) continue;
            g_keys[g_key_count++] = k[1];
            static bool logged = false;
            if (!logged) logged = true, p_wk_log("sega-rally-2: a menu tab key (My rig) reached the port's menus");
        }
        return false;
    }
    // Added to the keyboard's, as the pads are (app_input.cpp): the stronger steering of the two
    if (std::fabs(s.steer) >= std::fabs((float(in.steer) - 128.0f) / 127.0f)) in.steer = adc(128.0f + 127.0f * s.steer);
    in.accel = std::max(int(in.accel), adc(255.0f * s.throttle));
    in.brake = std::max(int(in.brake), adc(255.0f * s.brake));
    if (s.handbrake > 0.5f || s.held[WK_ACTION_HANDBRAKE]) in.handbrake = true;
    if (s.held[WK_ACTION_CAMERA]) in.view = true, g_camera_at = GetTickCount64();   // VIEW CHANGE
    if (g_view_press.load() > 0) { g_view_press--; in.view = true; }   // the restore's press
    if ((s.bound & WK_BOUND_GEARS) && s.transmission == WK_TRANSMISSION_H_PATTERN) {
        in.gear = std::clamp(s.gear, 0, 4);   // the cabinet's 4-speed H shifter; 0 = neutral
    } else {
        if (pressed(WK_ACTION_SHIFT_UP)) in.gear = std::min(std::max(int(in.gear), 1) + 1, 4);
        if (pressed(WK_ACTION_SHIFT_DOWN)) in.gear = std::max(int(in.gear) - 1, 1);
    }
    if (pressed(WK_ACTION_SELECT)) press_coin();
    if (pressed(WK_ACTION_START)) press_start();
    static bool moved = false, coined = false;
    if (!moved && (s.steer != 0 || s.throttle > 0 || s.brake > 0)) {
        moved = true;
        p_wk_log("sega-rally-2: the profile's input reached the cabinet's controls (wheel or pedals)");
    }
    if (!coined && (pressed(WK_ACTION_SELECT) || pressed(WK_ACTION_START))) {
        coined = true;
        p_wk_log("sega-rally-2: the profile's input reached the cabinet's controls (coin or start)");
    }
    return pressed(WK_ACTION_BACK);
}

int wheelkit_menu_key() { return g_key_count > 0 ? g_keys[--g_key_count] : 0; }

// Game thread, from the drive board's Z80 program: a value written to the servo register `reg` (wheelkit_model3.h)
void wheelkit_motor(int reg, int value) {
    if (!g_on) return;
    static FILE* trace = getenv("SR2_DRIVE_TRACE") ? fopen(getenv("SR2_DRIVE_TRACE"), "w") : nullptr;   // a test recording
    static int last = -1;
    if (trace && (reg << 8 | value) != last) fprintf(trace, "%u %02X %02X %02X\n", g_frames, reg, value, int(g_inputs.steer) & 0xFF);
    last = reg << 8 | value;
    bool idle = g_servo.idle != 0;
    wk_model3_write(&g_servo, WK_MODEL3_PORT_REGISTER, reg);
    wk_model3_write(&g_servo, WK_MODEL3_PORT_VALUE, value);
    static int logged = 0;
    if (idle != (g_servo.idle != 0) && logged++ < 200)
        p_wk_log(g_servo.idle ? "sega-rally-2: drive board idle (register FF): no force" : "sega-rally-2: drive board motor on (torque register FE)");
}

void wheelkit_game_frame() {
    if (g_countdown_credit && rd32(CLOCK_STATE) != 2) g_countdown_credit = 0;
    g_frames++;
    if (!g_on) return;
    // The board's torque and spring as one force, a little smoothed (the game's torque steps every frame)
    static float force = 0;
    float steer = std::clamp((float(g_inputs.steer) - 128.0f) / 127.0f, -1.0f, 1.0f);
    force += 0.5f * (wk_model3_force(&g_servo, steer) * FORCE_SCALE - force);
    if (g_servo.idle) force = 0;
    p_wk_ffb_set_force(force);
    if (wk_model3_vibration(&g_servo) > 0) p_wk_ffb_cue(WK_CUE_RUMBLE, wk_model3_vibration(&g_servo), 100);
    char line[200];
    static float low = 0, high = 0;
    static int frames = 0;
    low = std::min(low, force), high = std::max(high, force);
    if (!g_servo.idle && ++frames % 600 == 0 && frames <= 12000) {
        snprintf(line, sizeof line, "sega-rally-2: force asked in the last 600 frames %.3f to %.3f (drive board torque %02X, spring %d, register FD %02X)",
                 low, high, g_servo.torque, g_servo.spring, g_servo.undecoded);
        p_wk_log(line);
        low = high = 0;
    }
    wk_car car{};
    car.size = sizeof car;
    // The race once the world is back after the course's title card (2D, about 5 s): not the card, nor the second of the
    // course before it (the drive board's first command there reached 0.041 at 0.6); 10 s after the last select step at most
    const auto world_at = g_world_at.load();
    const unsigned long long now = GetTickCount64();
    static unsigned long long step17_at = 0;
    const bool last_step = rd32(SELECT_STEP) == 17;
    if (!last_step) step17_at = 0;
    else if (!step17_at) step17_at = now;
    const bool in_race = int(rd32(SEQUENCE)) == 1 && last_step && rd32(RACE_RESULT) <= 1;
    const bool world_stale = now - world_at >= 250;
    car.race_on = in_race && !world_stale &&
                  (g_world_since.load() > step17_at || now - step17_at > 10000);
    float speed = std::bit_cast<float>(rd32(SPEED));
    car.speed = std::isfinite(speed) ? speed : 0.0f;
    // The transmission screen (select step 12) as the rig profile shifts: Manual for an H pattern or sequential profile,
    // Automatic for an automatic one, so the player does not pick it every race; a profile without one leaves the game's
    const int box = g_profile_box.load();
    if (rd32(SELECT_STEP) == 12 && box != WK_TRANSMISSION_UNKNOWN) {
        const uint32_t want = box == WK_TRANSMISSION_AUTOMATIC ? 0 : 1;
        if (rd32(TRANSMISSION) != want) {
            wr32(TRANSMISSION, want);
            static int said = 0;
            if (said++ < 3) p_wk_log(want ? "sega-rally-2: the transmission set to Manual, as the rig profile shifts"
                                          : "sega-rally-2: the transmission set to Automatic, as the rig profile is automatic");
        }
    }
    // Manual: the cabinet's shifter as the game reads it (0 neutral, as its HUD's N); HUD_GEAR keeps 1 in neutral
    car.gear = std::clamp(rd32(TRANSMISSION) ? int(g_inputs.gear) : int(rd32(HUD_GEAR)), 0, 4);
    car.throttle = float(g_inputs.accel) / 255.0f;
    car.brake = float(g_inputs.brake) / 255.0f;
    car.handbrake = g_inputs.handbrake ? 1.0f : 0.0f;
    car.steer = steer;
    car.yaw = car.race_on ? g_heading.load() : 0.0f;
    g_race_picture = wheelkit_race_picture(g_race_picture.load(), in_race, car.race_on != 0, world_stale);
    if (car.race_on) {   // the view in use, for the runtime's cameras (its name reaches the proof lines)
        wk_camera cam{};
        cam.size = sizeof cam;
        p_wk_cameras_frame(rd8(VIEW) == 5 ? 1 : 0, nullptr, 0, &cam);
    }
    {   // the last view at a race's start (STD-107)
        namespace wc = wheelkit::cameras;
        // The race by the game's own state, not by car.race_on: a view change can hold the 3D frame back past 250 ms, and
        // a race counted as stopped then would ask for the view again (issue sega-rally-2-0008).
        const int view = in_race ? (rd8(VIEW) == 5 ? 1 : 0) : wc::kNoView;
        int remember = wc::kNoView;
        switch (g_restore.Tick(in_race && car.race_on, !in_race, view, g_saved_view, now, remember)) {
        case wc::ViewRestore::Ask: g_view_press = 6, g_camera_at = now; break;   // a tenth of a second, as a press
        case wc::ViewRestore::Restored:
            snprintf(line, sizeof line, "cameras: %s is back at the race's start (the view last driven in)", CAMERA_VIEWS[g_saved_view].name);
            p_wk_log(line);
            break;
        case wc::ViewRestore::GaveUp:
            snprintf(line, sizeof line, "cameras: %s did not come back at the race's start in 5 s; the game's own view stays", CAMERA_VIEWS[g_saved_view].name);
            p_wk_log(line);
            break;
        default: break;
        }
        // Only a view the player chose is kept: the game's own change (the race's end shows Bumper) is not.
        if (remember != wc::kNoView && g_saved_view != wc::kNoView && now - g_camera_at.load() > 1500) remember = wc::kNoView;
        if (remember != wc::kNoView) {
            g_saved_view = remember;
            const bool saved = p_wk_settings_set("Cameras", "Last", CAMERA_VIEWS[remember].key) != 0;
            snprintf(line, sizeof line, "cameras: the view last driven in is %s%s", CAMERA_VIEWS[remember].name, saved ? "" : " (not saved)");
            p_wk_log(line);
        }
    }
    car.race_time = float(rd32(RACE_TIME)) / 6000.0f;
    car.lap = int(rd32(HUD_LAP)) + 1;
    car.race_position = int(rd32(HUD_POSITION)) + 1;
    read_engine_and_position(car);
    p_wk_telemetry_frame(&car);
    // The log: the select screens' steps, and once a second for two minutes of racing what was sent and the cabinet's
    // controls the game read (a test run reads the wheel's effect back from these lines)
    static int step = -1, steps = 0, race_frames = 0;
    if (int(rd32(SELECT_STEP)) != step && steps++ < 60) {
        step = int(rd32(SELECT_STEP));
        snprintf(line, sizeof line, "sega-rally-2: select step %d, transmission %s", step, rd32(TRANSMISSION) ? "MT" : "AT");
        p_wk_log(line);
    }
    if (car.race_on && race_frames++ % 60 == 0 && race_frames < 60 * 120) {
        snprintf(line, sizeof line, "sega-rally-2: telemetry in a race: %.1f m/s, gear %d, lap %d, position %d, %.2f s; "
                 "engine %.0f of %.0f rpm, at (%.1f, %.1f, %.1f) m; cabinet steer %d accel %d brake %d lever %d; force asked %.3f; "
                 "camera heading %.0f",
                 car.speed, car.gear, car.lap, car.race_position, car.race_time, car.rpm, car.rpm_max, car.position[0],
                 car.position[1], car.position[2], int(g_inputs.steer), int(g_inputs.accel),
                 int(g_inputs.brake), int(g_inputs.gear), force, car.yaw * 57.29578f);
        p_wk_log(line);
    }
}

bool wheelkit_countdown_tick() {
    const int speed = g_countdown_speed.load();
    if (!g_on || speed == 100 || rd32(SEQUENCE) != 1 || rd32(PHASE) != 1 || rd32(CLOCK_STATE) != 2) {
        g_countdown_credit = 0;
        return true;
    }
    g_countdown_credit += speed;
    if (g_countdown_credit >= 100) {
        g_countdown_credit -= 100;
        return true;
    }
    stats_game_cheated();
    return false;
}

void wheelkit_stop() {
    if (g_on) p_wk_stop();   // detaches the panel: before the presenter's device goes
    g_on = g_panel = false;
}
