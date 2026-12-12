// ---------------------------------------------------------------------------
// rosep - external ESP for ROS Legacy.
//
// There is no kernel component here on purpose. MiraeAC is usermode only: no
// service, no driver, no scheduled task. The only thing standing between an
// external reader and the game is a deny-everything DACL on ros64.exe, and an
// elevated process with SeDebugPrivilege explicitly enabled walks straight
// through it. ReadProcessMemory is enough, so this stays a plain user process
// and nothing has to be signed, loaded, or unloaded.
//
// ---------------------------------------------------------------------------
// Structure. Every part below is included into this one translation unit,
// in this order, inside the anonymous namespace that follows. Nothing here
// is compiled separately, so the object code is the file this used to be.
//
//   00_plan_gate
//   01_offsets
//   02_memory_access
//   03_frame_cost_meter
//   04_process_setup
//   05_camera
//   06_projection
//   07_skeletal_rig_overlay
//   08_entities
//   09_player_names
//   10_friend_marking
//   11_manual_friend_marking
//   12_airborne_descent_tracking
//   13_character_classifier
//   14_overlay
//   15_aim_key_binding
//   16_settings
//   17_config
//   18_team_snap
//   19_config_io
//   20_rendering
//   21_off_screen_arrows
//   22_radar
//   23_aimbot
//   23a_no_recoil
//   24_riders
//   25_landing_watch
//   26_fallback_skeleton
//   27_render_frame
//   28_session_cache_hygiene
//   29_neox_python_ray_redirect
//   30_silent_aim_tracking
//   31_physics_controller
//   32_entry
//   33_screenshots
//   34_run_loop
//   35_usage
//   36_entry_point
// ---------------------------------------------------------------------------

// Layout, all verified against a live match:
//
//   MainApp          base + 0x31F53C0 (static singleton, 0x1431F53C0 in the
//                    dumped image; the RVA is what matters)
//   ClientApp        *(MainApp + 0x18)
//   entity map       ClientApp + 0xFC0
//                      +0x00  float load factor (1.0, not a count)
//                      +0x08  sentinel node
//                      +0x10  count
//   node             +0x00 next, +0x10 id, +0x18 key, +0x20 ptr to slot
//   entity           slot value is obfuscated; see DeobfuscatePointer
//   position         entity + 0x1C, three floats
//
//   camera chain     base + 0x3202B70 -> +0x10 -> +0x900 -> +0x18 -> +0x38
//   eye              holder + 0xC8
//   basis            holder + 0xE0   right, up, forward, stride 12
//
// The matrix at holder + 0x188 is NOT used. It is the transpose of the world
// matrix at holder + 0x148 and it is only refreshed when the dirty byte at
// +0x1C9 is clear, so it is frequently a frame or more stale. Worse, at the
// moment it was first read it belonged to a completely different camera -
// solving its translation back against the eye put it thirty thousand units
// away. Building the view from the eye and the basis is exact and costs
// nothing.
//
// Build: build.ps1
// ---------------------------------------------------------------------------

#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <dwmapi.h>
#include <wincodec.h>

#pragma comment(lib, "windowscodecs.lib")

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

#include <d3d11.h>
#include <dxgi.h>

#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "../loader/src/aegis_logo_data.h"
#include "nl_ui.hpp"
#include "updater.hpp"

#ifndef ROSESP_VERSION_STR
#define ROSESP_VERSION_STR "1.0.0"
#endif

#include "aegis_guard.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <map>
#include <mutex>
#include <thread>
#include <atomic>

// The backend header leaves this declaration commented out on purpose, to keep
// <windows.h> out of it. The line below is the one it asks the caller to copy.
// It has to sit outside the anonymous namespace this file lives in, or the
// definition in the backend translation unit is a different, internal-linkage
// symbol and the call fails at link time.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg,
                                                             WPARAM wParam, LPARAM lParam);


namespace {

// Order matters: a part uses what the parts above it define.

#include "src/00_plan_gate.inc"
#include "src/01_offsets.inc"
#include "src/02_memory_access.inc"
#include "src/03_frame_cost_meter.inc"
#include "src/04_process_setup.inc"
#include "src/05_camera.inc"
#include "src/06_projection.inc"
#include "src/07_skeletal_rig_overlay.inc"
#include "src/08_entities.inc"
#include "src/09_player_names.inc"
#include "src/10_friend_marking.inc"
#include "src/11_manual_friend_marking.inc"
#include "src/12_airborne_descent_tracking.inc"
#include "src/13_character_classifier.inc"
#include "src/14_overlay.inc"
#include "src/15_aim_key_binding.inc"
#include "src/16_settings.inc"
#include "src/17_config.inc"
#include "src/18_team_snap.inc"
#include "src/19_config_io.inc"
#include "src/20_rendering.inc"
#include "src/21_off_screen_arrows.inc"
#include "src/22_radar.inc"
#include "src/23_aimbot.inc"
#include "src/23a_no_recoil.inc"
#include "src/23b_skin_changer.inc"
#include "src/24_riders.inc"
#include "src/25_landing_watch.inc"
#include "src/26_fallback_skeleton.inc"
#include "src/27_render_frame.inc"
#include "src/28_session_cache_hygiene.inc"
#include "src/29_neox_python_ray_redirect.inc"
#include "src/30_silent_aim_tracking.inc"
#include "src/31_physics_controller.inc"
#include "src/32_entry.inc"
#include "src/33_screenshots.inc"
#include "src/34_run_loop.inc"
#include "src/35_usage.inc"

} // namespace

#include "src/36_entry_point.inc"
