# Native companion visual acceptance

This checklist applies to the actual packaged Movebit hosts, not the HTML prototype. Passing build, AX/UIA, or path syntax tests is necessary but does not establish visual quality.

## Evidence

Record the candidate commit, OS version, display scale, locale, theme, and package version. Use an isolated test profile and a clean test desktop. Capture screenshots of the actual companion, not a mockup. Do not capture unrelated personal desktop content.

## Required checks

| Scenario | Pass condition |
| --- | --- |
| Menu, default bottom-right position | All entries visible and selectable; pet never covers the menu |
| Menu, each work-area corner | Menu remains on the active display and avoids the companion where space permits |
| Menu with invitation and caption | No overlap that obscures controls; Escape dismisses without recording a cue |
| Reaction caption, English and Chinese | Entire localized sentence visible, no clipping or unexpected ellipsis |
| Caption appearance/disappearance | Pet remains within work area; no distracting jumps |
| First invitation appears at bottom-right (macOS) | Without any pat, click or subsequent backend refresh, the entire panel and its controls fit on screen. The packaged AX test checks the initial invitation and post-pat geometry; inspect both screenshots for clipping. |
| Waiting, greeting, happy, wink, peek | Coherent eyes and mouth, no malformed geometry |
| Water, move, eye rest, focus, sleep | Recognizable props, calm expressions and no distorted paths |
| Held, landed, completion, later | Smooth feedback; no abrupt stale animation |
| Confirmed completion and interruption (both hosts) | An actual newly settled kind and an empty latest ledger permit a completion reaction. Partial, duplicate, stale and failed responses never celebrate over a residual invitation. Trigger a new cue (including identical kinds with a new id), Focus or lock while the reaction is playing; the new state takes precedence. Verify native behavior, not just RPC success. |
| Drag and pat | Drag does not trigger pat; pat does not complete a reminder |
| Reminder replacement during capture (Windows) | Hold on an existing invitation action, trigger a different cue or Focus transition, then release. No stale click reaches the replacement invitation, no interrupted drag position is saved, and the next ordinary click works. |
| Reminder replacement while companion menu is open (Windows) | Open the companion's menu on a cue; change the backend invitation id or remaining kinds before selecting a response. The stale command does not settle the replacement. Reopening shows current actions. |
| Backend reconciliation (Windows) | Complete one kind of a merged invitation; remaining kinds appear promptly after the RPC response. Done/Later/Hide remove only the settled invitation. An older pending-state read cannot overwrite a newer cue. |
| Failed invitation compositor update (Windows, fault-injection) | If the replacement layered-window update fails, the previous actionable pixels disappear, no new display acknowledgement is sent, and the pending backend cue remains available for retry. Requires an instrumented fault or native test harness; do not mark passed without evidence. |
| Hide or lock during interaction | Interrupt a press or drag, then restore the companion. Temporary capture/monitors are released, no hidden window reopens from a stale timer, and idle gestures resume only when eligible. |
| Reduced motion | Respects system setting; no unnecessary repetitive gestures |
| Live reduced-motion toggle | Disable animations during an autonomous gesture; it settles and no new gestures start. Re-enable without restarting the app; ordinary waiting gestures resume after a fresh interval, no overdue rare action plays. Hidden and Focus states remain quiet. |
| Long quiet interval and interruption | Stretch/yawn are infrequent, anchored and silent; a pat, drag, incoming invitation or menu takes precedence. No health completion or snooze is generated. |
| Light and dark theme | Readable captions and menu controls over both light and dark desktop backgrounds |
| Display scale and monitor changes | Windows 100/125/150/200%; macOS Retina and external display when available; no clipped controls |

Repeat on macOS and Windows for supported states. Record unavailable hardware or platform-specific unsupported expressions explicitly rather than marking them passed.

## Running existing acceptance

Run `raco rivet acceptance --json` for the packaged platform. The macOS suite captures invitation and reaction evidence. On an interactive Windows test desktop, after packaging, run:

```powershell
pwsh -File scripts/e2e/e2e-windows.ps1 -Visual
```

The Windows visual switch is opt-in and requires a desktop session. Standard headless Windows acceptance does not exercise the companion window. Screenshot capture alone is not a visual assertion.

On an isolated interactive test desktop only, add `-InteractiveSmoke` to exercise a real idle pet click. The probe verifies the process owns the native hit target before sending mouse input, records the pre-click, expanded reaction and restored frame, checks work-area bounds, and saves the reaction/restored screenshots and `interactive-smoke.json`. It restores the cursor in cleanup. This is a narrow idle reaction smoke test; it does not validate the reminder ledger, drag, menu commands, locale/theme/DPI coverage or human visual quality.

## Release decision

Attach evidence and a pass/fail/not-run result for each applicable scenario. Any observed menu obstruction, truncated localized caption, broken art, or accidental reminder completion blocks visual sign-off. Do not describe unexecuted checks as passed. A human visual review is required for character appeal; syntax validation cannot assess cuteness.

### Windows quit confirmation (#220; pending real desktop verification)

From the installed native app, test both the notification-area menu and Mubi context menu, with the utility window visible and hidden. Expect one WinUI ContentDialog with the localized exit title, reminder warning, Cancel as default, and explicit Quit. Verify light/dark and Chinese/English, Enter on default and Escape both cancel, a hidden utility window returns to hidden, repeated exit requests do not stack dialogs, reminders remain active after cancel, and explicit Quit exits with the existing flush path. Verify restart-to-install still bypasses user confirmation. Capture real before/after screenshots and process state; a build or legacy acceptance-mode window close alone is not evidence of these scenarios.
