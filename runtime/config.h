// Player settings: mhgurecomp.ini in the game folder (written with the defaults when it is missing).
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { DISPLAY_WINDOWED, DISPLAY_FULLSCREEN, DISPLAY_BORDERLESS };
enum { FACE_POSITION, FACE_LABEL };
enum { COMBO_LENIENT, COMBO_STRICT };
enum { TOUCH_AUTO, TOUCH_ON, TOUCH_OFF };  // [Touch] Controls (runtime/touch.cpp)  // [Controls] ComboInputWindow (runtime/hle/combowin.c)
enum { MENU_CONFIRM_ORIGINAL, MENU_CONFIRM_SOUTH, MENU_CONFIRM_EAST };
enum { FXAA_ORIGINAL, FXAA_311 };  // [Anti-aliasing] FXAAMode (runtime/nvn/vulkan/exec.c)
enum { UPSCALE_SMOOTH, UPSCALE_SHARP, UPSCALE_FSR1 };  // [Display] UpscaleFilter

// [Keybinds]: the keyboard and mouse controls (runtime/host_input.c), in the file's order. Each takes up to two keys
// or mouse buttons: an SDL scancode, KEY_MOUSE + SDL_BUTTON_*, or the wheel's KEY_WHEEL_UP / KEY_WHEEL_DOWN (0: none).
// BIND_CAM_* tilt the right stick all the way. BIND_ITEM_LEFT / RIGHT turn the item bar directly (runtime/hle/itembar.c),
// not a Switch button. BIND_COMBO1.. press a combined button's buttons ([Touch] Combo1.., TOUCH_COMBOS of them).
enum {
    BIND_MOVE_UP, BIND_MOVE_DOWN, BIND_MOVE_LEFT, BIND_MOVE_RIGHT, BIND_WALK,
    BIND_CAM_UP, BIND_CAM_DOWN, BIND_CAM_LEFT, BIND_CAM_RIGHT,
    BIND_A, BIND_B, BIND_X, BIND_Y, BIND_L, BIND_R, BIND_ZL, BIND_ZR, BIND_PLUS, BIND_MINUS,
    BIND_DPAD_UP, BIND_DPAD_DOWN, BIND_DPAD_LEFT, BIND_DPAD_RIGHT, BIND_LSTICK, BIND_RSTICK,
    BIND_ITEM_LEFT, BIND_ITEM_RIGHT,
    BIND_COMBO1, BIND_COMBO2, BIND_COMBO3, BIND_COMBO4, BIND_COMBO5, BIND_COMBO6,
    BIND_COMBO7, BIND_COMBO8, BIND_COMBO9, BIND_COMBO10, BIND_COMBO11, BIND_COMBO12, BIND_COMBO13, BIND_COMBO14, BIND_COMBO15, BINDS
};
#define BIND_KEYS 2
#define KEY_MOUSE 0x1000
#define KEY_WHEEL_UP (KEY_MOUSE + 0x10)
#define KEY_WHEEL_DOWN (KEY_MOUSE + 0x11)

// [Monster HP]: factors on the HP multiplier of Hub-type quests' large monsters
#define HP_QUESTS_MAX 256
#define HP_SCALE_MIN 0.05f
#define HP_SCALE_MAX 20.0f
// [Multiplayer] RecentServer<n> / RecentKey<n>: how many hub servers and matchmaking keys the menu remembers (the MH4U
// port's lobbies too: RecentLobby<n>)
#define LDN_RECENT 24
// The game's buttons, for showing each on the screen or not ([Touch] Show*: runtime/touch.cpp); and two of the touch
// controls' ways, kept with them: [Touch] StickRun (the stick pushed far out runs, locked; Off: a Run button instead) and
// GuardSlide (a thumb from Guard keeps R as it slides onto the attacks); and the port's own Lock-on button (ShowLockOn: no
// button of the game's, runtime/touch.cpp C_LOCKON); FloatingStick (the stick comes to where the thumb lands near it). And
// three of the menus' and a controller's ways: ShowMenuLR (the menu pad's L and R tabs), DpadInMenus (the hunt's D-pad
// stays in the game's menus, beside the menu pad) and ArtsWithController (a tap on a Hunter Art's panel performs it while
// a controller hides the touch controls). HoldToHide (1.0.1): a long press where no control is hides the touch controls,
// and another shows them again; SlideBoth (1.0.1): a thumb slid from a button onto another keeps both pressed
// (runtime/touch.cpp slide_to); CameraRightHalf (1.0.2, off): a drag turns the camera only on the screen's right half
enum { TB_ATTACKS, TB_DODGE, TB_GUARD, TB_SHEATHE, TB_PLUS, TB_MINUS, TB_DPAD, TB_L, TB_ZL, TB_ZR, TB_L3, TB_R3, TB_STICK,
       TB_RANGED, TB_FIRE, TB_SECOND, TB_AIM, TB_RSPECIAL, TB_AMMO, TB_ITEM_ARROWS, TB_MENU_ZL, TB_MENU_ZR, TB_MENU_PAD,
       TB_STICK_RUN, TB_GUARD_SLIDE, TB_LOCKON, TB_FLOAT_STICK, TB_MENU_LR, TB_DPAD_MENUS, TB_ARTS_PAD, TB_HOLD_HIDE,
       TB_SLIDE_BOTH, TB_CAM_RIGHT, TB_MAP_BUTTON, TB_DPAD_INDIVIDUAL, TB_ART_BUTTONS, TB_COUNT };
// (the ranged layout and its main controls off by default; the item bar's arrows and Lock-on button on; the floating stick off; the menu
// pad's L and R and the Hunter Arts' taps with a controller as up to 0.1.9.3, the D-pad in menus off: the menu pad takes
// its place, as then; the long press that hides the controls on, and a slide between buttons off)
#define TOUCH_SHOW_DEFAULT {1, 1, 1, 1, 1, 0, 0, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 1, 0, 1, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0}
#define TOUCH_COMBOS 15
// a controller's buttons a combined button can be on (the less used ones)
enum { PADB_NONE, PADB_L3, PADB_R3, PADB_MINUS, PADB_GUIDE, PADB_MISC, PADB_PADDLE1, PADB_PADDLE2, PADB_PADDLE3, PADB_PADDLE4,
       PADB_TOUCHPAD, PADB_COUNT };
typedef struct {
    float scale[4];  // by the number of hunters (index: hunters - 1)
    float village;   // Village quests posted in the Hub / Pub: this first, then scale ([Village Quests] HubHP)
    int quests;
    struct { uint32_t quest; float scale[4]; } quest[HP_QUESTS_MAX];  // per quest, in place of scale
} HpScale;

typedef struct {
    int display_mode;         // DISPLAY_*
    int width, height;        // screen / window size (Fullscreen: the monitor mode)
    int render_w, render_h;   // the game's 3D resolution (16:9)
    int fps;                  // frame rate cap: 30..240 (a desktop: up to FPS_UNLIMITED)
    int vsync;                // 1: present without tearing (mailbox / FIFO, at most the refresh rate), 0: immediate
    int msaa;                 // samples of the 3D scene: 1 (off), 2, 4, 8
    int fxaa;                 // the game's own FXAA pass: 1 on, 0 off
    int face_buttons;         // FACE_*: controller face buttons by position (the Switch layout) or by their labels
    int stick_camera_smoothing;  // [Controls] StickCameraSmoothing: 1 eases after stick turns; 0 turns immediately
    int camera_key_speed;       // [Controls] CameraKeySpeed: degrees a second while CameraUp/Down/Left/Right is held
    int ldn_port;             // local play: the port a hosted hub listens on (TCP; UDP for LAN search)
    char ldn_join[256];       // local play: hosts to search besides the LAN (host[:port], comma separated)
    int sync_small_monsters;  // multiplayer: small monsters synced like large ones (runtime/net/emsync.c)
    int bonus_content;        // free downloads copied from a donor save into saves without any (runtime/services/bonus.c)
    int village_in_hub;       // L / R at the Hub's / Pub's quest counter switch to Village quests (runtime/hle/villagehub.c)
    HpScale hp;               // large monster HP in Hub-type quests (runtime/hle/hpscale.c)
    float mouse_sensitivity;  // mouse look: times the hunt camera's angle per count (runtime/hle/mousecam.c), and
                              // the speed for full right stick tilt elsewhere is divided by it (runtime/host_input.c)
    float aspect_ratio;       // the picture's shape (width / height), 0: the window's; never below 16:10 (config.c)
    float fov;                // 3D camera field of view factor (1: the game's)
    int ui_anchor;            // where the HUD goes on a picture wider than 16:9: UI_*
    int background_input;     // the controller keeps working while the window is in the background (runtime/ui.c)
    int volume;               // host master volume, 0..100; independent of the game's music / SFX settings
    int button_icons;         // 0: Xbox, 1: Switch, 2: PlayStation (visual guides only)
    int language;             // 0: English, 1: Spanish (host menu only)
    int menu_scale;           // host UI text/layout scale, 50..200 percent
    int menu_confirm;         // independent confirmation policy for the host settings menu
    int confirm_exit;         // ask before closing the application
    int fsr;                  // [Upscaler] FSR 3.1: 1 on (runtime/nvn/vulkan/fsr.c), 0 off
    int fsr_quality;          // FSR_*: the render scale
    float fsr_sharpness;      // FSR's RCAS sharpening, 0..1
    int fsr_objmotion;        // FSR: motion vectors of moving objects (characters, monsters): 1 on, 0 camera only
    float fsr_reactive;       // FSR: reactive mask strength on the game's moving-object mask, 0 (off) .. 1
    int fsr_animsurf;         // FSR: surfaces animated through their texture (banners, water): 1 detected, 0 off
    int fsr_upscaler;         // [Upscaler] Upscaler: FSR_UP_3 (FSR 3.1), FSR_UP_4 (FSR 4, runtime/nvn/vulkan/fsr4.c) or
                              // FSR_UP_XESS (XeSS-SR, Windows: runtime/nvn/vulkan/xess.c)
    int updates;              // [Application] Updates: UPDATES_*: Android's start looks for a newer release once a day (Notices.java)
    int shader_prewarm;       // [Performance] ShaderPrewarm: translate the game's shaders at start-up (nvn/vulkan/exec.c)
    float draw_distance;      // [Graphics] DrawDistance: town NPCs' fade distance factor, 0 no limit (config.c npc_fade_dist2)
    int mute_in_background;   // [Audio] MuteInBackground: no sound while the window is not focused (config_audio_gain)
    int combo_window;         // [Controls] ComboInputWindow: COMBO_*, how long a press waits for a second button
    char ldn_server[256];     // [Multiplayer] Server: hub server for internet hubs (host[:port]); "" the default, "Off" none
    char ldn_key[64];         // [Multiplayer] Key: matchmaking key, hubs seen only by players with the same; "" public
    char chat_key[32];        // [Controls] ChatKey: the key that opens a line of chat (runtime/hle/chat.c), by SDL's
                              // name for it ("/", "Y"...); "" none
    int fxaa_mode;            // [Anti-aliasing] FXAAMode: FXAA_*, which FXAA draws while FXAA is on
    int smooth_gradients;     // [Graphics] SmoothGradients: the game's RGBA8 render targets as RGBA16 (nvn/vulkan/textures.c)
    int binds[BINDS][BIND_KEYS];  // [Keybinds]: BIND_* -> its keys (an SDL scancode or KEY_MOUSE + button; 0 none)
    int menu_theme;           // [Application] Theme: THEME_*, the settings menu's colours (runtime/settings_panel.cpp)
    int discord;              // [Discord] RichPresence: what you play, on your Discord profile (runtime/net/discord.c)
    int discord_hunter;       // [Discord] ShowHunter: your hunter's name and HR there too (runtime/hle/presence.c)
    int fill_screen;          // [Display] FillScreen: movies and menu backdrops cover a wider screen (nvn/vulkan/exec.c)
    int touch_controls;       // [Touch] Controls: TOUCH_*, the controls on the screen (runtime/touch.cpp)
    int touch_hud;            // [Touch] MoveHUD: the HUD moves out of the thumbs' way while they show (nvn/vulkan/exec.c)
    float touch_camera;       // [Touch] CameraSpeed: the camera's turn for a drag (1: about 90 degrees a screen height)
    float touch_opacity;      // [Touch] Opacity: of the controls, 0.05 .. 1
    int render_scale;         // [Display] RenderScale: RenderResolution Auto's 3D size, percent of the screen's (10..100)
    int touch_vibration;      // [Touch] Vibration: a short tick when a touch control is pressed (runtime/haptics.c)
    int phone_rumble;         // [Controls] PhoneRumble: the game's rumble on the phone's vibrator too (runtime/haptics.c)
    int show_stats;           // [Performance] ShowStats: the frame rate and the phone's temperature on screen (perfstats);
                              // a desktop: 0 off, 1 (On, the menu's Basic) with the GPU's temperature, 2 (Full) also
                              // the GPU's and the CPU's lines
    int pause_background;     // [Application] PauseInBackground: the game stops while the app is in the background
    int low_end;              // [Performance] LowEnd: 0 off, 1 a weak GPU's frame, 2 Toaster (LOW_END_TOASTER: all of it and more),
                              // 3 Brick (LOW_END_BRICK: Toaster's and more still)
    int lock_on;              // [Controls] LockOn: the camera stays on the monster, and with it a bow's or gun's shots (touch.cpp)
    // (every field's default is in config.c's CONFIG_DEFAULT_VALUES, by position: a new field needs one there)
    int shadows;              // [Performance] Shadows: 0 none drawn (nvn/vulkan/exec.c shadow_skipped)
    int adreno_fix;           // [Performance] AdrenoFix: 0 Auto, 1 Off (nvn/vulkan/device.c msaa_floor)
    int bloom;                // [Performance] Bloom: 0 the bloom and depth of field chain is left out (nvn/vulkan/exec.c lowend_skipped)
    int reverb;               // [Audio] Reverb: 0 the game's reverb effects let the sound through dry (services/audio.c)
    int touch_show[TB_COUNT]; // [Touch] Show*: which of the game's buttons are on the screen in a hunt (runtime/touch.cpp)
    int thanks_shown;         // [Application] ThanksShown: the thank-you shown once, after the credits of the first start,
                              // was closed (settings_panel.cpp draw_thanks); from then on only Credits & Licenses shows it
    char touch_combo[TOUCH_COMBOS][32];  // [Touch] Combo1..: the game's buttons one screen button presses together
                                         // ("A+X"; config_combo_mask); "" none
    int touch_combo_pad[TOUCH_COMBOS];   // [Touch] Combo1Pad..: PADB_*, a controller's button that does the same
    char gpu[256];            // [Display] GPU: the Vulkan device's name (nvn/vulkan/device.c pick_device); "Auto" or "" the
                              // best one (MHGU_GPU=<index> overrides)
    int menu_hint_seen;       // [Application] MenuHintSeen (a desktop): the settings menu was opened once, so the notice
                              // at the start that says how (overlay.cpp menu_hint) no longer shows
    int mouse_menus;          // [Controls] MouseMenus (a desktop): in the game's menus the mouse points and clicks
                              // (runtime/hle/mousemenu.c, host_input.c); off, it turns the camera there as elsewhere
    int grass;                // [Performance] Grass: 0 the game's grass fields (its uGrass2 units) are not drawn
                              // (runtime/hle/grass.c; the Marshland's area 8 slowed weak phones down: #85, #121, #159)
    int lock_buttons;         // [Touch] LockOnButtons: L and the target button were shown once for the lock-on (up to
                              // 0.1.9.2 its padlock and long press were L's; the target button changes its monster:
                              // touch.cpp); a file without it (0.1.8 and before, both off by default) gets both shown
                              // (config.c)
    int online_notice;        // [Multiplayer] OnlineNoticeShown: the notice about playing online (which server, and that it
                              // sees the player's IP address) was closed; until then nothing reaches a hub server
                              // (runtime/net/ldn.c, settings_panel.cpp's card)
    int pause_menu;           // [Application] PauseInMenu (Android): the game waits while the settings menu is open and the
                              // player plays alone (runtime/overlay.cpp; #94)
    char ldn_recent_server[LDN_RECENT][256];  // [Multiplayer] RecentServer1..: the hub servers typed and saved, the last
                                              // first, none of the short list's (the menu's list: settings_panel.cpp)
    char ldn_recent_key[LDN_RECENT][64];      // [Multiplayer] RecentKey1..: the matchmaking keys typed and saved, the same
    int gyro_aim;             // [Controls] GyroAim: aiming a bow or a bowgun, turning the phone (or a controller with a gyro)
                              // turns the aim too, from where it was as the aim began (runtime/host_input.c gyro_update)
    float gyro_sensitivity;   // [Controls] GyroSensitivity: the aim's turn for a turn of the phone (GYRO_SENS_MIN..MAX)
    int effects;              // [Performance] Effects: 0 the game's particle effects are not drawn (runtime/hle/effects.c)
    // Crossplay with emulators (runtime/net/net.h, xroom.c, ryuldn.c; the menu's Multiplayer page). Each one's default is
    // zero, so none needs a value in CONFIG_DEFAULT_VALUES (kept last for that)
    int crossplay;            // [Multiplayer] Crossplay: XPLAY_* (net.h): 0 Off, the port's own hubs
    char xroom[256];          // [Multiplayer] Room: a yuzu-family room (Eden, Citron, Sudachi...): host[:port] (24872)
    char xroom_password[64];  // [Multiplayer] RoomPassword: the room's, if it has one
    char xnick[24];           // [Multiplayer] Nickname: ours in a room (4 to 20 letters, digits, spaces, . _ -); "" one made up
    char ryu_server[256];     // [Multiplayer] RyujinxServer: a Ryujinx LDN server, host[:port]; "" the default (net.h)
    char ryu_passphrase[64];  // [Multiplayer] RyujinxPassphrase: a private game's (Ryujinx-xxxxxxxx); "" public
    int xroom_host;           // [Multiplayer] RoomHost: this app hosts the room (runtime/net/xroomhost.c) and joins it
    int xroom_host_port;      // [Multiplayer] RoomHostPort: its UDP port; 0 the rooms' usual 24872
    int flex_cancel;          // [Comforts] FlexCancel (1.0.1): the stick, A, B, X or Y ends the flex after a drink or a meal
                              // (runtime/hle/flexcancel.c); off, the whole flex as the game does
    int touch_cam_smooth;     // [Touch] CameraSmoothing (1.0.1, gu-native #244): a drag's turn of the camera spread over a
                              // moment, 0 (off, as before) to 100 (runtime/touch.cpp cam_smooth)
    int camera_shake;         // [Controls] CameraShake (1.0.1, #244): the hunt camera shakes while the game rumbles, 0 (off)
                              // to 100 (runtime/hle/mousecam.c shake)
    // The colour filter and the HDR output (runtime/colour_filter.h; the menu's Graphics & Audio > Colour). Each one's
    // default is 0 (neutral, off), so none needs a value in CONFIG_DEFAULT_VALUES either
    int colour_hue;           // [Colour] Hue: degrees, -180..180
    int colour_temperature;   // [Colour] Temperature: -100..100 (+ warmer)
    int colour_tint;          // [Colour] Tint: -100..100 (+ magenta, - green)
    int colour_brightness;    // [Colour] Brightness: -100..100
    int colour_contrast;      // [Colour] Contrast: -100..100
    int colour_saturation;    // [Colour] Saturation: -100..100
    int colour_gamma;         // [Colour] Gamma: -100..100 (+ brighter mid-tones)
    int hdr;                  // [Colour] HDR: the window image in HDR10 where the screen and the driver offer it (a start-up
                              // setting: nvn/vulkan/device.c; falls back to SDR, logged, where they don't)
    int hdr_brightness;       // [Colour] HDRBrightness: -100..100, the paper white 203 nits times 2^(x/100)
    int hdr_highlights;       // [Colour] HDRHighlights: -100..100, how far the picture's brightest part goes towards the
                              // screen's peak (0: half of the way)
    int frame_gen;            // [Graphics] FrameGen: a made-up picture between each two of the game's, at half the display's
                              // rate or less (nvn/vulkan/framegen.c); off by default (0: nothing in CONFIG_DEFAULT_VALUES)
    int upscale_sharp;        // [Display] UpscaleFilter (1.0.1, gu-native #247): a 3D picture smaller than the screen scaled
                              // up by its nearest pixels (Sharp, 1) instead of linearly (Smooth, 0: the default, as before);
                              // FSR off only (nvn/vulkan/fsr.c scale_to_stand, exec.c vk_present_draw)
    int ps1_filter;           // [Graphics] PS1Filter (1.0.1.1, the owner's after a suggestion; off by default, 0: nothing in
                              // CONFIG_DEFAULT_VALUES; live): the look of the 3D games of the late 90s, style only (no
                              // setting changes): the 3D world's textures by their nearest texels, a mip level or two
                              // smaller (nvn/vulkan/textures.c vk_sampler_ps1, exec.c texture_info), the 3D picture in
                              // 15-bit colour with a 4x4 ordered dither under the HUD (ps1.c, exec.c vk_ps1_dither), and
                              // over the game's picture, never the overlay, faint scanlines that flicker as an interlaced
                              // screen's (exec.c vk_present_draw, shaders.c present.color)
    int text_outline;          // [Graphics] TextOutline: dark outline around quest dialogue/help text
    int hud_shrink;            // [Display] HUDSize: 0..40, 100 minus this value
    int detailed_log;          // [Application] DetailedLog: opt-in subsystem diagnostics for Forge, graphics, input, audio, network, imports and saves
    int jit;                  // [Performance] JIT: use the Android ARM64 interpreter JIT for Forge/mod code
    int lag_compensation;      // [Multiplayer] LagCompensation: native Local Play hit reports and integrity checks
    int reshade_hud_protect;   // [Graphics] ReShadeHUDProtect: apply color-only ReShade before the first HUD draw
    int play_with_mhxx;        // [Multiplayer] PlayWithMHXX: hubs shared with the MHXX port
    int sharpen_cancel;        // [Advanced] SharpenCancel: B rolls out of sharpening
    int rewards_no_limit;      // [Advanced] RewardsNoTimeLimit: no countdown on quest rewards
    int end_wait;              // [Advanced] EndWait: the held button pair that ends the carving wait
    float end_wait_hold;       // [Advanced] EndWaitHold: seconds the pair must be held
    float fsr1_sharpness;      // [Display] FSR1Sharpness: FSR 1 RCAS sharpness, 0..1
    int full_textures;         // [Graphics] FullTextures: retain largest 3D texture mip levels on low-RAM Android devices
    int bcn_gpu_decode;        // [Graphics] BCGPUDecode: use Vulkan compute for BC1-BC5, CPU fallback when off
    int performance_monitor;  // [Application] PerformanceMonitor: low-overhead periodic performance summaries
    int fix_walk_cycle;       // [Graphics] FixWalkCycle: the village walk's root motion evened out as it loads (hle/walkcycle.c)
    int compat_mode;          // [Graphics] CompatibilityMode: Vulkan fallbacks for drivers that need them (nvn/vulkan/device.c)
    int near_leaves;          // [Performance] NearLeaves: fade cutout foliage close to the camera (nvn/vulkan/exec.c)
    int part_sync;            // [Multiplayer] PartSync: immediate large-monster part-break synchronization
    int mod_logging;          // [Application] ModLogging: include detailed mod, Forge and guest/plugin diagnostics in log.txt
    int ldn_direct;            // [Multiplayer] Direct: peer-to-peer hole punching for internet hubs
    int monster_bars;           // [Advanced] MonsterHealthBars: show large monsters' current HP in the HUD
} Config;
enum { END_WAIT_ZL_ZR, END_WAIT_L_R, END_WAIT_OFF };
#define END_WAIT_HOLD_MIN 0.5f
#define END_WAIT_HOLD_MAX 5.0f
// The crossplay settings as the network threads read them (config_live_crossplay)
typedef struct {
    int mode;  // XPLAY_*
    char room[256], password[64], nick[24], ryu_server[256], ryu_passphrase[64];
    int host, host_port;  // RoomHost, RoomHostPort (0: 24872)
} XplayLive;
// The remembered lists (Config's ldn_recent_*: n entries of `width` bytes, the last first, no empty one between): add puts
// a value at the front once (nocase: compared as host names are; an empty one is nothing), the last one dropped when it
// is full; remove takes it out, the rest moving up (false: it wasn't there)
void config_recent_add(char *list, int n, size_t width, const char *value, bool nocase);
bool config_recent_remove(char *list, int n, size_t width, const char *value, bool nocase);
uint32_t config_combo_mask(const char *text);  // "A+X" -> the BTN_* bits, 0 if there is nothing or anything else in it
void config_combo_text(uint32_t mask, char *out, size_t size);  // and back
// The hub server used when ini Server is empty (runtime/net/ldn.c, server/): a community server that speaks this port's
// protocol (PROTO_VERSION 2, LOBBY_PROTO 1), where players of 0.1.6 and later already meet. The project runs none.
// LDN_SERVERS: the menu's short list, the default first ("Custom..." types any other, Off is none).
#define LDN_DEFAULT_SERVER "hunterhubid-gu-hub.duckdns.org"
#define LDN_SERVERS {LDN_DEFAULT_SERVER}
// Default community hub for MHGU <-> MHXX crossplay when Server is empty.
#define XPLAY_DEFAULT_SERVER "meoli.viewdns.net"
#define RENDER_SCALE_MIN 10  // [Display] RenderScale's least: any percent from it to 100 (the menu's 3D resolution; config.c
                             // keeps the 3D picture 320x180 at least)
#define LOW_END_SCALE 40  // what the menu's Low-end mode sets: RenderScale, FPS
#define LOW_END_FPS 30
// [Performance] FPS: the most a phone takes; a desktop also takes more, up to FPS_UNLIMITED ("Unlimited" in the file
// and the menu: as many frames as the PC draws, the engine's limiter at 1 ms a frame, which no frame here is faster than).
// The least, FPS_MIN (1.0.1: 30 before; for the weakest phones, players asked for 20): the engine's frame step is in 60
// fps frames (runtime/hle/vi.c), 4 of them at 15, which it caps at 16
#define FPS_MIN 15
#define FPS_PHONE_MAX 240
#define FPS_UNLIMITED 1000
#ifdef __ANDROID__
#define FPS_MAX 120
#else
#define FPS_MAX FPS_UNLIMITED
#endif
#define LOW_END_TOASTER 2   // LowEnd = Toaster: everything for speed and the battery (config.c, textures.c, the menu)
#define TOASTER_SCALE 25    // what the menu's Toaster sets: RenderScale (and LOW_END_FPS)
#define TOASTER_HUD_LINES 540  // Toaster (and Brick): the HUD's picture at most this tall (config.c, fsr.c's output)
// LowEnd = Brick (1.0.1.1, the owner's): below Toaster, for the weakest phones: all of Toaster's (each `>= LOW_END_TOASTER`)
// and a smaller 3D picture, and the 3D world's textures by their nearest texels from mip level PS1_TEX_LEVEL at the
// largest (less to read from memory: nvn/vulkan/exec.c texture_info), which looks like a game of the late 90s
#define LOW_END_BRICK 3
#define BRICK_SCALE 15      // what the menu's Brick sets: RenderScale (and LOW_END_FPS); config.c keeps 320x180 at least
// (a desktop) how tall the menu's Low-end mode, Toaster and Brick make the 3D picture, whatever the screen:
// config_lowend_scale
#define LOW_END_LINES 720
#define TOASTER_LINES 540
#define BRICK_LINES 360
// [Graphics] PS1Filter's and Brick's textures: their nearest texels, from the game's mip level PS1_TEX_LEVEL at the largest
// (the owner's reference: the suggestion's screenshot)
#define PS1_TEX_LEVEL 5
enum { UPDATES_OFF, UPDATES_ON };  // (an older file's Ask and Auto: On; Never: Off)
enum { THEME_GOLD, THEME_BLUE, THEME_HUNTER };  // [Application] Theme
enum { UI_CENTER = 1, UI_21_9, UI_32_9, UI_EDGES };  // the middle 16:9, 21:9, 32:9, the picture's sides
enum { FSR_UP_3, FSR_UP_4, FSR_UP_XESS };  // [Upscaler] Upscaler (a start-up setting: the device is made for it)
enum { FSR_NATIVE, FSR_QUALITY, FSR_BALANCED, FSR_PERFORMANCE, FSR_ULTRA_PERFORMANCE };  // output / render: 1, 1.5, 1.7, 2, 3

extern Config g_config;
int config_live_performance_monitor(void); // [Application] PerformanceMonitor: low-overhead periodic performance sampling
int config_live_mod_logging(void);         // [Application] ModLogging: include detailed mod, Forge and guest/plugin log lines
int config_live_monster_bars(void);        // [Advanced] MonsterHealthBars: live monster HUD bars
extern uint32_t g_render_size[2];  // read by the game code (tools/gen.py PATCHES: its docked render size)
extern float g_render_aspect;      // the picture's shape, 16:10 or wider: the 3D cameras' aspect (tools/gen.py PATCHES)
extern float g_fov_scale;          // boot diagnostic value; camera_fovy reads config_live_fov()
extern uint32_t g_ui_size[2];      // the game's 2D canvas size (tools/gen.py PATCHES: 0xdbcd48, 0xdbcd54)
extern float g_ui_anchor_aspect;   // the HUD's width / height, 16:9 .. g_render_aspect (nvn/vulkan/exec.c)
extern uint32_t g_fsr_output[2];   // FSR on: the size it upscales to (what g_render_size would be without it), else 0
extern const char *g_fsr_unavailable;  // FSR chosen but it can't run on this GPU (nvn/vulkan/device.c, fsr.c): why; NULL
                                   // otherwise (its quality's 3D size is then scaled up plainly, fsr.c plain_fallback)
extern int g_scaled_3d;            // FSR off and the 3D picture smaller than at 100% (RenderScale, a smaller RenderResolution):
                                   // what [Display] UpscaleFilter scales up (config_load)
extern float g_fsr_lod_bias;       // FSR on: texture LOD bias for the lower render size, log2(render / output); else 0
extern const char *g_fsr4_fallback;  // Upscaler = FSR4 but FSR 3.1 runs: why, for the settings panel (nvn/vulkan/fsr4.c); else NULL
extern const char *g_xess_fallback;  // Upscaler = XeSS but FSR 3.1 runs: why, for the settings panel (nvn/vulkan/xess.c); else NULL
float camera_fovy(float fovy, float aspect);  // a 3D camera's vertical field of view for its aspect (gen.py PATCHES)
float config_last_projection_fovy_degrees(void); // last effective vertical projection FOV, zero until captured
// (a desktop) the window's new size in pixels: with AspectRatio = Auto the picture takes its shape at once (config.c)
void config_window_shape(int w, int h);
#ifndef __ANDROID__
// (a desktop) the RenderScale the menu's Low-end mode (1) or Toaster (LOW_END_TOASTER) sets for these settings: the 3D
// picture LOW_END_LINES or TOASTER_LINES tall on the screen it is fitted to (config.c)
int config_lowend_scale(const Config *c, int mode);
#endif

void config_load(void);  // before the window and the guest start
void config_path(char *buf, size_t size);  // the settings file (MHGU_CONFIG, else mhgurecomp.ini)

// The settings of the file, one row each (config.c g_settings): what reads, writes and checks them, and what the
// settings menu (settings_panel.cpp) marks as needing a restart. Quest<number> entries ([Monster HP]) are apart: hp.quest.
enum { SET_BOOL, SET_INT, SET_FLOAT, SET_FACTOR, SET_CHOICE, SET_SIZE, SET_ASPECT, SET_TEXT, SET_KEYS };
typedef struct {
    const char *section, *key;  // [section] and key; "FPS|FrameRate": other spellings of the key it reads too
    int kind;                   // SET_*
    size_t field, field2;       // offsetof(Config, ...): the value (SET_SIZE: width; field2 its height)
    float min, max;             // SET_INT, SET_FLOAT, SET_FACTOR: the range
    // SET_CHOICE: the values as the file writes them, ',' between them, each with other spellings it reads after '|'
    // ('*' at the end: anything starting so); SET_SIZE: the spelling of 0x0 ("Desktop|Auto")
    const char *choices;
    const int *values;          // SET_CHOICE: each choice's value (NULL: 0, 1, 2...)
    bool restart;               // takes effect at the next start, not at once
    const char *error;          // config_validate's message for a bad value (English: settings_locale.h translates)
} ConfigSetting;
extern const ConfigSetting g_settings[];
extern const int g_nsettings;
const ConfigSetting *config_setting(const char *key);  // by key or another spelling of it; NULL: none
bool config_parse(const ConfigSetting *s, const char *value, Config *c);  // a value as the file has it into *c
void config_format(const ConfigSetting *s, const Config *c, char *buf, size_t size);  // as the file writes it
bool config_valid(const ConfigSetting *s, const Config *c);
bool config_equal(const ConfigSetting *s, const Config *a, const Config *b);
bool config_restart_key(const char *key);  // the setting takes effect at the next start
bool config_range(const char *key, float *min, float *max);  // a number setting's range
bool config_help(const char *key, char *buf, size_t size);  // what the default ini's comments say of it (the menu's help)
// [Keybinds]: a key's or mouse button's name as the file writes it and the menu shows it (SDL's, "Mouse Left"...;
// "" for one that has none), and the code a name is for (0: none of them)
const char *config_key_name(int code);
int config_key_code(const char *name);
const ConfigSetting *config_bind_setting(int bind);  // the [Keybinds] row of BIND_*

// File values, before environment overrides and automatic resolution are resolved.
void config_store_loaded(const Config *config);
Config config_editable(void);
Config config_defaults(void);
bool config_save(const Config *config, char *error, size_t error_size);
bool config_validate(const Config *config, char *error, size_t error_size);
// Immutable boot settings stay in g_config. These getters are atomic live values.
void config_runtime_init(const Config *effective); // After environment/Auto resolution at startup.
float config_live_fps(void);
float config_live_fov(void);
float config_live_mouse_sensitivity(void);
float config_live_draw_distance(void);
int config_live_fxaa(void);
int config_live_msaa(void);
int config_live_vsync(void);
int config_live_face_buttons(void);
int config_live_stick_camera_smoothing(void);
int config_live_camera_key_speed(void);  // [Controls] CameraKeySpeed (degrees a second)
int config_live_menu_confirm(void);
int config_live_background_input(void);
int config_live_combo_window(void);
int config_live_chat_key(void);  // [Controls] ChatKey as an SDL scancode (0: none)
int config_live_bind(int bind, int slot);  // [Keybinds]: one of BIND_*'s keys (Config.binds)
int config_live_fxaa_mode(void);
int config_live_smooth_gradients(void);
int config_live_discord(void);         // [Discord] RichPresence
int config_live_discord_hunter(void);  // [Discord] ShowHunter
int config_live_touch_controls(void);  // [Touch] (runtime/touch.cpp)
int config_live_touch_hud(void);
int config_live_lock_on(void);
int config_live_gyro_aim(void);           // [Controls] GyroAim
float config_live_gyro_sensitivity(void); // [Controls] GyroSensitivity
int config_live_mouse_menus(void);  // [Controls] MouseMenus (a desktop's; 0 on a phone)
int config_live_touch_show(int button);        // TB_*
uint32_t config_live_touch_combo(int index);   // its buttons (config_combo_mask)
int config_live_touch_combo_pad(int index);    // PADB_*
float config_live_touch_camera(void);
int config_live_touch_cam_smooth(void);  // [Touch] CameraSmoothing (0..100)
int config_live_camera_shake(void);      // [Controls] CameraShake (0..100)
float config_live_touch_opacity(void);
int config_live_touch_vibration(void);  // [Touch] Vibration
int config_live_phone_rumble(void);     // [Controls] PhoneRumble
int config_live_show_stats(void);       // [Performance] ShowStats
int config_live_generation(void);      // counts the live settings' publishes (runtime/touch.cpp: a frame's key)
int config_live_pause_background(void); // [Application] PauseInBackground
int config_live_pause_menu(void);       // [Application] PauseInMenu
int config_live_shadows(void);          // [Performance] Shadows
int config_live_bloom(void);            // [Performance] Bloom
int config_live_frame_gen(void);        // [Graphics] FrameGen (nvn/vulkan/framegen.c)
int config_live_upscale_sharp(void);    // [Display] UpscaleFilter: UPSCALE_* (nvn/vulkan/fsr.c, exec.c)
float config_live_fsr1_sharpness(void); // [Display] FSR1Sharpness (nvn/vulkan/exec.c)
void config_upscale_test(int sharp);    // (tests: MHGU_CONTROL "upscale 0|1|2") as if saved, until the next save
int config_live_grass(void);
int config_live_near_leaves(void); // [Performance] NearLeaves: cutout foliage fade at the camera            // [Performance] Grass
int config_live_effects(void);          // [Performance] Effects
int config_live_reverb(void);           // [Audio] Reverb
int config_live_ps1_filter(void);       // [Graphics] PS1Filter (nvn/vulkan/exec.c, ps1.c, fsr.c)
int config_live_reshade_hud_protect(void); // [Graphics] ReShadeHUDProtect (nvn/vulkan/exec.c)
void config_ps1_test(int on);
int config_live_text_outline(void);      // [Graphics] TextOutline (nvn/vulkan/exec.c)
void config_text_outline_test(int on);
int config_live_hud_shrink(void);        // [Display] HUDSize (runtime/hud_parts.h, nvn/vulkan/exec.c)
bool config_hud_preview(const Config *draft);
void config_hud_test(int shrink);           // (tests: MHGU_CONTROL "ps1 0|1") as if saved, until the next save
// [Colour] (runtime/colour_filter.h ColourAdjust; the window image's pass, nvn/vulkan/exec.c): the saved values, or while
// the settings menu is open the ones being adjusted there (config_colour_preview), so the picture shows them at once
struct ColourAdjust;
void config_live_colour(struct ColourAdjust *out);
void config_live_hdr(int *brightness, int *highlights);  // [Colour] HDRBrightness, HDRHighlights (the preview's too)
// (the settings menu, its thread) the colour being adjusted, from the draft, every frame the menu is open; NULL as it
// closes: the saved values again (a change not saved goes with the menu)
void config_colour_preview(const Config *draft);
// (tests: the control file's "colour", runtime/host_input.c) the seven values in ColourAdjust's order, over the saved ones
// and the menu's; NULL: none
void config_colour_test(const int *values);
void config_live_test(const Config *c);  // (config.c: a test run's overrides of Shadows, Bloom, Grass, FPS; not saved)
void config_live_ldn(char *server, size_t server_size, char *key, size_t key_size);  // [Multiplayer] Server, Key
int config_live_online_notice(void);  // [Multiplayer] OnlineNoticeShown
int config_live_lag_compensation(void);  // [Multiplayer] LagCompensation
int config_live_part_sync(void);          // [Multiplayer] PartSync
int config_live_ldn_direct(void);          // [Multiplayer] Direct: sampled when a peer link is created
int config_live_sharpen_cancel(void);
int config_live_rewards_no_limit(void);
int config_live_end_wait(void);
float config_live_end_wait_hold(void);
void config_live_crossplay(XplayLive *out);  // [Multiplayer] Crossplay, Room, RoomPassword, Nickname, Ryujinx*
bool config_restart_required(const Config *draft); // Raw cold fields vs this process's startup INI values.
float config_audio_gain(void);  // atomic, safe on audio threads; 0 while muted in the background
void config_window_focus(bool focused);  // the window got / lost the focus (runtime/host_input.c)
int config_language(void);     // last saved UI language, atomic across host threads
bool config_confirm_exit(void); // atomic, safe on the host main thread

#ifdef __cplusplus
}
#endif
