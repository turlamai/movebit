#pragma once

// Mubi（沐比）for the WinUI host — the canonical character from the v1
// design system (issue #56; assets/mubi/tokens.json + docs/MUBI-DESIGN-
// SYSTEM.md). Renders the canonical path data with GDI+ into a per-pixel-
// alpha layered window (UpdateLayeredWindow), so the character floats
// free on the desktop exactly like the macOS panel — no card behind it.
// Pixels where alpha is 0 are click-through automatically; the whole
// window never activates.
//
// Safety contract (issue #54): WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
// WS_EX_TOOLWINDOW; Done / Later / Hide / Focus live in the tray menu on
// every host.
//
// Geometry: the path data below is the canonical master data (generator:
// scripts/gen-mubi-art.mjs). Verify against assets/mubi/tokens.json when
// touching art — never redraw or approximate.

#include "pch.h"
#include "I18n.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include <gdiplus.h>

namespace winrt::RivetHost::implementation {

// Headless packaged acceptance skips the companion so the UIA probe sees
// exactly the main window (mirrors the macOS acceptance posture).
inline bool acceptance_mode() {
  static bool const value = [] {
    char buffer[16] = {};
    size_t size = 0;
    getenv_s(&size, buffer, sizeof(buffer), "MOVEBIT_ACCEPTANCE");
    if (size == 0 || buffer[0] != '1') return false;
    // Opt in only on an interactive test desktop; preserve headless CI.
    char visual[16] = {};
    size_t visual_size = 0;
    getenv_s(&visual_size, visual, sizeof(visual), "MOVEBIT_VISUAL_ACCEPTANCE");
    return visual_size == 0 || visual[0] != '1';
  }();
  return value;
}

// Stage tracer for packaged-desktop diagnosis: appends one line per step to
// %TEMP%\RivetHost-mubi.log so a broken companion names the exact stage
// (no debugger required on the test machine).
inline void mubi_trace(char const* stage) {
  wchar_t path[MAX_PATH]{};
  DWORD const n = ::GetTempPathW(MAX_PATH, path);
  if (n == 0 || n >= MAX_PATH) return;
  std::wstring const file = std::wstring(path) + L"RivetHost-mubi.log";
  HANDLE h = ::CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  wchar_t line[160]{};
  int const len = swprintf_s(line, L"%llu %hs\r\n",
                             static_cast<unsigned long long>(::GetTickCount64()),
                             stage);
  if (len > 0) {
    DWORD written = 0;
    ::WriteFile(h, line, static_cast<DWORD>(len * sizeof(wchar_t)), &written,
                nullptr);
  }
  ::CloseHandle(h);
}

namespace mubi_detail {

// One mapping for both saving a drag and restoring it after a display or
// work-area change. If an axis cannot move, keep its prior normalized
// placement instead of destroying it while the work area is temporarily small.
struct PlacementAxis {
  LONG origin;
  LONG travel;
  LONG margin;

  static constexpr PlacementAxis Make(LONG start, LONG extent, LONG size) {
    LONG const travel = std::max<LONG>(0, extent - size);
    return {start, travel, std::min<LONG>(16, travel / 2)};
  }

  constexpr LONG Range() const { return travel - 2 * margin; }

  constexpr LONG Position(std::int64_t fraction) const {
    return origin + margin + static_cast<LONG>(
        Range() * std::clamp<std::int64_t>(fraction, 0, 1000) / 1000);
  }

  // Win32 headers define the legacy macro 'near'; avoid it as an identifier.
  constexpr LONG Dock(bool leading) const {
    return origin + (leading ? margin : travel - margin);
  }

  constexpr std::int64_t Save(LONG position, std::int64_t previous) const {
    if (Range() == 0) {
      return previous < 0 ? 500 : std::clamp<std::int64_t>(previous, 0, 1000);
    }
    auto const offset = std::clamp<std::int64_t>(
        static_cast<std::int64_t>(position) - origin - margin, 0, Range());
    return (offset * 1000 + Range() / 2) / Range();
  }
};

static_assert(PlacementAxis::Make(-1920, 1920, 320).Position(1000) == -336);
static_assert(PlacementAxis::Make(-1920, 1920, 320).Save(-336, -1) == 1000);
static_assert(PlacementAxis::Make(100, 109, 100).Dock(false) == 105);
static_assert(PlacementAxis::Make(100, 109, 100).Save(105, -1) == 1000);
static_assert(PlacementAxis::Make(100, 108, 100).Save(104, 850) == 850);
static_assert(PlacementAxis::Make(100, 90, 100).Position(1000) == 100);
static_assert(PlacementAxis::Make(100, 90, 100).Save(100, 850) == 850);
static_assert(PlacementAxis::Make(0, 200, 100).Save(-100, -1) == 0);
static_assert(PlacementAxis::Make(0, 200, 100).Save(500, -1) == 1000);

// ---- GDI+ lifetime ---------------------------------------------------------

inline ULONG_PTR gdiplus_token() {
  static ULONG_PTR token = [] {
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR t = 0;
    GdiplusStartup(&t, &input, nullptr);
    return t;
  }();
  return token;
}

// ---- canonical path parsing (absolute M/L/C/Z only) ------------------------

inline void skip_separators(char const*& it, char const* end) {
  while (it != end && (*it == ' ' || *it == ',')) ++it;
}

inline double read_number(char const*& it, char const* end) {
  skip_separators(it, end);
  std::string digits;
  if (it != end && (*it == '-' || *it == '+')) {
    digits.push_back(*it);
    ++it;
  }
  while (it != end && (isdigit(static_cast<unsigned char>(*it)) ||
                       *it == '.')) {
    digits.push_back(*it);
    ++it;
  }
  return digits.empty() ? 0.0 : std::atof(digits.c_str());
}

inline Gdiplus::PointF read_point(char const*& it, char const* end) {
  double const x = read_number(it, end);
  double const y = read_number(it, end);
  return Gdiplus::PointF(static_cast<float>(x), static_cast<float>(y));
}

// Builds a closed/ open GDI+ path from a canonical M path string.
inline void parse_path(char const* d, bool closed,
                       Gdiplus::GraphicsPath& path) {
  Gdiplus::PointF current(0, 0);
  char const* it = d;
  char const* end = d + std::strlen(d);
  while (it != end) {
    skip_separators(it, end);
    if (it == end) break;
    char const command = *it;
    ++it;
    if (command == 'M') {
      current = read_point(it, end);
      path.StartFigure();
    } else if (command == 'L') {
      Gdiplus::PointF const p = read_point(it, end);
      path.AddLine(current, p);
      current = p;
    } else if (command == 'C') {
      Gdiplus::PointF const c1 = read_point(it, end);
      Gdiplus::PointF const c2 = read_point(it, end);
      Gdiplus::PointF const p3 = read_point(it, end);
      path.AddBezier(current, c1, c2, p3);
      current = p3;
    } else if (command == 'Z') {
      path.CloseFigure();
    }
  }
  if (closed) path.CloseFigure();
}

inline Gdiplus::Color argb(BYTE a, char const* hex) {
  unsigned r = 0, g = 0, b = 0;
  sscanf_s(hex, "#%02x%02x%02x", &r, &g, &b);
  return Gdiplus::Color(a, static_cast<BYTE>(r), static_cast<BYTE>(g),
                        static_cast<BYTE>(b));
}

// Premultiplies a 32bpp top-down DIB in place (UpdateLayeredWindow needs
// premultiplied alpha; GDI+ paints straight alpha).
inline void premultiply(BYTE* bits, int pixels) {
  for (int i = 0; i < pixels; ++i) {
    BYTE* px = bits + i * 4;
    BYTE const a = px[3];
    if (a == 255) continue;
    px[0] = static_cast<BYTE>(px[0] * a / 255);
    px[1] = static_cast<BYTE>(px[1] * a / 255);
    px[2] = static_cast<BYTE>(px[2] * a / 255);
  }
}

}  // namespace mubi_detail

// ---- the floating character ------------------------------------------------

struct MubiCompanion {
  enum class MubiState { Idle, Water, Stand, Eyes, Ack, Focus };

  double body_height = 78;   // logical px (S 60 / M 78 / L 104)
  std::string motion = "subtle";
  std::string dock = "bottom-right";
  bool quiet = false;
  // Free drag (issue #104, owner decision 2026-11-10): Mubi is always
  // draggable by its opaque pixels. The surface flips out of pointer-through
  // only while the cursor rests on the character, and the drag-placed home
  // persists through the normalized per-mille config.
  std::int64_t free_x = -1;
  std::int64_t free_y = -1;
  // True while the cursor rests on an opaque Mubi pixel and the surface is
  // hittable (pointer-through flag dropped); true for the whole span of a
  // system drag so animations cannot yank the window mid-move.
  bool pointer_hot = false;
  bool dragging = false;
  std::function<void(std::int64_t, std::int64_t)> on_placement_changed;

  // The invitation attached to the pet (2026-11-15 contract): composed
  // heading, 做到了/稍后, the 只做了一部分 per-kind checklist with 确认所选,
  // × hides this invitation, and a ••• menu button under the pet. The pet
  // surface itself NEVER records completion — on_pet is companionship only.
  bool attending = false;
  std::function<void()> on_pet;
  std::function<void()> on_later;
  std::function<void()> on_done_all;
  std::function<void()> on_hide_this;
  std::function<void(std::vector<std::string> const&)> on_partial_confirm;
  std::function<void()> on_menu_opened;
  // Host-supplied surface text (localized; kept current on every Show).
  std::wstring bubble_title = L"";
  std::wstring later_tag_text = L"Later";
  std::wstring done_tag_text = L"Done";
  std::wstring later_button_text = L"Later";
  std::wstring partial_text = L"Only did some of these";
  std::wstring partial_confirm_text = L"Confirm selected";
  std::wstring partial_note_text = L"Unchecked items will wait for you.";
  std::wstring menu_button_text = L"Mubi menu";
  std::vector<std::wstring> kind_labels;         // checklist rows
  std::vector<std::string> kind_symbols;         // wire strings, same order
  std::vector<bool> kind_checked;                // all true on rebuild
  bool partial_expanded = false;
  int act = 0;  // 0 none, 1 roll, 2 squish, 4 hop, 5 blink, 6 fin sway, 7 solo fin, 8 tilt
  double act_progress = 0.0;
  double act_total_ticks = 1.0;
  double act_side = 1.0;
  Microsoft::UI::Dispatching::DispatcherQueueTimer act_timer{nullptr};
  Microsoft::UI::Dispatching::DispatcherQueueTimer play_timer{nullptr};
  Microsoft::UI::Dispatching::DispatcherQueueTimer proximity_timer{nullptr};

  HWND hwnd = nullptr;
  Microsoft::UI::Dispatching::DispatcherQueueTimer anim_timer{nullptr};
  Microsoft::UI::Dispatching::DispatcherQueueTimer label_timer{nullptr};
  Microsoft::UI::Dispatching::DispatcherQueueTimer visit_timer{nullptr};
  // One finite health reminder visit; no background screen roaming.
  enum class VisitPhase { None, Approaching, Holding, Returning };
  VisitPhase visit_phase = VisitPhase::None;
  POINT visit_home{};
  POINT visit_target{};
  POINT visit_position{};
  int visit_step = 0;
  double anim_progress = 0.0;
  std::int64_t anim_total_ticks = 0;
  MubiState anim_state = MubiState::Idle;

  static double body_height_for(std::string const& size) {
    if (size == "S") return 60;
    if (size == "L") return 104;
    return 78;
  }

  void ApplyConfig(std::int64_t freeX, std::int64_t freeY) {
    // Identical backend snapshots must not allocate a new layered bitmap
    // or interrupt an active gesture. Explicit ResetHome still re-renders.
    if (free_x == freeX && free_y == freeY &&
        body_height == body_height_for("M") &&
        motion == "subtle" && dock == "bottom-right") return;
    StopVisit();
    // One shipped presentation (issue #140): M size, subtle motion, default
    // corner unless a drag-placed position is stored.
    body_height = body_height_for("M");
    motion = "subtle";
    dock = "bottom-right";
    free_x = freeX;
    free_y = freeY;
    if (hwnd != nullptr) {
      // Config updates must not dismiss a pending invitation or reaction.
      Render(anim_state, current_message);
    }
  }

  // One tray action for recovery: park Mubi back at its default corner and
  // clear the drag-placed home. Moving is otherwise a plain mouse drag —
  // this exists so a misplaced pet is never stuck. Relocation is not a
  // Hide, Later or Done action and must not erase any pending notice.
  void ResetHome() {
    // Cancel an in-flight cue visit; Render below re-homes at the corner.
    StopVisit();
    free_x = -1;
    free_y = -1;
    if (on_placement_changed) on_placement_changed(-1, -1);
    if (hwnd != nullptr) Render(anim_state, current_message);
  }

  void SetQuiet(bool enabled) {
    quiet = enabled;
    if (acceptance_mode()) return;
    Show(quiet ? MubiState::Focus : MubiState::Idle, L"");
  }

  void Show(MubiState state, std::wstring const& message) {
    if (acceptance_mode()) return;
    mubi_trace("show:enter");
    try {
      StopVisit();
      StopPlay();
      if (pat_timer) pat_timer.Stop();
      pat_expression = 0;
      EnsureWindow();
      mubi_trace("show:ensure-ok");
      attending = IsDueState(state);
      anim_state = state;
      current_message = message;
      StartGesture(state);
      Render(state, message);
      mubi_trace("show:render-ok");
      StartVisit(state);
      StartLabelTimer(message, state);
      // The pettable/draggable proximity flip runs whenever Mubi is on
      // screen, not only during an open cue: dragging home is always
      // available, petting only while a cue waits.
      StartProximity();
      if (attending) {
        SchedulePlay(true);
      } else if (state == MubiState::Idle) {
        SchedulePlay(false);
      } else {
        StopPlay();
      }
      mubi_trace("show:timers-ok");
    } catch (...) {
      mubi_trace("show:caught");
      // The reminder surface must never take the tray app down; the cue
      // itself stays safe in the backend ledger.
      Dismiss();
    }
  }

  // Launch-visible: the first idle call creates the floating character.
  void ShowIdle() {
    if (acceptance_mode()) return;
    Show(quiet ? MubiState::Focus : MubiState::Idle, L"");
  }

  void ShowAck() {
    if (quiet) return;
    Show(MubiState::Ack, L"");
    // The glint plays, then Mubi walks home (the invitation is settled).
    ScheduleLabelReturn(std::chrono::milliseconds(700));
  }

  void Dismiss() {
    pointer_hot = false;
    dragging = false;
    display_reflow_pending_ = false;
    mubi_trace("dismiss:enter");
    StopVisit();
    StopProximity();
    StopPlay();
    if (pat_timer) pat_timer.Stop();
    if (anim_timer) anim_timer.Stop();
    if (label_timer) label_timer.Stop();
    if (hwnd != nullptr) {
      ::DestroyWindow(hwnd);
      hwnd = nullptr;
    }
    pat_expression = 0;
    alpha_size = SIZE{0, 0};
    rendered_menu_rect = RECT{};
    menu_hover = false;
    std::vector<BYTE>().swap(alpha_cache);
    std::vector<BYTE>().swap(next_alpha);
  }

  // Public surface for the host menu (hwnd/Render stay private): the
  // anchor rect for popping the menu at the pet, and the 只做了一部分
  // checklist reveal from the tray's 逐项确认.
  HWND NativeWindow() const { return hwnd; }
  RECT WindowRect() const {
    RECT rect{};
    if (hwnd != nullptr) ::GetWindowRect(hwnd, &rect);
    return rect;
  }
  void ExpandPartialChecklist() {
    partial_expanded = true;
    kind_checked.assign(kind_labels.size(), true);
    Render(anim_state, current_message);
  }

 private:
  std::wstring current_message;
  std::wstring ReactionCaption() const {
    char const* key = pat_expression == 1 ? "pet.caption.happy" :
                      pat_expression == 2 ? "pet.caption.wink" :
                      pat_expression == 3 ? "pet.caption.peek" : nullptr;
    return key ? std::wstring(winrt::to_hstring(l10n::t(key))) : current_message;
  }
  int last_pat_expression_ = 0;
  ULONGLONG last_pat_at_ = 0;
  ULONGLONG ambient_since_ = 0;
  ULONGLONG last_stretch_at_ = 0;
  ULONGLONG last_yawn_at_ = 0;
  ULONGLONG last_motion_check_at_ = 0;
  std::mt19937 pat_random_{std::random_device{}()};
  int pat_expression = 0;
  Microsoft::UI::Dispatching::DispatcherQueueTimer pat_timer{nullptr};
  bool menu_hover = false;
  bool menu_tracking = false;
  RECT rendered_menu_rect{};

  // Explicit client input: controls must never be treated as title bars.
  bool press_active = false;
  bool press_pet = false;
  POINT press_screen{};
  POINT press_origin{};
  POINT press_local{};
  RECT rendered_pet_rect{};

  static constexpr UINT kDisplayReflow = WM_APP + 43;
  bool display_reflow_pending_ = false;

  static LRESULT CALLBACK PlacementWindowProc(HWND h, UINT msg, WPARAM w,
                                              LPARAM l) {
    auto* self = reinterpret_cast<MubiCompanion*>(
        ::GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!self) return ::DefWindowProcW(h, msg, w, l);
    POINT local{static_cast<LONG>(static_cast<short>(l & 0xFFFF)),
                static_cast<LONG>(static_cast<short>((l >> 16) & 0xFFFF))};
    if (msg == WM_NCHITTEST) {
      ::ScreenToClient(h, &local);
      return self->PixelOpaque(local.x, local.y) ? HTCLIENT : HTTRANSPARENT;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    // Coalesce topology/DPI broadcasts onto the next message turn. A
    // layered-window update may itself trigger a DPI change synchronously.
    if (msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED ||
        msg == WM_SETTINGCHANGE) {
      if (!self->display_reflow_pending_) {
        self->display_reflow_pending_ = ::PostMessageW(h, kDisplayReflow, 0, 0) != FALSE;
      }
      return 0;
    }
    if (msg == kDisplayReflow) {
      self->display_reflow_pending_ = false;
      if (!self->press_active && !self->menu_tracking) {
        self->StopVisit();
        self->Render(self->anim_state, self->current_message);
      }
      return 0;
    }
    // The layered companion is never a movable/resizable native frame.
    // Only the explicit client capture below may move it.
    if (msg == WM_SYSCOMMAND && ((w & 0xFFF0) == SC_MOVE ||
                                 (w & 0xFFF0) == SC_SIZE)) return 0;
    if (msg == WM_LBUTTONDOWN && self->PixelOpaque(local.x, local.y)) {
      self->StopPlay();
      self->press_active = true;
      self->press_local = local;
      self->press_pet = ::PtInRect(&self->rendered_pet_rect, local) != FALSE;
      ::GetCursorPos(&self->press_screen);
      RECT frame{};
      ::GetWindowRect(h, &frame);
      self->press_origin = POINT{frame.left, frame.top};
      ::SetCapture(h);
      return 0;
    }
    if (msg == WM_MOUSEMOVE && self->press_active && self->press_pet) {
      POINT cursor{};
      ::GetCursorPos(&cursor);
      LONG dx = cursor.x - self->press_screen.x;
      LONG dy = cursor.y - self->press_screen.y;
      LONG threshold = std::max<LONG>(4, ::MulDiv(8, ::GetDpiForWindow(h), 96));
      if (!self->dragging && (std::abs(dx) >= threshold || std::abs(dy) >= threshold)) {
        self->dragging = true;
        self->StopVisit();
      }
      if (self->dragging) {
        ::SetWindowPos(h, nullptr, self->press_origin.x + dx,
                       self->press_origin.y + dy, 0, 0,
                       SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    }
    if (msg == WM_LBUTTONUP && self->press_active) {
      bool was_dragging = self->dragging;
      self->press_active = false;
      self->dragging = false;
      if (::GetCapture() == h) ::ReleaseCapture();
      if (was_dragging) {
        self->SavePlacement();
        self->Render(self->anim_state, self->current_message);
      } else {
        LONG const tolerance = std::max<LONG>(4, ::MulDiv(8, ::GetDpiForWindow(h), 96));
        if (std::abs(local.x - self->press_local.x) < tolerance &&
            std::abs(local.y - self->press_local.y) < tolerance &&
            self->PixelOpaque(local.x, local.y)) {
          self->HandleCueClick(self->press_local.x, self->press_local.y);
        }
        self->Render(self->anim_state, self->current_message);
      }
      self->SchedulePlay(self->attending);
      return 0;
    }
    if (msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE) {
      // ReleaseCapture also sends WM_CAPTURECHANGED synchronously. Avoid
      // repainting twice or ending a gesture which has already completed.
      if (!self->press_active && !self->dragging) return 0;
      bool was_dragging = self->dragging;
      self->press_active = false;
      self->dragging = false;
      if (msg == WM_CANCELMODE && ::GetCapture() == h) ::ReleaseCapture();
      if (was_dragging) self->SavePlacement();
      self->Render(self->anim_state, self->current_message);
      self->SchedulePlay(self->attending);
      return 0;
    }
    return ::DefWindowProcW(h, msg, w, l);
  }

  // Toggles pointer-through. True only while the cursor rests on an opaque
  // pixel (the proximity poll below), so the surface never becomes a broad
  // invisible hit-catcher (issue #54).
  void ApplyPlacementStyle(bool hittable) {
    if (hwnd == nullptr) return;
    LONG_PTR ex = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (hittable) {
      ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
    } else {
      ex |= static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
    }
    pointer_hot = hittable;
    ::SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
    ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
  }

  // Alpha plane of the last rendered frame (straight alpha, surface-sized);
  // the per-pixel hit test reads it without touching GDI+.
  std::vector<BYTE> alpha_cache;
  // Reusable staging plane; swap only after a successful compositor update.
  std::vector<BYTE> next_alpha;
  SIZE alpha_size{0, 0};

  bool PixelOpaque(LONG x, LONG y) const {
    if (x < 0 || y < 0 || x >= alpha_size.cx || y >= alpha_size.cy) return false;
    size_t const index = static_cast<size_t>(y) * alpha_size.cx + x;
    return index < alpha_cache.size() && alpha_cache[index] > 16;
  }

  void SavePlacement() {
    if (hwnd == nullptr) return;
    RECT rect{};
    if (!::GetWindowRect(hwnd, &rect)) return;
    HMONITOR monitor =
        ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(MONITORINFO)};
    if (!::GetMonitorInfoW(monitor, &info)) return;
    RECT const wa = info.rcWork;
    auto const x = mubi_detail::PlacementAxis::Make(
        wa.left, wa.right - wa.left, rect.right - rect.left);
    auto const y = mubi_detail::PlacementAxis::Make(
        wa.top, wa.bottom - wa.top, rect.bottom - rect.top);
    std::int64_t const nx = x.Save(rect.left, free_x);
    std::int64_t const ny = y.Save(rect.top, free_y);
    if (nx == free_x && ny == free_y) return;
    free_x = nx;
    free_y = ny;
    if (on_placement_changed) on_placement_changed(nx, ny);
  }


  // Only genuine health cues get the wider readable card.
  bool IsReadableHealthCue() const {
    return !current_message.empty() &&
           (anim_state == MubiState::Water || anim_state == MubiState::Stand ||
            anim_state == MubiState::Eyes);
  }

  // ---- cue card layout (one source for painting + hit testing) ------------

  // Mirrors the macOS MubiView stack: character on top, the message capsule
  // below it (up to 3 wrapped lines, 208 dp of text inside a 240 dp capsule,
  // min width 200 dp), the Later pill under the capsule while an invitation
  // waits. The old single 252x54 pill drew the message across the full width
  // — straight under the Later tag — and clipped any second line: that was
  // the "text squeezed together" defect. All rects here are physical px in
  // surface coordinates.
  struct CueCardLayout {
    SIZE surface{0, 0};
    RECT pet{0, 0, 0, 0};      // the character grid (companionship + drag)
    RECT capsule{0, 0, 0, 0};  // mood caption (display only)
    RECT later{0, 0, 0, 0};    // empty when no Later pill is shown
    RECT menu{0, 0, 0, 0};     // ••• button under the pet
    RECT bubble{0, 0, 0, 0};   // invitation card (attending only)
    RECT bubble_close{0, 0, 0, 0};
    RECT bubble_done{0, 0, 0, 0};
    RECT bubble_later{0, 0, 0, 0};
    RECT bubble_partial{0, 0, 0, 0};   // 只做了一部分 disclosure row
    RECT bubble_confirm{0, 0, 0, 0};   // 确认所选 (expanded only)
    std::vector<RECT> bubble_checks;   // per-kind checkboxes (expanded only)
  };

  CueCardLayout rendered_layout{};

  CueCardLayout ComputeLayout() const {
    UINT dpi = 96;
    if (hwnd != nullptr) dpi = ::GetDpiForWindow(hwnd);
    double const dp = static_cast<double>(dpi) / 96.0;
    double const s = body_height / 108.0;
    CueCardLayout lay;
    float const margin = 4.0f * static_cast<float>(dp);
    float const grid_w = static_cast<float>(120.0 * s * dp);
    float const grid_h = static_cast<float>(140.0 * s * dp);
    float const menu_w = 36.0f * static_cast<float>(dp);
    float const menu_h = 28.0f * static_cast<float>(dp);
    auto const caption = ReactionCaption();
    if (attending && !bubble_title.empty()) {
      // The invitation attached to the pet (2026-11-15 contract): a 248 dp
      // card above the character — heading + ×, 做到了/稍后, the 只做了一
      // 部分 checklist (expanded on demand) — and the ••• button below.
      HDC screen = ::GetDC(nullptr);
      {
        Gdiplus::Graphics graphics(screen);
        Gdiplus::FontFamily family(IsCjkText(bubble_title)
                                       ? L"Microsoft YaHei UI" : L"Segoe UI");
        Gdiplus::Font heading_font(
            &family, static_cast<float>(14 * dp), Gdiplus::FontStyleBold,
            Gdiplus::UnitPixel);
        Gdiplus::Font small_font(
            &family, static_cast<float>(11.5 * dp), Gdiplus::FontStyleRegular,
            Gdiplus::UnitPixel);
        Gdiplus::StringFormat fmt;
        fmt.SetAlignment(Gdiplus::StringAlignmentNear);
        fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
        float const card_w = 248.0f * static_cast<float>(dp);
        float const pad = 16.0f * static_cast<float>(dp);
        float const close_sz = 22.0f * static_cast<float>(dp);
        float const text_w = card_w - 2 * pad - close_sz;
        Gdiplus::RectF head_bounds(0, 0, 0, 0);
        graphics.MeasureString(bubble_title.c_str(), -1, &heading_font,
                               Gdiplus::RectF(0, 0, text_w,
                                              2.0f * heading_font.GetHeight(&graphics)),
                               &fmt, &head_bounds);
        float const btn_h = 32.0f * static_cast<float>(dp);
        float const row_gap = 10.0f * static_cast<float>(dp);

        float y = pad;
        float const head_h = head_bounds.Height + 2.0f * static_cast<float>(dp);
        y += head_h + row_gap;
        y += btn_h + row_gap;                       // 做到了 / 稍后 row
        float const partial_row_h =
            13.0f * static_cast<float>(dp) * 1.4f;
        y += partial_row_h + row_gap;               // disclosure row
        float body_h = y + pad;
        if (partial_expanded) {
          float const check_h = 13.0f * static_cast<float>(dp) * 1.7f;
          y += kind_labels.size() * check_h + row_gap;
          y += btn_h * 0.9f + row_gap;              // 确认所选 row
          Gdiplus::RectF note_bounds(0, 0, 0, 0);
          graphics.MeasureString(partial_note_text.c_str(), -1, &small_font,
                                 Gdiplus::RectF(0, 0, text_w,
                                                2.0f * small_font.GetHeight(&graphics)),
                                 &fmt, &note_bounds);
          y += note_bounds.Height + row_gap;        // note line
          body_h = y + pad;
        }
        float caption_h = 0;
        if (!caption.empty()) {
          Gdiplus::FontFamily caption_family(IsCjkText(caption) ? L"Microsoft YaHei UI" : L"Segoe UI");
          Gdiplus::Font caption_font(&caption_family, 14.0f * static_cast<float>(dp), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
          Gdiplus::RectF bounds(0, 0, 0, 0);
          graphics.MeasureString(caption.c_str(), -1, &caption_font,
              Gdiplus::RectF(0, 0, 208.0f * static_cast<float>(dp), 4096.0f * static_cast<float>(dp)), &fmt, &bounds);
          caption_h = std::max(std::ceil(bounds.Height), caption_font.GetHeight(&graphics)) + 24.0f * static_cast<float>(dp);
        }
        float const caption_space = caption_h > 0 ? caption_h + 6.0f * static_cast<float>(dp) : 0;
        float const grid_total_h = grid_h + menu_h + caption_space + 8.0f * static_cast<float>(dp);
        float const surface_w = std::max(grid_w, card_w) + 2 * margin;
        float const surface_h = body_h + 8.0f * static_cast<float>(dp)
                                + grid_total_h + 2 * margin;
        lay.surface = SIZE{static_cast<int>(surface_w),
                           static_cast<int>(surface_h)};
        // The bubble sits ABOVE the character; the pet stays anchored at the
        // bottom of the surface (AppKit parity: the card grows upward).
        float const cx = surface_w / 2.0f;
        lay.bubble = RECT{static_cast<LONG>(cx - card_w / 2),
                          static_cast<LONG>(margin),
                          static_cast<LONG>(cx + card_w / 2),
                          static_cast<LONG>(margin + body_h)};
        float const by = margin;
        lay.bubble_close = RECT{
            static_cast<LONG>(lay.bubble.right - pad - close_sz),
            static_cast<LONG>(by + pad - 2),
            static_cast<LONG>(lay.bubble.right - pad + 2),
            static_cast<LONG>(by + pad - 2 + close_sz)};
        float const btn_row_y = by + pad + head_h + row_gap;
        float const done_w = 78.0f * static_cast<float>(dp);
        float const later_w = 62.0f * static_cast<float>(dp);
        lay.bubble_done = RECT{
            static_cast<LONG>(lay.bubble.left + pad), static_cast<LONG>(btn_row_y),
            static_cast<LONG>(lay.bubble.left + pad + done_w),
            static_cast<LONG>(btn_row_y + btn_h)};
        lay.bubble_later = RECT{
            static_cast<LONG>(lay.bubble_done.right + 10.0f * dp),
            static_cast<LONG>(btn_row_y),
            static_cast<LONG>(lay.bubble_done.right + 10.0f * dp + later_w),
            static_cast<LONG>(btn_row_y + btn_h)};
        float const partial_y = btn_row_y + btn_h + row_gap;
        lay.bubble_partial = RECT{
            static_cast<LONG>(lay.bubble.left + pad), static_cast<LONG>(partial_y),
            static_cast<LONG>(lay.bubble.right - pad),
            static_cast<LONG>(partial_y + partial_row_h)};
        if (partial_expanded) {
          float const check_y = partial_y + partial_row_h + row_gap;
          float const check_h = 13.0f * static_cast<float>(dp) * 1.7f;
          for (std::size_t i = 0; i < kind_labels.size(); ++i) {
            lay.bubble_checks.push_back(RECT{
                static_cast<LONG>(lay.bubble.left + pad),
                static_cast<LONG>(check_y + i * check_h),
                static_cast<LONG>(lay.bubble.right - pad),
                static_cast<LONG>(check_y + (i + 1) * check_h)});
          }
          float const confirm_y = check_y +
              kind_labels.size() * check_h + row_gap;
          lay.bubble_confirm = RECT{
              static_cast<LONG>(lay.bubble.left + pad), static_cast<LONG>(confirm_y),
              static_cast<LONG>(lay.bubble.left + pad + 118.0f * dp),
              static_cast<LONG>(confirm_y + btn_h * 0.9f)};
        }
        // Pet + menu button below the card.
        float const card_bottom = margin + body_h + caption_space;
        if (caption_h > 0) {
          float const cap_top = margin + body_h + 8.0f * static_cast<float>(dp);
          lay.capsule = RECT{static_cast<LONG>(cx - 120.0f * dp), static_cast<LONG>(cap_top),
                             static_cast<LONG>(cx + 120.0f * dp), static_cast<LONG>(cap_top + caption_h)};
        }
        lay.pet = RECT{static_cast<LONG>(cx - grid_w / 2),
                       static_cast<LONG>(card_bottom + 8.0f * dp),
                       static_cast<LONG>(cx + grid_w / 2),
                       static_cast<LONG>(card_bottom + 8.0f * dp + grid_h)};
        lay.menu = RECT{static_cast<LONG>(cx - menu_w / 2),
                        static_cast<LONG>(lay.pet.bottom + 4.0f * dp),
                        static_cast<LONG>(cx + menu_w / 2),
                        static_cast<LONG>(lay.pet.bottom + 4.0f * dp + menu_h)};
      }
      ::ReleaseDC(nullptr, screen);
      return lay;
    }
    if (caption.empty()) {
      // Bare character + the ••• button: the plain 120x140 design grid.
      lay.surface = SIZE{static_cast<int>(grid_w + 2 * margin),
                         static_cast<int>(grid_h + 2 * margin + menu_h
                                          + 8.0f * static_cast<float>(dp))};
      lay.pet = RECT{static_cast<LONG>(margin), static_cast<LONG>(margin),
                     static_cast<LONG>(margin + grid_w),
                     static_cast<LONG>(margin + grid_h)};
      float const cx = (grid_w + 2 * margin) / 2.0f;
      lay.menu = RECT{static_cast<LONG>(cx - menu_w / 2),
                      static_cast<LONG>(margin + grid_h + 4.0f * dp),
                      static_cast<LONG>(cx + menu_w / 2),
                      static_cast<LONG>(margin + grid_h + 4.0f * dp + menu_h)};
      return lay;
    }

    // Measure the wrapped message with the exact font the painter uses.
    HDC screen = ::GetDC(nullptr);
    {
      Gdiplus::Graphics graphics(screen);
      Gdiplus::FontFamily family(IsCjkText(caption)
                                     ? L"Microsoft YaHei UI"
                                     : L"Segoe UI");
      Gdiplus::Font font(&family, static_cast<float>(14 * dp),
                         Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
      Gdiplus::StringFormat fmt;
      fmt.SetAlignment(Gdiplus::StringAlignmentNear);
      fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
      fmt.SetTrimming(Gdiplus::StringTrimmingNone);
      float const text_max_w = 208.0f * static_cast<float>(dp);
      // Measure the full localized caption, not a fixed three-line fragment.
      float const text_cap_h = 4096.0f * static_cast<float>(dp);
      Gdiplus::RectF bounds(0, 0, 0, 0);
      graphics.MeasureString(caption.c_str(), -1, &font,
                             Gdiplus::RectF(0, 0, text_max_w, text_cap_h),
                             &fmt, &bounds);
      float const gap = 6.0f * static_cast<float>(dp);
      float const cap_w = text_max_w + 32.0f * static_cast<float>(dp);
      float const cap_h = std::max(std::ceil(bounds.Height), font.GetHeight(&graphics)) + 24.0f * static_cast<float>(dp);

      // Later pill: 11.5 dp semibold label with 12 dp side / 4 dp vertical
      // padding (the macOS laterPill paddings), shown while a cue waits.
      float const later_h =
          attending ? (11.5f * static_cast<float>(dp) * 1.3f +
                       8.0f * static_cast<float>(dp))
                    : 0.0f;
      float later_w = 0.0f;
      if (attending) {
        Gdiplus::FontFamily tag_family(IsCjkText(later_tag_text)
                                           ? L"Microsoft YaHei UI"
                                           : L"Segoe UI");
        Gdiplus::Font tag_font(&tag_family,
                               static_cast<float>(11.5 * dp),
                               Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::RectF tag_bounds(0, 0, 0, 0);
        graphics.MeasureString(later_tag_text.c_str(), -1, &tag_font,
                               Gdiplus::RectF(0, 0, 200.0f, 100.0f),
                               &fmt, &tag_bounds);
        later_w = tag_bounds.Width + 24.0f * static_cast<float>(dp);
      }

      float const surface_w = std::max({grid_w, cap_w, later_w}) + 2 * margin;
      // Keep the pet and menu together at the bottom, as on macOS.
      // Captions grow upward rather than pushing the pet away from its home.
      float const y0 = margin + cap_h + gap;
      float const y1 = y0 + grid_h;
      float const y2 = margin;
      float const y3 = y2 + cap_h;
      float const y4 = y1 + gap;
      float const cx = surface_w / 2.0f;
      lay.surface = SIZE{static_cast<int>(surface_w),
                         static_cast<int>(y4 + later_h + margin)};
      lay.pet = RECT{static_cast<LONG>(cx - grid_w / 2),
                     static_cast<LONG>(y0), static_cast<LONG>(cx + grid_w / 2),
                     static_cast<LONG>(y1)};
      lay.capsule = RECT{static_cast<LONG>(cx - cap_w / 2),
                         static_cast<LONG>(y2),
                         static_cast<LONG>(cx + cap_w / 2),
                         static_cast<LONG>(y3)};
      if (attending) {
        lay.later = RECT{static_cast<LONG>(cx - later_w / 2),
                         static_cast<LONG>(y4),
                         static_cast<LONG>(cx + later_w / 2),
                         static_cast<LONG>(y4 + later_h)};
      }
      float const menu_y = y4 + later_h + 4.0f * static_cast<float>(dp);
      lay.menu = RECT{static_cast<LONG>(cx - menu_w / 2),
                      static_cast<LONG>(menu_y),
                      static_cast<LONG>(cx + menu_w / 2),
                      static_cast<LONG>(menu_y + menu_h)};
      lay.surface = SIZE{static_cast<int>(surface_w),
                         static_cast<int>(y4 + later_h + menu_h
                                          + 4.0f * static_cast<float>(dp)
                                          + margin)};
    }
    ::ReleaseDC(nullptr, screen);
    return lay;
  }

  void EnsureWindow() {
    mubi_detail::gdiplus_token();
    if (hwnd != nullptr) return;
    WNDCLASSW wc{};
    wc.lpfnWndProc = &MubiCompanion::PlacementWindowProc;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.lpszClassName = L"MoveBitMubi";
    ::RegisterClassW(&wc);
    hwnd = ::CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
            WS_EX_TOOLWINDOW,
        L"MoveBitMubi", L"Mubi", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
        wc.hInstance, nullptr);
    if (hwnd == nullptr) {
      throw std::runtime_error("mubi window creation failed");
    }
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                        reinterpret_cast<LONG_PTR>(this));
    // Float above normal windows without stealing focus; never in the
    // taskbar (the TOOLWINDOW ex-style already keeps it out).
    // UpdateLayeredWindow does not set the visible bit on its own —
    // a layered window stays hidden until explicitly shown.
    ::ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    ::SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  }

  // Screen coordinates for the docked window, physical pixels.
  POINT dock_position(SIZE size) const {
    HMONITOR monitor = ::MonitorFromWindow(
        hwnd != nullptr ? hwnd : ::GetDesktopWindow(),
        MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(MONITORINFO)};
    if (!::GetMonitorInfoW(monitor, &info)) return POINT{0, 0};
    auto const wa = info.rcWork;
    auto const x = mubi_detail::PlacementAxis::Make(
        wa.left, wa.right - wa.left, size.cx);
    auto const y = mubi_detail::PlacementAxis::Make(
        wa.top, wa.bottom - wa.top, size.cy);
    if (free_x >= 0 && free_y >= 0) {
      return POINT{x.Position(free_x), y.Position(free_y)};
    }
    bool const left = dock == "bottom-left" || dock == "top-left";
    bool const top = dock == "top-left" || dock == "top-right";
    return POINT{x.Dock(left), y.Dock(top)};
  }

  // Paints the current pose into a 32bpp ARGB DIB and presents it through
  // UpdateLayeredWindow (which also moves the window into place).
  void Render(MubiState state, std::wstring const& message) {
    if (hwnd == nullptr || press_active) return;
    using namespace mubi_detail;

    double const s = body_height / 108.0;
    UINT dpi = ::GetDpiForWindow(hwnd);
    double const dp = static_cast<double>(dpi) / 96.0;
    float const dpf = static_cast<float>(dp);
    CueCardLayout const lay = ComputeLayout();
    // UpdateLayeredWindow takes a non-const SIZE* (it writes the applied
    // size back), so the layout surface is copied.
    SIZE size = lay.surface;

    if (size.cx <= 0 || size.cy <= 0) return;
    HDC screen = ::GetDC(nullptr);
    if (!screen) return;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size.cx;
    bi.bmiHeader.biHeight = -size.cy;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = ::CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits,
                                     nullptr, 0);
    if (!dib || !bits) {
      if (dib) ::DeleteObject(dib);
      ::ReleaseDC(nullptr, screen);
      mubi_trace("render:dib-failed");
      return;
    }
    HDC mem = ::CreateCompatibleDC(screen);
    if (!mem) {
      ::DeleteObject(dib);
      ::ReleaseDC(nullptr, screen);
      mubi_trace("render:dc-failed");
      return;
    }
    HGDIOBJ old = ::SelectObject(mem, dib);
    if (!old || old == HGDI_ERROR) {
      ::DeleteDC(mem);
      ::DeleteObject(dib);
      ::ReleaseDC(nullptr, screen);
      mubi_trace("render:select-failed");
      return;
    }

    {
      Gdiplus::Graphics graphics(mem);
      graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
      graphics.SetTextRenderingHint(
          Gdiplus::TextRenderingHintAntiAliasGridFit);
      graphics.Clear(Gdiplus::Color(0, 0, 0, 0));

      // Design grid 120x140 at its layout slot (top of the card stack).
      float const ox = static_cast<float>(lay.pet.left);
      float const oy = static_cast<float>(lay.pet.top);
      graphics.TranslateTransform(ox, oy);
      graphics.ScaleTransform(static_cast<float>(s * dp),
                              static_cast<float>(s * dp));
      // Repertoire acts (issue #140): a roll tilts from the docked bottom,
      // a glass-press squishes, a hop lifts — single-bump transforms.
      double const act_q =
          std::sin(std::min(1.0, act_progress) * 3.14159265358979);
      if (act == 1 || act == 8) {
        graphics.TranslateTransform(60.0f, 128.0f);
        graphics.RotateTransform(
            static_cast<float>((act == 8 ? 4.0 : 14.0) * act_q * act_side));
        graphics.TranslateTransform(-60.0f, -128.0f);
      } else if (act == 2) {
        graphics.TranslateTransform(60.0f, 128.0f);
        graphics.ScaleTransform(static_cast<float>(1.0 + 0.08 * act_q),
                                static_cast<float>(1.0 - 0.10 * act_q));
        graphics.TranslateTransform(-60.0f, -128.0f);
      } else if (act == 9) {
        graphics.TranslateTransform(60.0f, 124.0f);
        graphics.ScaleTransform(1.0f, static_cast<float>(1.0 + 0.06 * act_q));
        graphics.TranslateTransform(-60.0f, -124.0f);
      } else if (act == 4) {
        graphics.TranslateTransform(0.0f, static_cast<float>(-4.0 * act_q));
      }
      // Everything below paints in the 120x140 canonical grid.

      // Stand stretches the body upward from the docked bottom edge.
      if (state == MubiState::Stand) {
        graphics.TranslateTransform(0, 124);
        // A single smooth stretch returns to the canonical silhouette.
        // The settled/reduced-motion frame (progress=1) is unscaled.
        double const stretch = std::sin(anim_progress * 3.14159265358979);
        graphics.ScaleTransform(1.0f, static_cast<float>(1.0 + 0.06 * stretch));
        graphics.TranslateTransform(0, -124);
      }

      bool const dark = IsDark();
      char const* fin_hex = "#F1E4CC";
      char const* body_light = "#FBF5E9";
      char const* body_mid = "#F6EEDF";
      char const* body_deep = "#E8D7BE";
      char const* shadow_hex = "#D8C8B5";
      char const* ink_hex = "#2D2A28";
      // 暗色不反相 (2026-11-15 contract): the character keeps its ivory
      // body in dark mode; only the shadow under it deepens for grounding.
      if (dark) {
        shadow_hex = "#3A3126";
      }

      // Fins.
      {
        Gdiplus::GraphicsPath fin;
        parse_path(
            "M 52 24 C 47 13, 40 7, 32 6 C 30 14, 36 23, 45 27 "
            "C 48 28.2, 51 26.5, 52 24 Z", true, fin);
        Gdiplus::SolidBrush brush(argb(255, fin_hex));
        Gdiplus::Matrix fin_transform;
        if (act == 6 || act == 7) {
          fin_transform.RotateAt(static_cast<float>((pat_expression == 2 ? 5.0 : pat_expression == 1 ? 8.0 : 9.0) * act_q), Gdiplus::PointF(48, 24));
          fin.Transform(&fin_transform);
        }
        graphics.FillPath(&brush, &fin);
        Gdiplus::GraphicsPath fin2;
        parse_path(
            "M 74 23 C 71 14, 66.5 8, 60.5 6 C 58.5 13, 62.5 21.5, 70 25 "
            "C 72.3 25.9, 73.8 25, 74 23 Z", true, fin2);
        if (act == 6) {
          Gdiplus::Matrix right_transform;
          right_transform.RotateAt(static_cast<float>((pat_expression == 1 ? -4.4 : -5.0) * act_q), Gdiplus::PointF(71, 24));
          fin2.Transform(&right_transform);
        }
        graphics.FillPath(&brush, &fin2);
        Gdiplus::GraphicsPath shade;
        parse_path(
            "M 48 22 C 44.5 15.5, 39.5 10.5, 34.5 8.5 "
            "C 33.5 13.5, 38 20.5, 45 24.5 Z", true, shade);
        Gdiplus::SolidBrush shade_brush(argb(90, shadow_hex));
        if (act == 6 || act == 7) shade.Transform(&fin_transform);
        graphics.FillPath(&shade_brush, &shade);
      }

      // Body with the volume gradient (tokens: body.light -> body -> deep).
      {
        Gdiplus::GraphicsPath body;
        parse_path(
            "M 58 16 C 82 18, 106 46, 109 82 C 111 104, 92 124, 60 124 "
            "C 33 124, 12.5 106, 11 84 C 9.5 52, 34 14, 58 16 Z", true,
            body);
        Gdiplus::LinearGradientBrush brush(
            Gdiplus::PointF(20, 14), Gdiplus::PointF(95, 124),
            argb(255, body_light), argb(255, body_deep));
        Gdiplus::Color stops[] = {
            argb(255, body_light), argb(255, body_mid),
            argb(255, body_deep)};
        float const positions[] = {0.0f, 0.45f, 1.0f};
        brush.SetInterpolationColors(stops, positions, 3);
        graphics.FillPath(&brush, &body);
      }

      // Lower form shade.
      {
        Gdiplus::GraphicsPath lower;
        parse_path(
            "M 16 96 C 24 118, 42 126, 60 126 C 80 126, 98 116, 105 94 "
            "C 100 116, 84 128, 60 128 C 38 128, 20 114, 16 96 Z", true,
            lower);
        Gdiplus::LinearGradientBrush brush(
            Gdiplus::PointF(0, 94), Gdiplus::PointF(0, 128),
            argb(0, shadow_hex), argb(140, shadow_hex));
        graphics.FillPath(&brush, &lower);
      }

      // Face at the frozen placement; state decides open/closed/props.
      auto eye = [&](double cx, double cy) {
        Gdiplus::SolidBrush eye_brush(argb(255, ink_hex));
        graphics.FillEllipse(
            &eye_brush, static_cast<float>(cx - 3),
            static_cast<float>(cy - 3.6), 6.0f, 7.2f);
      };
      auto closed_arc = [&](char const* d) {
        Gdiplus::GraphicsPath arc;
        parse_path(d, false, arc);
        Gdiplus::Pen pen(argb(255, ink_hex), 2.2f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        graphics.DrawPath(&pen, &arc);
      };
      bool const resting = state == MubiState::Eyes || state == MubiState::Focus;
      bool const smiling = state == MubiState::Ack || state == MubiState::Water ||
                           state == MubiState::Stand;
      if (pat_expression == 1) {
        closed_arc("M 42 66 C 45 60, 49 60, 52 66");
        closed_arc("M 69 66 C 72 60, 76 60, 79 66");
        closed_arc("M 55 76 C 58 82, 62 82, 65 76");
      } else if (pat_expression == 2) {
        closed_arc("M 43 65 C 45 68, 48 68, 50 65");
        eye(73.5, 65);
        closed_arc("M 55 76 C 58 82, 62 82, 65 76");
      } else if (pat_expression == 3) {
        eye(49.5, 64);
        eye(76.5, 64);
        closed_arc("M 59 77 C 61 78.4, 63 78.4, 65 77");
      } else if (act == 10 && act_progress < 1.0) {
        closed_arc("M 43 65 C 45 68, 48 68, 50 65");
        closed_arc("M 70 65 C 72 68, 75 68, 77 65");
        Gdiplus::SolidBrush mouth(argb(255, ink_hex));
        graphics.FillEllipse(&mouth, 57.0f, 74.0f, 6.0f, 8.0f);
      } else if (resting || (act == 5 && act_progress < 1.0)) {
        closed_arc("M 43 65 C 45 68, 48 68, 50 65");
        closed_arc("M 70 65 C 72 68, 75 68, 77 65");
        // A tiny relaxed mouth keeps the resting face expressive.
        closed_arc("M 57 77 C 59 79, 61 79, 63 77");
      } else if (smiling) {
        closed_arc("M 42 66 C 45 60, 49 60, 52 66");
        closed_arc("M 69 66 C 72 60, 76 60, 79 66");
        if (state == MubiState::Water) {
          closed_arc("M 57 77 C 59 80, 61 80, 63 77");
        } else {
          closed_arc("M 55 76 C 58 82, 62 82, 65 76");
        }
      } else {
        eye(46.5, 65);
        eye(73.5, 65);
        closed_arc("M 57.5 77 C 59 78.4, 61 78.4, 62.5 77");
      }
      // Gentle cheek color; no pleading tears for ordinary companionship.
      Gdiplus::SolidBrush blush(argb((smiling || pat_expression == 1 || pat_expression == 2) ? 100 : 48, "#E8A99D"));
      graphics.FillEllipse(&blush, 29.0f, 73.5f, 14.0f, 7.0f);
      graphics.FillEllipse(&blush, 78.0f, 73.5f, 14.0f, 7.0f);

      // Per-state props (one expressive gesture per cue, #56 §4).
      if (state == MubiState::Water) {
        graphics.TranslateTransform(97, static_cast<float>(51 -
                                                         12 * anim_progress));
        graphics.RotateTransform(-10);
        graphics.ScaleTransform(0.9f, 0.9f);
        Gdiplus::GraphicsPath cup;
        parse_path(
            "M -7 -9 L 7 -9 L 5.4 9 C 5.2 10.6, 4 11.5, 2.4 11.5 "
            "L -2.4 11.5 C -4 11.5, -5.2 10.6, -5.4 9 Z", true, cup);
        Gdiplus::SolidBrush cup_brush(argb(255, "#62B6FF"));
        graphics.FillPath(&cup_brush, &cup);
        Gdiplus::GraphicsPath water;
        parse_path(
            "M -4.6 -6.5 L 4.4 -6.5 L 3.6 1.5 L -4 1.5 Z", true, water);
        Gdiplus::SolidBrush water_brush(argb(217, "#8FCBFF"));
        graphics.FillPath(&water_brush, &water);
      } else if (state == MubiState::Stand) {
        BYTE const a = static_cast<BYTE>((0.3 + 0.7 * anim_progress) * 255);
        Gdiplus::Pen pen(argb(a, "#FF8C6B"), 3.0f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        Gdiplus::GraphicsPath left;
        parse_path("M 42 11 C 47 4, 53 2, 58 4", false, left);
        graphics.DrawPath(&pen, &left);
        Gdiplus::Pen pen2(argb(static_cast<BYTE>(a * 0.65), "#FF8C6B"),
                          3.0f);
        pen2.SetStartCap(Gdiplus::LineCapRound);
        pen2.SetEndCap(Gdiplus::LineCapRound);
        Gdiplus::GraphicsPath right;
        parse_path("M 78 11 C 73 4, 67 2, 62 4", false, right);
        graphics.DrawPath(&pen2, &right);
      } else if (state == MubiState::Eyes) {
        Gdiplus::Pen pen(argb(255, "#65C8B8"), 3.0f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        Gdiplus::GraphicsPath arc;
        parse_path("M 92 38 C 96.5 40.5, 99 45, 98 50", false, arc);
        graphics.DrawPath(&pen, &arc);
      } else if (state == MubiState::Ack) {
        Gdiplus::GraphicsPath glint;
        parse_path(
            "M 84 56 L 86 60.5 L 90.5 62 L 86 63.5 L 84 68 L 82 63.5 "
            "L 77.5 62 L 82 60.5 Z", true, glint);
        BYTE a = static_cast<BYTE>((0.4 + 0.6 * anim_progress) * 255);
        Gdiplus::SolidBrush glint_brush(argb(a, "#F2C96B"));
        graphics.FillPath(&glint_brush, &glint);
      } else if (state == MubiState::Focus) {
        // Crescent silhouette rather than an ambiguous solid blue dot.
        Gdiplus::GraphicsPath moon;
        parse_path("M 99 30 C 91 29, 86 35, 88 42 "
                   "C 90 49, 100 49, 104 42 "
                   "C 95 45, 91 35, 99 30 Z", true, moon);
        Gdiplus::SolidBrush moon_brush(argb(210, "#8DA1B5"));
        graphics.FillPath(&moon_brush, &moon);
      }

      graphics.ResetTransform();

      // Message capsule above the character, matching macOS. The optional
      // Later pill is below the pet. Painted into the same alpha surface —
      // no second window anywhere.
      auto const caption = ReactionCaption();
      if (!caption.empty() && lay.capsule.right > lay.capsule.left) {
        // GDI+ has no rounded-rect path primitive: four quarter arcs.
        // (GraphicsPath cannot be returned by value — its copy ctor is
        // protected — so the lambda fills a caller-owned path.)
        auto add_rounded_rect = [](Gdiplus::GraphicsPath& p, float x, float y,
                                   float w, float h, float r) {
          float const d = std::min(2.0f * r, 2.0f * std::min(w, h));
          p.AddArc(x, y, d, d, 180, 90);
          p.AddArc(x + w - d, y, d, d, 270, 90);
          p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
          p.AddArc(x, y + h - d, d, d, 90, 90);
          p.CloseFigure();
        };
        Gdiplus::RectF cap_box(
            static_cast<float>(lay.capsule.left),
            static_cast<float>(lay.capsule.top),
            static_cast<float>(lay.capsule.right - lay.capsule.left),
            static_cast<float>(lay.capsule.bottom - lay.capsule.top));
        {
          Gdiplus::SolidBrush cap_brush(dark ? argb(230, "#33302B")
                                             : argb(235, "#FFFDFB"));
          Gdiplus::GraphicsPath cap_path;
          add_rounded_rect(cap_path, cap_box.X, cap_box.Y, cap_box.Width,
                           cap_box.Height, 12.0f * dpf);
          graphics.FillPath(&cap_brush, &cap_path);
          Gdiplus::Pen cap_stroke(dark ? Gdiplus::Color(20, 255, 255, 255)
                                       : Gdiplus::Color(20, 0, 0, 0),
                                  1.0f * dpf);
          graphics.DrawPath(&cap_stroke, &cap_path);
        }
        // Message: paint the complete caption using the same wrapping width as measurement.
        {
          Gdiplus::FontFamily family(IsCjkText(caption) ? L"Microsoft YaHei UI"
                                                        : L"Segoe UI");
          Gdiplus::Font font(&family, 14.0f * dpf, Gdiplus::FontStyleBold,
                             Gdiplus::UnitPixel);
          Gdiplus::StringFormat fmt;
          fmt.SetAlignment(Gdiplus::StringAlignmentNear);
          fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
          fmt.SetTrimming(Gdiplus::StringTrimmingNone);
          Gdiplus::SolidBrush text_brush(dark ? argb(255, "#F1EEE7")
                                              : argb(255, "#2D2A28"));
          Gdiplus::RectF box(cap_box.X + 16.0f * dpf, cap_box.Y + 10.0f * dpf,
                             cap_box.Width - 32.0f * dpf,
                             cap_box.Height - 20.0f * dpf);
          graphics.DrawString(caption.c_str(), -1, &font, box, &fmt,
                              &text_brush);
        }
        if (lay.later.right > lay.later.left) {
          // The Later tag: one click defers every merged kind (issue #140).
          // Its own stadium pill below the capsule, centered like macOS.
          Gdiplus::RectF tag_box(
              static_cast<float>(lay.later.left),
              static_cast<float>(lay.later.top),
              static_cast<float>(lay.later.right - lay.later.left),
              static_cast<float>(lay.later.bottom - lay.later.top));
          Gdiplus::GraphicsPath tag_path;
          float const tag_cap = tag_box.Height;
          tag_path.AddArc(tag_box.X, tag_box.Y, tag_cap, tag_cap, 90, 180);
          tag_path.AddArc(tag_box.X + tag_box.Width - tag_cap, tag_box.Y,
                          tag_cap, tag_cap, 270, 180);
          tag_path.CloseFigure();
          Gdiplus::SolidBrush tag_brush(dark ? argb(255, "#4A453D")
                                             : argb(255, "#EFE3D2"));
          graphics.FillPath(&tag_brush, &tag_path);
          Gdiplus::FontFamily tag_family(
              IsCjkText(later_tag_text) ? L"Microsoft YaHei UI" : L"Segoe UI");
          Gdiplus::Font tag_font(&tag_family, 11.5f * dpf,
                                 Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
          Gdiplus::SolidBrush tag_text_brush(
              dark ? argb(255, "#F1EEE7") : argb(255, "#2D2A28"));
          Gdiplus::StringFormat tag_format;
          tag_format.SetAlignment(Gdiplus::StringAlignmentCenter);
          tag_format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
          graphics.DrawString(later_tag_text.c_str(), -1, &tag_font, tag_box,
                              &tag_format, &tag_text_brush);
        }
      }

      // The invitation bubble attached to the pet (2026-11-15 contract).
      if (attending && !bubble_title.empty() &&
          lay.bubble.right > lay.bubble.left) {
        auto add_rounded_rect = [](Gdiplus::GraphicsPath& p, float x, float y,
                                   float w, float h, float r) {
          float const d = std::min(2.0f * r, 2.0f * std::min(w, h));
          p.AddArc(x, y, d, d, 180, 90);
          p.AddArc(x + w - d, y, d, d, 270, 90);
          p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
          p.AddArc(x, y + h - d, d, d, 90, 90);
          p.CloseFigure();
        };
        Gdiplus::RectF card_box(
            static_cast<float>(lay.bubble.left),
            static_cast<float>(lay.bubble.top),
            static_cast<float>(lay.bubble.right - lay.bubble.left),
            static_cast<float>(lay.bubble.bottom - lay.bubble.top));
        {
          // Window surfaces from the contract palette (no inversion needed —
          // both themes pair with the same character colors).
          Gdiplus::SolidBrush card_brush(dark ? argb(246, "#282622")
                                              : argb(250, "#F8F7F3"));
          Gdiplus::GraphicsPath card_path;
          add_rounded_rect(card_path, card_box.X, card_box.Y, card_box.Width,
                           card_box.Height, 14.0f * dpf);
          graphics.FillPath(&card_brush, &card_path);
          Gdiplus::Pen card_stroke(dark ? Gdiplus::Color(26, 255, 255, 255)
                                        : Gdiplus::Color(26, 0, 0, 0),
                                   1.0f * dpf);
          graphics.DrawPath(&card_stroke, &card_path);
        }
        Gdiplus::FontFamily family(IsCjkText(bubble_title)
                                       ? L"Microsoft YaHei UI" : L"Segoe UI");
        Gdiplus::Font heading_font(&family, 14.0f * dpf,
                                   Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font small_font(&family, 11.5f * dpf,
                                 Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::StringFormat fmt;
        fmt.SetAlignment(Gdiplus::StringAlignmentNear);
        fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
        Gdiplus::SolidBrush ink_brush(dark ? argb(255, "#F1EBDF")
                                           : argb(255, "#26241F"));
        Gdiplus::SolidBrush muted_brush(dark ? argb(255, "#C0B5A4")
                                             : argb(255, "#655F55"));
        Gdiplus::SolidBrush accent_brush(dark ? argb(255, "#EFAA85")
                                              : argb(255, "#A7472C"));
        // Heading (up to two wrapped lines).
        {
          float const pad = 16.0f * dpf;
          float const close_sz = 22.0f * dpf;
          Gdiplus::RectF head_box(
              card_box.X + pad, card_box.Y + pad,
              card_box.Width - 2 * pad - close_sz,
              card_box.Height);
          graphics.DrawString(bubble_title.c_str(), -1, &heading_font,
                              head_box, &fmt, &ink_brush);
          // × close: a 22 dp circle with an x mark.
          Gdiplus::RectF close_box(
              static_cast<float>(lay.bubble_close.left),
              static_cast<float>(lay.bubble_close.top),
              static_cast<float>(lay.bubble_close.right - lay.bubble_close.left),
              static_cast<float>(lay.bubble_close.bottom - lay.bubble_close.top));
          graphics.FillEllipse(&muted_brush, close_box.X, close_box.Y,
                               close_box.Width, close_box.Height);
          Gdiplus::Pen xpen(dark ? argb(255, "#282622") : argb(255, "#F8F7F3"),
                            2.0f * dpf);
          float const inset = 7.0f * dpf;
          graphics.DrawLine(&xpen, close_box.X + inset, close_box.Y + inset,
                            close_box.X + close_box.Width - inset,
                            close_box.Y + close_box.Height - inset);
          graphics.DrawLine(&xpen, close_box.X + close_box.Width - inset,
                            close_box.Y + inset, close_box.X + inset,
                            close_box.Y + close_box.Height - inset);
        }
        // 做好了 (primary) + 稍后 buttons.
        {
          auto draw_button = [&](RECT const& r, std::wstring const& label,
                                 bool primary) {
            Gdiplus::RectF box(
                static_cast<float>(r.left), static_cast<float>(r.top),
                static_cast<float>(r.right - r.left),
                static_cast<float>(r.bottom - r.top));
            Gdiplus::GraphicsPath btn_path;
            add_rounded_rect(btn_path, box.X, box.Y, box.Width, box.Height,
                             8.0f * dpf);
            // SolidBrush has no copy ctor: construct the fill fresh.
            Gdiplus::SolidBrush fill(
                primary ? (dark ? Gdiplus::Color(255, 239, 170, 133)
                                : Gdiplus::Color(255, 167, 71, 44))
                        : (dark ? Gdiplus::Color(255, 58, 53, 46)
                                : Gdiplus::Color(255, 255, 255, 255)));
            graphics.FillPath(&fill, &btn_path);
            if (!primary) {
              Gdiplus::Pen stroke(dark ? Gdiplus::Color(40, 255, 255, 255)
                                       : Gdiplus::Color(36, 0, 0, 0),
                                  1.0f * dpf);
              graphics.DrawPath(&stroke, &btn_path);
            }
            Gdiplus::SolidBrush label_brush(
                primary ? (dark ? Gdiplus::Color(255, 36, 28, 22)
                                : Gdiplus::Color(255, 248, 247, 243))
                        : (dark ? Gdiplus::Color(255, 241, 235, 223)
                                : Gdiplus::Color(255, 38, 36, 31)));
            Gdiplus::StringFormat centered;
            centered.SetAlignment(Gdiplus::StringAlignmentCenter);
            centered.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            graphics.DrawString(label.c_str(), -1, &small_font, box,
                                &centered, &label_brush);
          };
          draw_button(lay.bubble_done, done_tag_text, true);
          draw_button(lay.bubble_later, later_button_text, false);
        }
        // 只做了一部分 disclosure row (or the expanded checklist).
        {
          Gdiplus::RectF row_box(
              static_cast<float>(lay.bubble_partial.left),
              static_cast<float>(lay.bubble_partial.top),
              static_cast<float>(lay.bubble_partial.right - lay.bubble_partial.left),
              static_cast<float>(lay.bubble_partial.bottom - lay.bubble_partial.top));
          std::wstring const row_text = partial_expanded
                                            ? partial_confirm_text
                                            : partial_text + L"  +";
          graphics.DrawString(row_text.c_str(), -1, &small_font, row_box,
                              &fmt, &muted_brush);
        }
        if (partial_expanded) {
          for (std::size_t i = 0; i < lay.bubble_checks.size(); ++i) {
            RECT const& r = lay.bubble_checks[i];
            bool const checked = i < kind_checked.size() && kind_checked[i];
            float const box_d = 15.0f * dpf;
            float const cxp = static_cast<float>(r.left) + 2.0f * dpf;
            float const cyp = (static_cast<float>(r.top) +
                               static_cast<float>(r.bottom)) / 2.0f - box_d / 2;
            Gdiplus::RectF check_box(cxp, cyp, box_d, box_d);
            {
              Gdiplus::GraphicsPath check_path;
              add_rounded_rect(check_path, check_box.X, check_box.Y,
                               check_box.Width, check_box.Height,
                               3.0f * dpf);
              Gdiplus::SolidBrush fill(
                  checked ? (dark ? Gdiplus::Color(255, 239, 170, 133)
                                  : Gdiplus::Color(255, 167, 71, 44))
                          : Gdiplus::Color(255, 255, 255, 255));
              graphics.FillPath(&fill, &check_path);
              Gdiplus::Pen check_stroke(
                  dark ? Gdiplus::Color(60, 255, 255, 255)
                       : Gdiplus::Color(60, 0, 0, 0),
                  1.0f * dpf);
              graphics.DrawPath(&check_stroke, &check_path);
              if (checked) {
                Gdiplus::Pen tick(dark ? argb(255, "#241C16")
                                       : argb(255, "#F8F7F3"),
                                  2.0f * dpf);
                graphics.DrawLine(&tick, check_box.X + 3.0f * dpf,
                                  check_box.Y + 8.0f * dpf,
                                  check_box.X + 6.5f * dpf,
                                  check_box.Y + 11.5f * dpf);
                graphics.DrawLine(&tick, check_box.X + 6.5f * dpf,
                                  check_box.Y + 11.5f * dpf,
                                  check_box.X + 12.0f * dpf,
                                  check_box.Y + 4.0f * dpf);
              }
            }
            Gdiplus::RectF label_box(check_box.X + check_box.Width + 6.0f * dpf,
                                     static_cast<float>(r.top),
                                     static_cast<float>(r.right - r.left) -
                                         check_box.Width - 8.0f * dpf,
                                     static_cast<float>(r.bottom - r.top));
            graphics.DrawString(kind_labels[i].c_str(), -1, &small_font,
                                label_box, &fmt, &ink_brush);
          }
          if (lay.bubble_confirm.right > lay.bubble_confirm.left) {
            Gdiplus::RectF confirm_box(
                static_cast<float>(lay.bubble_confirm.left),
                static_cast<float>(lay.bubble_confirm.top),
                static_cast<float>(lay.bubble_confirm.right - lay.bubble_confirm.left),
                static_cast<float>(lay.bubble_confirm.bottom - lay.bubble_confirm.top));
            Gdiplus::GraphicsPath confirm_path;
            add_rounded_rect(confirm_path, confirm_box.X, confirm_box.Y,
                             confirm_box.Width, confirm_box.Height,
                             8.0f * dpf);
            graphics.FillPath(&accent_brush, &confirm_path);
            Gdiplus::SolidBrush confirm_label(
                dark ? Gdiplus::Color(255, 36, 28, 22)
                     : Gdiplus::Color(255, 248, 247, 243));
            Gdiplus::StringFormat centered;
            centered.SetAlignment(Gdiplus::StringAlignmentCenter);
            centered.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            graphics.DrawString(partial_confirm_text.c_str(), -1, &small_font,
                                confirm_box, &centered, &confirm_label);
            Gdiplus::RectF note_box(
                static_cast<float>(lay.bubble.left) + 16.0f * dpf,
                confirm_box.Y + confirm_box.Height + 10.0f * dpf,
                card_box.Width - 32.0f * dpf,
                2.0f * small_font.GetHeight(&graphics));
            graphics.DrawString(partial_note_text.c_str(), -1, &small_font,
                                note_box, &fmt, &muted_brush);
          }
        }
      }

      // The ••• menu button under the pet (the same compact menu as the
      // tray; a stadium pill with three dots).
      if (lay.menu.right > lay.menu.left) {
        Gdiplus::RectF menu_box(
            static_cast<float>(lay.menu.left), static_cast<float>(lay.menu.top),
            static_cast<float>(lay.menu.right - lay.menu.left),
            static_cast<float>(lay.menu.bottom - lay.menu.top));
        Gdiplus::GraphicsPath menu_path;
        {
          float const r_cap = menu_box.Height;
          menu_path.AddArc(menu_box.X, menu_box.Y, r_cap, r_cap, 90, 180);
          menu_path.AddArc(menu_box.X + menu_box.Width - r_cap, menu_box.Y,
                           r_cap, r_cap, 270, 180);
          menu_path.CloseFigure();
        }
        // Match the SwiftUI companion's high-contrast resting capsule.
        // The proximity timer invalidates the surface only on hover transitions.
        Gdiplus::SolidBrush menu_brush(
            dark ? Gdiplus::Color(menu_hover ? 255 : 230, 40, 38, 34)
                 : Gdiplus::Color(menu_hover ? 255 : 240, 248, 247, 243));
        graphics.FillPath(&menu_brush, &menu_path);
        Gdiplus::Pen menu_stroke(dark ? Gdiplus::Color(31, 255, 255, 255)
                                      : Gdiplus::Color(26, 0, 0, 0),
                                 1.0f * dpf);
        graphics.DrawPath(&menu_stroke, &menu_path);
        Gdiplus::SolidBrush dots(dark ? argb(255, "#C0B5A4")
                                      : argb(255, "#655F55"));
        float const mid_y = menu_box.Y + menu_box.Height / 2;
        for (int i = -1; i <= 1; ++i) {
          graphics.FillEllipse(&dots, menu_box.X + menu_box.Width / 2 + i * 6.0f * dpf - 1.6f * dpf,
                               mid_y - 1.6f * dpf, 3.2f * dpf, 3.2f * dpf);
        }
      }
    }

    // Cache the straight-alpha plane for the per-pixel proximity and hit
    // tests (the alpha byte is untouched by premultiply; copy before it
    // anyway so the cache stays independent of the DIB lifetime).
    // Stage hit-test data until the compositor accepts this frame.
    // A failed update must retain the geometry of the previous frame.
    try {
      next_alpha.resize(static_cast<size_t>(size.cx) * size.cy);
    } catch (...) {
      ::SelectObject(mem, old);
      ::DeleteObject(dib);
      ::DeleteDC(mem);
      ::ReleaseDC(nullptr, screen);
      mubi_trace("render:alpha-allocation-failed");
      return;
    }
    {
      BYTE const* src_bits = static_cast<BYTE*>(bits);
      size_t const pixels = next_alpha.size();
      for (size_t i = 0; i < pixels; ++i) next_alpha[i] = src_bits[i * 4 + 3];
    }

    mubi_detail::premultiply(static_cast<BYTE*>(bits), size.cx * size.cy);

    // Content + dock positioning in one atomic UpdateLayeredWindow. While a
    // user drag is in flight the position is pinned: a NULL pptDst keeps the
    // dragged coordinates and animation repaints cannot re-home the window.
    POINT dst = visit_phase == VisitPhase::None
                    ? dock_position(size) : visit_position;
    POINT src{0, 0};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    POINT* const ppt_dst = dragging ? nullptr : &dst;
    if (!::UpdateLayeredWindow(hwnd, screen, ppt_dst, &size, mem, &src, 0,
                               &blend, ULW_ALPHA)) {
      mubi_trace("render:ulw-failed");
    } else {
      alpha_cache.swap(next_alpha);
      alpha_size = lay.surface;
      rendered_menu_rect = lay.menu;
      rendered_pet_rect = lay.pet;
      rendered_layout = lay;
    }
    ::SelectObject(mem, old);
    ::DeleteObject(dib);
    ::DeleteDC(mem);
    ::ReleaseDC(nullptr, screen);
  }

  static bool IsCjkText(std::wstring const& text) {
    for (wchar_t ch : text) {
      if (ch >= 0x2E80) return true;
    }
    return false;
  }

  // Art direction per card build: the same setting XAML's ActualTheme
  // resolves, read from the registry (never touches any window tree).
  static bool IsDark() {
    HIGHCONTRAST hc{sizeof(HIGHCONTRAST)};
    if (::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
        (hc.dwFlags & HCF_HIGHCONTRASTON)) {
      return true;
    }
    DWORD light = 1;
    DWORD size = sizeof(light);
    if (::RegGetValueW(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes"
                       L"\\Personalize",
                       L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr,
                       &light, &size) == ERROR_SUCCESS) {
      return light == 0;
    }
    return false;
  }

  static bool IsDueState(MubiState state) {
    return state == MubiState::Water || state == MubiState::Stand ||
           state == MubiState::Eyes;
  }

  void StopVisit() {
    if (visit_timer) visit_timer.Stop();
    visit_phase = VisitPhase::None;
    visit_step = 0;
  }

  void StartVisit(MubiState state) {
    // Focus, Still and short "Later" replies do not travel.
    if (!IsDueState(state) || motion == "still" || quiet) return;
    // Respect the native Windows accessibility preference for less animation.
    BOOL client_animation_enabled = TRUE;
    if (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0,
                                &client_animation_enabled, 0) &&
        !client_animation_enabled) return;
    SIZE const size = ComputeLayout().surface;
    visit_home = dock_position(size);
    HMONITOR const monitor = ::MonitorFromPoint(visit_home, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(MONITORINFO)};
    if (!::GetMonitorInfoW(monitor, &info)) return;
    RECT const wa = info.rcWork;
    // RECT and SIZE use LONG; keep std::clamp operands the same type on
    // MSVC (mixing LONG with int fails template argument deduction).
    LONG const margin = 16;
    LONG const max_x = std::max(wa.left + margin,
                                wa.right - size.cx - margin);
    LONG const max_y = std::max(wa.top + margin,
                                wa.bottom - size.cy - margin);
    visit_target.x = std::clamp(wa.left + (wa.right - wa.left - size.cx) / 2,
                                wa.left + margin, max_x);
    visit_target.y = std::clamp(wa.top + (wa.bottom - wa.top - size.cy) / 2,
                                wa.top + margin, max_y);
    visit_position = visit_home;
    visit_step = 0;
    visit_phase = VisitPhase::Approaching;
    if (!visit_timer) {
      visit_timer = make_timer(std::chrono::milliseconds(40), true, [this] {
        if (hwnd == nullptr || quiet) { StopVisit(); return; }
        if (visit_phase != VisitPhase::Approaching &&
            visit_phase != VisitPhase::Returning) {
          if (visit_timer) visit_timer.Stop();
          return;
        }
        bool const returning = visit_phase == VisitPhase::Returning;
        int const steps = returning ? 12 : 18;
        double const t = std::min(1.0,
                                  static_cast<double>(++visit_step) / steps);
        double const eased = t * t * (3.0 - 2.0 * t);
        POINT const from = returning ? visit_target : visit_home;
        POINT const to = returning ? visit_home : visit_target;
        visit_position = POINT{
            static_cast<LONG>(std::lround(from.x + (to.x - from.x) * eased)),
            static_cast<LONG>(std::lround(from.y + (to.y - from.y) * eased))};
        Render(anim_state, current_message);
        if (t >= 1.0) {
          visit_timer.Stop();
          if (returning) {
            visit_phase = VisitPhase::None;
            ShowIdle();
          } else {
            visit_phase = VisitPhase::Holding;
          }
        }
      });
    }
    visit_timer.Start();
  }

  void BeginReturn() {
    if (visit_phase == VisitPhase::None) { ShowIdle(); return; }
    if (visit_phase == VisitPhase::Returning) return;
    visit_phase = VisitPhase::Returning;
    visit_step = 0;
    if (visit_timer) visit_timer.Start();
  }

  // One expressive gesture per due moment (#56 §4); "still" stays static.
  void StartGesture(MubiState state) {
    if (anim_timer) anim_timer.Stop();
    anim_progress = 1.0;
    std::int64_t ms = 0;
    switch (state) {
      case MubiState::Water: ms = motion == "lively" ? 950 : 750; break;
      case MubiState::Stand: ms = motion == "lively" ? 1150 : 900; break;
      case MubiState::Ack: ms = 450; break;
      default: ms = 0; break;  // eyes/idle/focus are the quietest poses
    }
    BOOL client_animation_enabled = TRUE;
    ::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0,
                            &client_animation_enabled, 0);
    if (ms == 0 || motion == "still" || !client_animation_enabled) return;
    anim_progress = 0.0;
    anim_total_ticks = ms / 33 + 1;
    if (!anim_timer) {
      anim_timer = make_timer(std::chrono::milliseconds(33), true, [this] {
        anim_progress =
            std::min(1.0, anim_progress + 1.0 /
                                        static_cast<double>(anim_total_ticks));
        Render(anim_state, current_message);
        if (anim_progress >= 1.0 && anim_timer) anim_timer.Stop();
      });
    }
    anim_timer.Start();
  }

  // Persistent invitations (issue #140): due cues never auto-return — the
  // surface waits until answered. Only a transient reply (the Later note)
  // settles back after ~5 s; timeouts never ack the cue ledger.
  void StartLabelTimer(std::wstring const& message, MubiState state) {
    if (label_timer) label_timer.Stop();
    if (IsDueState(state)) return;
    // "Always show label" means persistent idle text, NOT a recurring
    // five-second idle timer that repeatedly wakes and recreates Mubi.
    if (message.empty()) return;
    ScheduleLabelReturn(std::chrono::milliseconds(5000));
  }

  // A reused timer must always have the same callback, irrespective of
  // whether an acknowledgement or a transient label first allocated it.
  void ScheduleLabelReturn(std::chrono::milliseconds delay) {
    if (label_timer) label_timer.Stop();
    if (!label_timer) {
      label_timer = make_timer(delay, false, [this] {
        if (IsDueState(anim_state)) return;
        if (visit_phase != VisitPhase::None)
          BeginReturn();
        else
          ShowIdle();
      });
    }
    label_timer.Interval(delay);
    label_timer.Start();
  }

  // ---- petting + repertoire (issue #140) --------------------------------

  void HandleCueClick(LONG x, LONG y) {
    // 2026-11-15 hit contract: the invitation card answers (做到了 / 稍后 /
    // 只做了一部分 / 确认所选 / × 隐藏这次), the ••• button opens the menu,
    // and the character surface is companionship ONLY — a pat never
    // completes anything. The capsule and empty surface answer nothing.
    CueCardLayout const& lay = rendered_layout;
    POINT const point{x, y};
    if (attending && !bubble_title.empty()) {
      if (::PtInRect(&lay.bubble_close, point)) {
        if (on_hide_this) on_hide_this();
        return;
      }
      if (::PtInRect(&lay.bubble_done, point)) {
        if (on_done_all) on_done_all();
        return;
      }
      if (::PtInRect(&lay.bubble_later, point)) {
        if (on_later) on_later();
        return;
      }
      if (!lay.bubble_checks.empty()) {
        for (std::size_t i = 0; i < lay.bubble_checks.size(); ++i) {
          if (::PtInRect(&lay.bubble_checks[i], point)) {
            if (i < kind_checked.size()) kind_checked[i] = !kind_checked[i];
            Render(anim_state, current_message);
            return;
          }
        }
      }
      if (partial_expanded && ::PtInRect(&lay.bubble_confirm, point)) {
        if (on_partial_confirm) {
          std::vector<std::string> selected;
          for (std::size_t i = 0; i < kind_symbols.size() && i < kind_checked.size();
               ++i) {
            if (kind_checked[i]) selected.push_back(kind_symbols[i]);
          }
          if (!selected.empty()) on_partial_confirm(selected);
        }
        return;
      }
      if (partial_expanded && ::PtInRect(&lay.bubble_partial, point)) {
        // Toggling the expanded checklist off collapses it (the prototype's
        // 收起逐项确认 path).
        partial_expanded = false;
        Render(anim_state, current_message);
        return;
      }
      if (!partial_expanded && ::PtInRect(&lay.bubble_partial, point)) {
        partial_expanded = true;
        kind_checked.assign(kind_labels.size(), true);
        Render(anim_state, current_message);
        return;
      }
    }
    if (::PtInRect(&lay.menu, point)) {
      if (on_menu_opened && !menu_tracking) {
        menu_tracking = true;
        try { on_menu_opened(); } catch (...) { menu_tracking = false; throw; }
        menu_tracking = false;
      }
      return;
    }
    if (::PtInRect(&lay.pet, point)) {
      ReactPat();
      if (on_pet) on_pet();
    }
  }

  // Free drag + petting proximity (always on while Mubi is visible): the
  // surface turns hittable only while the cursor rests on an OPAQUE pixel,
  // so transparent margins never become an invisible hit-catcher (issue
  // #54). Outside a drag this also restores pointer-through within one poll
  // (~100 ms) of the cursor leaving the character.
  void StartProximity() {
    if (proximity_timer) {
      if (!proximity_timer.IsRunning()) proximity_timer.Start();
      return;
    }
    proximity_timer = make_timer(std::chrono::milliseconds(100), true,
                                 [this] {
      if (hwnd == nullptr) {
        if (proximity_timer) proximity_timer.Stop();
        return;
      }
      if (dragging || press_active || menu_tracking) return;
      // Reuse the existing visible-only poll, at most once per second.
      // With animations disabled there may be no ambient timer left to
      // discover that the system preference has been enabled again.
      auto const now = ::GetTickCount64();
      if (now - last_motion_check_at_ >= 1000) {
        last_motion_check_at_ = now;
        RefreshAmbientMotionPreference();
      }
      POINT cursor{};
      if (!::GetCursorPos(&cursor)) return;
      RECT rect{};
      if (!::GetWindowRect(hwnd, &rect)) return;
      bool const on_mubi = ::PtInRect(&rect, cursor) != FALSE &&
                           PixelOpaque(cursor.x - rect.left,
                                       cursor.y - rect.top);
      LONG_PTR ex = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
      bool const hittable_now =
          (ex & static_cast<LONG_PTR>(WS_EX_TRANSPARENT)) == 0;
      if (on_mubi != hittable_now) ApplyPlacementStyle(on_mubi);
      POINT local{cursor.x - rect.left, cursor.y - rect.top};
      // Reuse the actual painted rectangle; avoid measuring text and allocating
      // GDI+ objects on every 100 ms proximity tick.
      bool const hovered = on_mubi && ::PtInRect(&rendered_menu_rect, local) != FALSE;
      if (hovered != menu_hover) {
        menu_hover = hovered;
        Render(anim_state, current_message);
      }
    });
    proximity_timer.Start();
  }

  void StopProximity() {
    if (proximity_timer) proximity_timer.Stop();
    ApplyPlacementStyle(false);
  }

  void ReactPat() {
    // Reaction is independent of the pending reminder and its lifetime.
    if (hwnd == nullptr) return;
    auto const now = ::GetTickCount64();
    if (last_pat_expression_ != 0 && now - last_pat_at_ < 650) return;
    if (last_pat_expression_ == 0 || now - last_pat_at_ >= 60000) {
      pat_expression = 1;
    } else {
      std::vector<int> candidates;
      bool const close = now - last_pat_at_ < 5000;
      auto const pool = close ? std::vector<int>{1, 1, 1, 2, 2, 2, 2, 3}
                              : std::vector<int>{1, 1, 1, 2, 2, 3, 3};
      for (int choice : pool)
        if (choice != last_pat_expression_) candidates.push_back(choice);
      std::uniform_int_distribution<size_t> pick(0, candidates.size() - 1);
      pat_expression = candidates[pick(pat_random_)];
    }
    last_pat_expression_ = pat_expression;
    last_pat_at_ = now;
    StopPlay();
    Render(anim_state, current_message);
    BOOL allowed = TRUE;
    if (!quiet && motion != "still" &&
        !(::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &allowed, 0) && !allowed)) {
      StartAct(pat_expression == 3 ? 8 : pat_expression == 2 ? 7 : 6, attending);
    }
    if (!pat_timer) {
      pat_timer = make_timer(std::chrono::milliseconds(4000), false, [this] {
        pat_expression = 0;
        if (hwnd != nullptr) {
          Render(anim_state, current_message);
          SchedulePlay(attending);
        }
      });
    }
    pat_timer.Stop();
    pat_timer.Start();
  }

  void StartAct(int kind, bool /*attending*/) {
    if (hwnd == nullptr) return;
    if (act_timer) act_timer.Stop();
    act = kind;
    act_side = kind == 8 ? 1.0 : (std::uniform_int_distribution<int>(0, 1)(pat_random_) == 0 ? 1.0 : -1.0);
    act_progress = 0.0;
    act_total_ticks = (kind == 5 ? 180.0 : kind == 9 ? 1000.0 : kind == 10 ? 900.0 : 600.0) / 33.0 + 1.0;
    if (!act_timer) {
      act_timer = make_timer(std::chrono::milliseconds(33), true,
                             [this] {
        if (hwnd == nullptr) { StopPlay(); return; }
        BOOL allowed = TRUE;
        if (quiet || motion == "still" || (attending && !pat_expression) || press_active || dragging || menu_tracking ||
            (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &allowed, 0) && !allowed)) {
          StopPlay();
          Render(anim_state, current_message);
          SchedulePlay(this->attending);
          return;
        }
        act_progress = std::min(
            1.0, act_progress + 1.0 / act_total_ticks);
        Render(anim_state, current_message);
        if (act_progress >= 1.0) {
          if (act_timer) act_timer.Stop();
          act = 0;
          act_progress = 1.0;
          SchedulePlay(this->attending);
        }
      });
    }
    act_timer.Start();
  }

  void RefreshAmbientMotionPreference() {
    if (hwnd == nullptr || quiet || motion == "still" ||
        attending || anim_state != MubiState::Idle || pat_expression) return;
    BOOL allowed = TRUE;
    if (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &allowed, 0) && !allowed) {
      if (ambient_since_ || act || (play_timer && play_timer.IsRunning())) {
        StopPlay();
        Render(anim_state, current_message);
      }
      return;
    }
    // Never restart the random wait or a gesture already in progress.
    if (!(play_timer && play_timer.IsRunning()) &&
        !(act_timer && act_timer.IsRunning())) {
      SchedulePlay(false);
    }
  }

  void SchedulePlay(bool attending) {
    if (play_timer) play_timer.Stop();
    if (hwnd == nullptr || motion == "still" || quiet || attending || pat_expression || anim_state != MubiState::Idle) return;
    BOOL client_animation_enabled = TRUE;
    if (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0,
                                &client_animation_enabled, 0) &&
        !client_animation_enabled) {
      return;
    }
    if (attending != this->attending) return;
    if (!ambient_since_) ambient_since_ = ::GetTickCount64();
    auto const ms = std::uniform_int_distribution<int>(5000, 12000)(pat_random_);
    if (!play_timer) {
      play_timer = make_timer(std::chrono::milliseconds(ms), false,
                              [this] {
        if (play_timer) play_timer.Stop();
        if (hwnd == nullptr || motion == "still" || quiet) {
          return;
        }
        if (this->attending || anim_state != MubiState::Idle || pat_expression || dragging || press_active || menu_tracking) {
          SchedulePlay(this->attending);
          return;
        }
        BOOL allowed = TRUE;
        if (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &allowed, 0) && !allowed) return;
        int const choice = std::uniform_int_distribution<int>(0, 11)(pat_random_);
        auto const now = ::GetTickCount64();
        bool const yawn = ambient_since_ && now - ambient_since_ >= 480000 &&
            (!last_yawn_at_ || now - last_yawn_at_ >= 360000) &&
            (!last_stretch_at_ || now - last_stretch_at_ >= 30000) &&
            std::uniform_int_distribution<int>(0, 9)(pat_random_) == 0;
        bool const stretch = !yawn && (!last_yawn_at_ || now - last_yawn_at_ >= 30000) && ambient_since_ && now - ambient_since_ >= 180000 &&
            (!last_stretch_at_ || now - last_stretch_at_ >= 240000) &&
            std::uniform_int_distribution<int>(0, 5)(pat_random_) == 0;
        int const kind = yawn ? 10 : stretch ? 9 : choice < 8 ? 5 : choice < 10 ? 6 : choice == 10 ? 7 : 8;
        if (stretch) last_stretch_at_ = now;
        if (yawn) last_yawn_at_ = now;
        StartAct(kind, false);
      });
    }
    play_timer.Interval(std::chrono::milliseconds(ms));
    play_timer.Start();
  }

  void StopPlay() {
    ambient_since_ = 0;
    last_stretch_at_ = 0;
    last_yawn_at_ = 0;
    if (play_timer) play_timer.Stop();
    if (act_timer) act_timer.Stop();
    act = 0;
    act_progress = 1.0;
  }
};

}  // namespace winrt::RivetHost::implementation
