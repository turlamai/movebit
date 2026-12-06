#lang racket/base

;; The core state machine, an exact port of Services/ReminderScheduler.cs.
;; Three independent reminder cycles advance on Tick, all on the one product
;; cadence (issue #140: sit 50 / water 60 / micro 20 active minutes):
;;   - sit cycle: accumulates ACTIVE time only, fires "stand up" reminders
;;   - water cycle: same accumulation (only meaningful while at the desk)
;;   - micro cycle: lightweight short-break nudges
;; When the user goes idle beyond the away threshold, all cycles freeze; when
;; they come back the cycles reset — the break already happened, no nagging
;; after it. Continuous-session time is tracked separately and resets after a
;; real away break, a self-reported stand-up (acknowledged sit cue), pause,
;; or day rollover.
;;
;; Clocks are integer milliseconds; the `now` thunk is injected so tests drive
;; a virtual clock. The idle provider returns idle SECONDS or #f (#f means
;; "cannot know" and is treated as active — never invent idle time).

(require "config.rkt"
         "history.rkt"
         "timeutil.rkt")

(provide (struct-out day-stats)
        (struct-out movebit-scheduler)
         make-scheduler
         scheduler-config
         set-scheduler-config!
         sit-cycle-ms
         water-cycle-ms
         micro-cycle-ms
         snooze-ms
         scheduler-tick!
         scheduler-set-system-inactive!
         scheduler-system-inactive?
         scheduler-pause-for!
         scheduler-resume!
         scheduler-end-session!
         scheduler-snooze!
         scheduler-restore-today!
         scheduler-stats
         scheduler-sit-cycle-elapsed-ms
         scheduler-current-session-active-time-ms
         scheduler-paused?
         scheduler-paused-until-ms
         max-tick-delta-ms)

;; Raise on the away -> active transition (user just sat back down).
;; Callbacks are optional and invoked synchronously inside the tick.
(struct movebit-scheduler
  (config-box           ; box of reminder-config, live-mutable
   now                  ; (-> integer-ms)
   idle                 ; (-> (or/c real? #f)) idle seconds or #f
   last-tick-ms
   was-away
   sit-accum-ms
   water-accum-ms
   micro-accum-ms
   session-accum-ms
   system-inactive      ; independent of the user's timed pause
   paused-until-ms      ; #f or integer-ms
   stats                ; day-stats (immutable, replaced on day roll)
   restored-for         ; #f or date key (RestoreToday idempotence)
   on-reminder          ; #f or (kind count-today active-ms) -> any
   on-user-returned     ; #f or (-> any)
   on-day-completed)    ; #f or (day-stats) -> any  (archive hook, fires BEFORE reset)
  #:transparent
  #:mutable)

(struct day-stats
  (date-key              ; "yyyy-MM-dd"
   active-ms
   longest-session-ms
   sit-reminders
   water-reminders
   micro-breaks)
  #:transparent)

(define (fresh-stats key)
  (day-stats key 0 0 0 0 0))

(define max-tick-delta-ms (* 10 60 1000)) ; unobserved interval threshold

(define minute-ms 60000)

;; The one product cadence (issue #140): the balanced rhythm IS the product.
;; Not configurable — "don't want to be bothered right now" is Focus and
;; pause, not a dial. Keep in sync with the README's stated defaults.
(define sit-cycle-minutes 50)
(define water-cycle-minutes 60)
(define micro-cycle-minutes 20)
(define away-threshold-minutes 5)
(define snooze-minutes 10)

(define sit-cycle-ms (* sit-cycle-minutes minute-ms))
(define water-cycle-ms (* water-cycle-minutes minute-ms))
(define micro-cycle-ms (* micro-cycle-minutes minute-ms))
(define away-threshold-seconds (* away-threshold-minutes 60))
(define snooze-ms (* snooze-minutes minute-ms))

(define (make-scheduler config now idle
                        #:on-reminder [on-reminder #f]
                        #:on-user-returned [on-user-returned #f]
                        #:on-day-completed [on-day-completed #f])
  (movebit-scheduler (box config)
                     now
                     idle
                     (now)
                     #f
                     0 0 0 0
                     #f
                     #f
                     (fresh-stats (ms->date-key (now)))
                     #f
                     on-reminder
                     on-user-returned
                     on-day-completed))

(define (scheduler-config s) (unbox (movebit-scheduler-config-box s)))

(define (set-scheduler-config! s config)
  (set-box! (movebit-scheduler-config-box s) (clamp-config config)))

(define (scheduler-stats s) (movebit-scheduler-stats s))

;; Active time accumulated in the current sit cycle (UI progress display).
(define (scheduler-sit-cycle-elapsed-ms s)
  (max 0 (movebit-scheduler-sit-accum-ms s)))

;; Continuous active work since the last real break/pause/day boundary.
(define (scheduler-current-session-active-time-ms s)
  (max 0 (movebit-scheduler-session-accum-ms s)))

(define (scheduler-system-inactive? s)
  (movebit-scheduler-system-inactive s))

;; Native hosts will supply the combined lock/suspend state. Duplicate
;; notifications are harmless; neither transition changes the user's pause.
(define (scheduler-set-system-inactive! s inactive?)
  (unless (boolean? inactive?)
    (raise-argument-error 'scheduler-set-system-inactive! "boolean?" inactive?))
  (unless (eq? inactive? (scheduler-system-inactive? s))
    (set-movebit-scheduler-system-inactive! s inactive?)
    (set-movebit-scheduler-last-tick-ms! s ((movebit-scheduler-now s)))
    (set-movebit-scheduler-session-accum-ms! s 0)
    (reset-cycles! s)
    (set-movebit-scheduler-was-away! s #f)))

(define (scheduler-paused? s)
  (define until (movebit-scheduler-paused-until-ms s))
  (and until (< ((movebit-scheduler-now s)) until)))

(define (scheduler-paused-until-ms s)
  (and (scheduler-paused? s) (movebit-scheduler-paused-until-ms s)))

;; Fire a reminder callback if one is installed.
(define (fire-reminder! s kind count active-ms)
  (define cb (movebit-scheduler-on-reminder s))
  (when cb (cb kind count active-ms)))

(define (fire-user-returned! s)
  (define cb (movebit-scheduler-on-user-returned s))
  (when cb (cb)))

(define (fire-day-completed! s stats)
  (define cb (movebit-scheduler-on-day-completed s))
  (when cb (cb stats)))

(define (reset-cycles! s)
  (set-movebit-scheduler-sit-accum-ms! s 0)
  (set-movebit-scheduler-water-accum-ms! s 0)
  (set-movebit-scheduler-micro-accum-ms! s 0))

(define (stats-add-active stats ms)
  (struct-copy day-stats stats [active-ms (+ (day-stats-active-ms stats) ms)]))

(define (stats-with-longest stats session-ms)
  (if (> session-ms (day-stats-longest-session-ms stats))
      (struct-copy day-stats stats [longest-session-ms session-ms])
      stats))

(define (stats-count+ stats field)
  (case field
    [(sit) (struct-copy day-stats stats
                        [sit-reminders (add1 (day-stats-sit-reminders stats))])]
    [(water) (struct-copy day-stats stats
                         [water-reminders (add1 (day-stats-water-reminders stats))])]
    [(micro) (struct-copy day-stats stats
                          [micro-breaks (add1 (day-stats-micro-breaks stats))])]))

(define (stats-count stats field)
  (case field
    [(sit) (day-stats-sit-reminders stats)]
    [(water) (day-stats-water-reminders stats)]
    [(micro) (day-stats-micro-breaks stats)]))

;; Archive hook before the daily reset (day-completed fires first).
(define (roll-day-if-needed! s now)
  (define today (ms->date-key now))
  (unless (string=? (day-stats-date-key (movebit-scheduler-stats s)) today)
    (fire-day-completed! s (movebit-scheduler-stats s))
    (set-movebit-scheduler-stats! s (fresh-stats today))
    (set-movebit-scheduler-session-accum-ms! s 0)))

;; Advance the state machine. The backend drives this from a 30 s tick thread.
(define (scheduler-tick! s)
  (define now ((movebit-scheduler-now s)))
  ;; Measure the observation gap before pause expiry can advance last-tick
  ;; to its deadline. Otherwise a long unobserved sleep ending shortly
  ;; after that deadline appears to be a short, active sample.
  (define observation-gap (- now (movebit-scheduler-last-tick-ms s)))
  (roll-day-if-needed! s now)

  ;; Pause handling: while paused nothing accumulates. A pause may expire
  ;; between ticks — count only the portion after the exact deadline.
  (define paused-until (movebit-scheduler-paused-until-ms s))
  (when paused-until
    (cond [(< now paused-until)
           (set-movebit-scheduler-last-tick-ms! s now)
           (void)]
          [else
           (when (< (movebit-scheduler-last-tick-ms s) paused-until)
             (set-movebit-scheduler-last-tick-ms! s paused-until))
           (set-movebit-scheduler-paused-until-ms! s #f)]))

  (when (scheduler-system-inactive? s)
    (set-movebit-scheduler-last-tick-ms! s now))
  (unless (or (scheduler-system-inactive? s)
              (movebit-scheduler-paused-until-ms s))
    (define raw-delta (- now (movebit-scheduler-last-tick-ms s)))
    (define delta
      (cond [(< raw-delta 0) 0]            ; clock stepped backwards
            [(> raw-delta max-tick-delta-ms) 0] ; unobserved sleep/suspend gap
            [else raw-delta]))
    (set-movebit-scheduler-last-tick-ms! s now)

    (define idle ((movebit-scheduler-idle s)))
    (define away (and idle (>= idle away-threshold-seconds)))
    (cond
      [(> observation-gap max-tick-delta-ms)
       ;; A long observation gap is not evidence of active work. Restart
       ;; the continuous session and cadence rather than issuing a stale
       ;; reminder immediately on wake. Preserve already recorded totals.
       (set-movebit-scheduler-session-accum-ms! s 0)
       (reset-cycles! s)
       (set-movebit-scheduler-was-away! s (and away #t))]
      [away
       (unless (movebit-scheduler-was-away s)
         ;; The continuous-work session ends as soon as a real away interval
         ;; is detected. Reminder cycles reset when the user returns.
         (set-movebit-scheduler-session-accum-ms! s 0))
       (set-movebit-scheduler-was-away! s #t)]
      [else
       (when (movebit-scheduler-was-away s)
         ;; Back from a real break: restart every cycle instead of dumping a
         ;; stale reminder.
         (set-movebit-scheduler-was-away! s #f)
         (reset-cycles! s)
         (fire-user-returned! s))
       (accumulate! s delta)]) )
  (void))

(define (accumulate! s delta)
  ;; All three cycles are always on (issue #140): per-kind switches were
  ;; config complexity without a real user story — Focus and pause cover
  ;; "not now". Every cycle accumulates ACTIVE time only.
  (set-movebit-scheduler-sit-accum-ms! s (+ (movebit-scheduler-sit-accum-ms s) delta))
  (set-movebit-scheduler-water-accum-ms! s (+ (movebit-scheduler-water-accum-ms s) delta))
  (set-movebit-scheduler-micro-accum-ms! s (+ (movebit-scheduler-micro-accum-ms s) delta))
  (set-movebit-scheduler-session-accum-ms! s (+ (movebit-scheduler-session-accum-ms s) delta))

  (let* ([stats (stats-add-active (movebit-scheduler-stats s) delta)]
         [stats (stats-with-longest stats (movebit-scheduler-session-accum-ms s))])
    (set-movebit-scheduler-stats! s stats))

  (when (>= (movebit-scheduler-sit-accum-ms s) sit-cycle-ms)
    (set-movebit-scheduler-sit-accum-ms! s 0)
    (set-movebit-scheduler-stats! s (stats-count+ (movebit-scheduler-stats s) 'sit))
    (fire-reminder! s 'sit
                    (stats-count (movebit-scheduler-stats s) 'sit)
                    (day-stats-active-ms (movebit-scheduler-stats s))))

  (when (>= (movebit-scheduler-water-accum-ms s) water-cycle-ms)
    (set-movebit-scheduler-water-accum-ms! s 0)
    (set-movebit-scheduler-stats! s (stats-count+ (movebit-scheduler-stats s) 'water))
    (fire-reminder! s 'water
                    (stats-count (movebit-scheduler-stats s) 'water)
                    (day-stats-active-ms (movebit-scheduler-stats s))))

  (when (>= (movebit-scheduler-micro-accum-ms s) micro-cycle-ms)
    (set-movebit-scheduler-micro-accum-ms! s 0)
    (set-movebit-scheduler-stats! s (stats-count+ (movebit-scheduler-stats s) 'micro))
    (fire-reminder! s 'micro
                    (stats-count (movebit-scheduler-stats s) 'micro)
                    (day-stats-active-ms (movebit-scheduler-stats s)))))

;; Silence reminders for the given duration ("pause 1 hour" tray action).
(define (scheduler-pause-for! s duration-ms)
  (define now ((movebit-scheduler-now s)))
  (set-movebit-scheduler-paused-until-ms! s (+ now duration-ms))
  (set-movebit-scheduler-last-tick-ms! s now)
  (set-movebit-scheduler-session-accum-ms! s 0))

(define (scheduler-resume! s)
  (set-movebit-scheduler-paused-until-ms! s #f)
  (set-movebit-scheduler-last-tick-ms! s ((movebit-scheduler-now s)))
  (set-movebit-scheduler-session-accum-ms! s 0))

;; A SELF-REPORTED stand-up (Done on a sit cue) ends the counted continuous
;; session, exactly like going away. Reminder cycles are NOT touched here:
;; they already restarted when the reminder fired, and Done on water or
;; micro claims hydration/eye-rest, not a desk break. This is the user's
;; report, never proof — stats still count fired reminders, not acknowledgments.
(define (scheduler-end-session! s)
  ;; A SELF-REPORTED stand-up (Done on a sit cue) ends the counted continuous
  ;; session, exactly like going away. Reminder cycles are NOT touched here:
  ;; they already restarted when the reminder fired, and Done on water or
  ;; micro claims hydration/eye-rest, not a desk break. This is the user's
  ;; report, never proof — stats still count fired reminders, not acknowledgments.
  (set-movebit-scheduler-session-accum-ms! s 0)
  (set-movebit-scheduler-last-tick-ms! s ((movebit-scheduler-now s))))

;; "Remind me later": NOT a timer delay — push the cycle accumulator to
;; (interval - snooze) so the reminder re-fires after the fixed 10-minute
;; snooze of ACTIVE time. The accumulator may go negative when a snooze
;; exceeds a shorter cycle's interval; accessors clamp it back to zero.
(define (scheduler-snooze! s kind)
  (case kind
    [(sit) (set-movebit-scheduler-sit-accum-ms! s (- sit-cycle-ms snooze-ms))]
    [(water) (set-movebit-scheduler-water-accum-ms! s (- water-cycle-ms snooze-ms))]
    [(micro) (set-movebit-scheduler-micro-accum-ms! s (- micro-cycle-ms snooze-ms))]))

;; Carries a persisted same-day record into a fresh session so a mid-day
;; restart keeps the morning's activity (a fresh session would otherwise flush
;; session-only numbers over the persisted record). Idempotent per day and a
;; no-op once the day has rolled over. `record` may be #f.
(define (scheduler-restore-today! s record)
  (define today (ms->date-key ((movebit-scheduler-now s))))
  (define stats (movebit-scheduler-stats s))
  (when (and record
             (string=? (day-stats-date-key stats) today)
             (not (string=? today (or (movebit-scheduler-restored-for s) ""))))
    (set-movebit-scheduler-restored-for! s today)
    ;; Counters ADD onto the restored morning; longest session takes the
    ;; maximum so a delayed restore cannot erase a newer observed peak.
    (set-movebit-scheduler-stats!
     s
     (day-stats (day-stats-date-key stats)
                (+ (day-stats-active-ms stats)
                   (* (max 0 (day-record-active-minutes record)) minute-ms))
                (max (day-stats-longest-session-ms stats)
                     (* (max 0 (day-record-longest-session-minutes record)) minute-ms))
                (+ (day-stats-sit-reminders stats)
                   (max 0 (day-record-sit-breaks record)))
                (+ (day-stats-water-reminders stats)
                   (max 0 (day-record-water-reminders record)))
                (+ (day-stats-micro-breaks stats)
                   (max 0 (day-record-micro-breaks record)))))))
