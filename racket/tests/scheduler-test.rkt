#lang racket/base

;; Port of MoveBit.Tests/SchedulerTests.cs against the fixed product cadence
;; (issue #140): sit 50 / water 60 / micro 20 active minutes, away 5,
;; snooze 10. Fire times on a fresh timeline: micro 20/40/60/80..., sit
;; 50/100..., water 60/120... — every water fire shares a tick with micro.

(require rackunit
         "harness.rkt"
         "../movebit/history.rkt"
         "../movebit/scheduler.rkt")

;; Sit_reminder_fires_after_active_time_accumulates (micro fires on cadence too)
(let ([h (make-harness)])
  (h-step-minutes! h 40)
  (check-equal? (h-fired-kinds h) '(micro micro))
  (h-step-minutes! h 10)
  (check-equal? (h-fired-kinds h) '(micro micro sit))
  (check-equal? (day-stats-sit-reminders (h-stats h)) 1)
  (check-equal? (h-active-ms h) (* 50 minute-ms)))

;; Water_reminder_fires_on_its_own_cycle (sharing the minute-60 tick with micro)
(let ([h (make-harness)])
  (h-step-minutes! h 55 1)
  (check-equal? (h-fired-kinds h) '(micro micro sit))
  (check-equal? (day-stats-water-reminders (h-stats h)) 0)
  (h-step-minutes! h 5 1)
  (check-equal? (h-fired-kinds h) '(micro micro sit water micro))
  (check-equal? (day-stats-water-reminders (h-stats h)) 1))

;; Away_time_does_not_accumulate_and_return_resets_cycles
(let ([h (make-harness)])
  (h-step-minutes! h 40)
  (check-equal? (h-fired-kinds h) '(micro micro))
  (h-set-idle! h (* 10 60))
  (h-step-minutes! h 20)
  (check-equal? (h-fired-kinds h) '(micro micro))
  (check-equal? (h-active-ms h) (* 40 minute-ms))
  (h-set-idle! h 0)
  (h-step-minutes! h 15)
  ;; cycles restarted at the return: micro fires again 20 active minutes later
  (check-equal? (h-fired-kinds h) '(micro micro))
  (h-step-minutes! h 5)
  (check-equal? (h-fired-kinds h) '(micro micro micro))
  (check-equal? (h-active-ms h) (* 60 minute-ms)))

;; Pause_blocks_reminders_and_counts_only_time_after_exact_expiry
(let ([h (make-harness)])
  (h-step-minutes! h 10)
  (scheduler-pause-for! (h-scheduler h) (* 60 minute-ms))
  (h-step-minutes! h 50)
  (check-equal? (h-fired h) '())
  (check-true (h-paused? h))
  (check-equal? (h-active-ms h) (* 10 minute-ms))
  ;; pause expires 10 minutes into this interval: only final 5 minutes count
  (h-step-minutes! h 15)
  (check-false (h-paused? h))
  (check-equal? (h-active-ms h) (* 15 minute-ms)))

;; A long unobserved interval must not become active merely because the
;; pause deadline is near its end. Restart the cadence after the gap.
(let ([h (make-harness)])
  (h-step-minutes! h 19 1)
  (scheduler-pause-for! (h-scheduler h) (* 60 minute-ms))
  (h-step! h (* 61 minute-ms))
  (check-false (h-paused? h))
  (check-equal? (h-active-ms h) (* 19 minute-ms))
  (check-equal? (h-session-ms h) 0)
  (check-equal? (h-sit-cycle-ms h) 0)
  (check-equal? (h-fired h) '())
  (h-step-minutes! h 19 1)
  (check-equal? (h-fired h) '())
  (h-step-minutes! h 1 1)
  (check-equal? (h-fired-kinds h) '(micro)))

;; A genuinely observed short tick crossing the deadline still counts
;; exactly the active portion after expiry and preserves reminder cadence.
(let ([h (make-harness)])
  (h-step-minutes! h 19 1)
  (scheduler-pause-for! (h-scheduler h) (* 60 minute-ms))
  (h-step-minutes! h 59 1)
  (h-step! h 90000)
  (check-false (h-paused? h))
  (check-equal? (h-active-ms h) (+ (* 19 minute-ms) 30000))
  (check-equal? (h-session-ms h) 30000)
  (check-equal? (h-fired h) '())
  (h-step! h 30000)
  (check-equal? (h-fired-kinds h) '(micro)))

;; Snooze_re_fires_after_the_fixed_delay (10 minutes of active time)
(let ([h (make-harness)])
  (h-step-minutes! h 50)
  (check-equal? (day-stats-sit-reminders (h-stats h)) 1)
  (scheduler-snooze! (h-scheduler h) 'sit)
  ;; Snooze is not a timer delay: the accumulator jumps to interval - snooze
  ;; (50 - 10 = 40), so the sit reminder re-fires after 10 active minutes.
  (check-equal? (h-sit-cycle-ms h) (* 40 minute-ms))
  (h-step-minutes! h 9 1)
  (check-equal? (day-stats-sit-reminders (h-stats h)) 1)
  (h-step-minutes! h 1 1)
  (check-equal? (day-stats-sit-reminders (h-stats h)) 2))

;; Day_rollover_resets_stats
(let ([h (make-harness)])
  (h-advance! h (* 14 60 minute-ms))
  (h-step-minutes! h 55)
  (check-true (> (h-active-ms h) 0))
  (h-step-minutes! h 10)
  (check-equal? (h-active-ms h) (* 10 minute-ms))
  (check-equal? (day-stats-sit-reminders (h-stats h)) 0)
  ;; The first five-minute sample includes the unobserved 14h gap and is
  ;; discarded. The next 60 observed minutes span midnight: cadence persists
  ;; across rollover, so water fires in the new day's statistics.
  (check-equal? (day-stats-water-reminders (h-stats h)) 1))

;; An unobserved suspend gap cannot be counted as active work or trigger
;; a stale reminder. A fresh cadence begins on the next observed tick.
(let ([h (make-harness)])
  (h-step-minutes! h 15)
  (h-step! h (* 3 60 minute-ms))
  (check-equal? (h-active-ms h) (* 15 minute-ms))
  (check-equal? (h-session-ms h) 0)
  (check-equal? (h-sit-cycle-ms h) 0)
  (check-equal? (h-fired h) '())
  (h-step-minutes! h 19 1)
  (check-equal? (h-fired h) '())
  (h-step-minutes! h 1 1)
  (check-equal? (h-fired-kinds h) '(micro))
  (check-equal? (h-active-ms h) (* 35 minute-ms)))

;; Unknown idle status after a long gap is not evidence of active time.
(let ([h (make-harness)])
  (h-set-idle! h #f)
  (h-step! h (+ max-tick-delta-ms 1))
  (check-equal? (h-active-ms h) 0)
  (h-step! h 30000)
  (check-equal? (h-active-ms h) 30000))

;; Null_idle_provider_degrades_to_natural_time
(let ([h (make-harness)])
  (h-set-idle! h #f)
  (h-step-minutes! h 50)
  (check-equal? (h-fired-kinds h) '(micro micro sit)))

;; Micro_break_fires_on_its_own_cycle
(let ([h (make-harness)])
  (h-step-minutes! h 20)
  (check-equal? (h-fired-kinds h) '(micro))
  (check-equal? (day-stats-micro-breaks (h-stats h)) 1))

;; Away_return_resets_micro_cycle_too
(let ([h (make-harness)])
  (h-step-minutes! h 20)
  (h-set-idle! h (* 10 60))
  (h-step-minutes! h 20)
  (h-set-idle! h 0)
  (h-step-minutes! h 15)
  (check-equal? (h-fired-kinds h) '(micro))
  (h-step-minutes! h 5)
  (check-equal? (h-fired-kinds h) '(micro micro)))

;; Day_rollover_archives_the_closing_day_and_resets
(let ([h (make-harness)])
  (h-advance! h (* 14 60 minute-ms))
  (scheduler-tick! (h-scheduler h)) ; unobserved 14h gap contributes nothing
  (h-step-minutes! h 55)
  (h-step-minutes! h 10)
  ;; roll happened on the first step across midnight; the closing day is
  ;; archived BEFORE the reset (day-completed fires first)
  (define archives (h-day-completed h))
  (check-equal? (length archives) 1)
  (check-equal? (day-stats-active-ms (car archives)) (* 55 minute-ms))
  (check-equal? (h-active-ms h) (* 10 minute-ms)))

;; A_self_reported_stand_up_ends_the_continuous_session_but_not_the_cycles
(let ([h (make-harness)])
  (h-step-minutes! h 15)
  (scheduler-end-session! (h-scheduler h))
  (check-equal? (h-session-ms h) 0)
  ;; cycles keep their progress: Done on a cue is a report, not a cycle reset
  (check-equal? (h-sit-cycle-ms h) (* 15 minute-ms))
  (check-equal? (h-fired h) '())
  ;; accumulated active time is untouched: only the session counter resets
  (check-equal? (h-active-ms h) (* 15 minute-ms)))

;; RestoreToday_seeds_persisted_morning_activity_into_a_fresh_session
(let ([h (make-harness)])
  (scheduler-restore-today! (h-scheduler h) (day-record 120 2 3 4 55 (hasheq)))
  (check-equal? (h-active-ms h) (* 120 minute-ms))
  (check-equal? (h-longest-ms h) (* 55 minute-ms))
  (check-equal? (day-stats-sit-reminders (h-stats h)) 2)
  (check-equal? (day-stats-water-reminders (h-stats h)) 3)
  (check-equal? (day-stats-micro-breaks (h-stats h)) 4)
  ;; The new session accumulates on top of the restored morning.
  (h-step-minutes! h 10)
  (check-equal? (h-active-ms h) (* 130 minute-ms)))

;; RestoreToday_is_idempotent_per_day
(let ([h (make-harness)])
  (scheduler-restore-today! (h-scheduler h) (day-record 120 2 3 4 55 (hasheq)))
  (scheduler-restore-today! (h-scheduler h) (day-record 120 2 3 4 55 (hasheq)))
  (check-equal? (h-active-ms h) (* 120 minute-ms))
  (check-equal? (day-stats-sit-reminders (h-stats h)) 2))

;; A delayed same-day restore must never erase an already observed peak.
(let ([h (make-harness)])
  (h-step-minutes! h 15)
  (scheduler-restore-today! (h-scheduler h) (day-record 30 0 0 0 10 (hasheq)))
  (check-equal? (h-active-ms h) (* 45 minute-ms))
  (check-equal? (h-longest-ms h) (* 15 minute-ms))
  (check-equal? (h-session-ms h) (* 15 minute-ms)))

;; System inactivity is independent of pause, including short sleep or lock
;; intervals that the observation-gap heuristic cannot detect.
(let ([h (make-harness)])
  (define s (h-scheduler h))
  (h-step-minutes! h 15)
  (scheduler-set-system-inactive! s #t)
  (h-step-minutes! h 3 1)
  (check-true (scheduler-system-inactive? s))
  (check-equal? (h-active-ms h) (* 15 minute-ms))
  (check-equal? (h-session-ms h) 0)
  (scheduler-set-system-inactive! s #f)
  (h-step-minutes! h 10)
  (scheduler-set-system-inactive! s #f) ; duplicate wake must not reset cadence
  (h-step-minutes! h 10)
  (check-equal? (h-fired-kinds h) '(micro))
  (check-equal? (h-active-ms h) (* 35 minute-ms)))

(let ([h (make-harness)])
  (define s (h-scheduler h))
  (scheduler-pause-for! s (* 60 minute-ms))
  (scheduler-set-system-inactive! s #t)
  (h-step-minutes! h 5)
  (scheduler-set-system-inactive! s #f)
  (check-true (h-paused? h))
  (h-step-minutes! h 55)
  (check-false (h-paused? h))
  (check-equal? (h-active-ms h) 0))

(let ([h (make-harness)])
  (define s (h-scheduler h))
  (scheduler-pause-for! s (* 60 minute-ms))
  (scheduler-set-system-inactive! s #t)
  (h-step-minutes! h 65)
  (check-false (h-paused? h))
  (check-equal? (h-active-ms h) 0)
  (scheduler-set-system-inactive! s #f)
  (h-step! h 30000)
  (check-equal? (h-active-ms h) 30000))
