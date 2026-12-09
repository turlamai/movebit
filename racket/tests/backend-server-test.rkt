#lang racket/base

;; Server-level test over a REAL RVT1 server (same shape as the rivet
;; taskboard example). It proves the Rivet threading model claim the backend
;; depends on: `current-event-emitter` lives on the server reader thread, so a
;; module-top-level thread has NO emitter — but the tick thread started inside
;; the `init` RPC inherits it and its events reach the client. Also exercises
;; the v1 cue lifecycle over the wire: health-cue events, cue-displayed,
;; acknowledge/snooze/dismiss, quiet mode, set-config, get-history, autostart.
;;
;; The virtual clock advances 60 s of work time per `now` read, so one 0.05 s
;; tick accumulates one active minute and a 5-minute water cycle fires after
;; ~5 ticks — no real waiting.

(require db
         "../movebit/storage.rkt"
         rackunit
         racket/async-channel
         racket/bool
         racket/file
         racket/runtime-path
         racket/port
         racket/string
         rivet/backend
         rivet/protocol
         json
         "../../app/backend.rkt"
         "../movebit/config.rkt"
         "../movebit/idle.rkt"
         "../movebit/timeutil.rkt")

;; --- temp data dir with a fast, v1-schema config ----------------------------

(define tmp-dir (make-temporary-file "movebit-server-test-~a" 'directory))
;; Keep the device-id bootstrap out of the developer's real appdata.
(putenv "MOVEBIT_BOOTSTRAP_DIR" (path->string tmp-dir))
(check-true (save-config tmp-dir (struct-copy reminder-config (default-config)
                                          [auto-check-updates #f])))

;; --- virtual clock: +60 s of active time per read ---------------------------

(define clock (box (local-ymd->ms 2026 1 1 9 0 0)))
(define (virtual-now-ms)
  (define v (+ (unbox clock) 60000))
  (set-box! clock v)
  v)

;; --- start the server under the injected seams ------------------------------

(define-values (server-in client-out) (make-pipe))
(define-values (client-in server-out) (make-pipe))

(define server-thread
  (parameterize ([current-data-dir tmp-dir]
                 [current-now-ms virtual-now-ms]
                 [current-idle-provider
                  (lambda () (make-constant-idle-provider 0))] ; always active
                 [current-tick-interval-seconds 0.05])
    (thread (lambda () (serve server-in server-out)))))

(define hello (read-frame client-in))
(check-equal? (frame-type hello) message:hello)

;; frame pump with deadlines so a regression fails instead of hanging
(define frames (make-async-channel 1024))
(define reader-thread
  (thread (lambda ()
            (let loop ()
              (define f (read-frame client-in))
              (unless (eof-object? f)
                (async-channel-put frames f)
                (loop))))))

(define (next-frame [timeout 10.0])
  (define f (sync/timeout timeout frames))
  (unless f (error 'server-test "timed out waiting for a frame"))
  f)

(define next-id 1)

(define (send-request name . args)
  (define id next-id)
  (set! next-id (add1 next-id))
  (write-frame (frame message:request id (encode-value (cons name args)))
               client-out)
  id)

;; Call an RPC; returns (values result events-seen-while-waiting).
(define (call name . args)
  (define id (apply send-request name args))
  (let loop ([events '()])
    (define f (next-frame))
    (cond
      [(= (frame-type f) message:event)
       (loop (cons (decode-value (frame-payload f)) events))]
      [(= (frame-id f) id)
       (check-equal? (frame-type f) message:response)
       (values (decode-value (frame-payload f)) (reverse events))]
      [else (loop events)])))

;; Wait for the next event with the given name, skipping everything else.
(define (wait-for-event name [timeout 10.0])
  (let loop ()
    (define f (next-frame timeout))
    (define payload (decode-value (frame-payload f)))
    (if (and (= (frame-type f) message:event)
             (string=? (car payload) name))
        payload
        (loop))))

(define (get-state name)
  (define-values (v _) (call "$state/get" name))
  v)

;; The virtual clock advances 60 s per read, so cue timing depends on how
;; many `now` reads an RPC consumed — under load the first cues fire DURING
;; initialize and are drained as response companions. Assertions therefore
;; pin the CONTRACT (shape, kinds, lifecycle), never arrival order or ids.
(define (wait-for-health-cue [timeout 30.0])
  (define f (wait-for-event "health-cue" timeout))
  (list-ref f 1))

;; Persistent invitations supersede-merge (issue #140): a cue's kinds are
;; a priority-ordered union that snowballs until answered, so matching is
;; by MEMBERSHIP, never exact kind-list equality.
(define (health-cue-kind? cue kind)
  (and (member kind (list-ref cue 1)) #t))

(define (pending-ids)
  (for/list ([c (in-list (get-state "pending-cues"))])
    (list-ref c 0)))

;; --- 1. init starts the lazy tick thread -----------------------------------

(define-values (init-result init-events) (call "initialize"))
(check-true (void? init-result))

;; HealthCue wire layout: (id kinds action delivery animated due-at-ms
;; expires-at-ms). The FIRST cue to arrive must be a well-formed
;; character-delivered health cue; expires-at-ms is the day-scale ledger
;; bookkeeping bound (issue #140: invitations are persistent, hosts never
;; dismiss on it).
(define first-cue (wait-for-health-cue))
(check-true (exact-positive-integer? (list-ref first-cue 0)))
(check-true (pair? (list-ref first-cue 1)))
;; kinds = a priority-ordered subset of sit/water/micro (single kinds are
;; the norm; under load two due kinds can share one merged tick cue).
(check-equal? (list-ref first-cue 1)
              (filter (lambda (k)
                        (member k (list "sit" "water" "micro")))
                      (list-ref first-cue 1)))
(check-equal? (list-ref first-cue 3) "character")
(check-true (list-ref first-cue 4))
(check-true (= (list-ref first-cue 6)
               (+ (list-ref first-cue 5) (* 24 60 60 1000))))

;; Collect cues until BOTH kinds have been seen (bounded by the event
;; timeout; the kinds union snowballs until answered — fine).
(define seen (list first-cue))
(define water-cue
  (or (findf (lambda (c) (health-cue-kind? c "water")) (reverse seen))
      (let loop ([tries 0])
        (cond [(> tries 200) #f]
              [else
               (define c (wait-for-health-cue))
               (set! seen (cons c seen))
               (if (health-cue-kind? c "water")
                   c
                   (loop (add1 tries)))]))))
(define sit-cue
  (or (findf (lambda (c) (health-cue-kind? c "sit")) (reverse seen))
      (let loop ([tries 0])
        (cond [(> tries 200) #f]
              [else
               (define c (wait-for-health-cue))
               (set! seen (cons c seen))
               (if (health-cue-kind? c "sit")
                   c
                   (loop (add1 tries)))]))))
(check-true (pair? water-cue) "a cue containing water must arrive")
(check-true (pair? sit-cue) "a cue containing sit must arrive")
(define wc water-cue)
(define sc sit-cue)

;; The pending-cues state reconciles a reconnecting host: invitations are
;; persistent now, so at least one must still be open (or already settled
;; by an action under load).
(check-true (>= (length (get-state "pending-cues")) 1))

;; --- 2. the lifecycle over the wire -----------------------------------------

;; Host reports the sit cue visible, then the user acknowledges it (Done).
;; The Done carries the milestone signal: cue-acknowledged(sit, 1).
;; (Persistent invitations supersede-merge, so act on the CURRENTLY open
;; cue containing sit from the reconciliation state, not a stale reference.)
(define-values (disp-result disp-ev) (call "cue-displayed" (list-ref sc 0)))
(check-true (void? disp-result))
(define sc-open
  (for/first ([c (in-list (get-state "pending-cues"))]
              #:when (member "sit" (list-ref c 1)))
    c))
(check-true (pair? sc-open) "an open cue containing sit must exist")
(define-values (ack-result ack-ev) (call "acknowledge-cue" (list-ref sc-open 0)))
(check-true (void? ack-result))
(define ack-event
  (for/first ([e (in-list ack-ev)] #:when (string=? (car e) "cue-acknowledged"))
    e))
(check-true (pair? ack-event) "acknowledging a sit cue fires cue-acknowledged")
(check-equal? (list-ref (list-ref ack-event 1) 0) "sit")
(check-equal? (list-ref (list-ref ack-event 1) 1) 1)
;; today's state counts FIRED reminders — a click is never a completion
(define today-after-ack (get-state "today"))
(check-true (>= (list-ref today-after-ack 2) 1))
(check-true (>= (list-ref today-after-ack 1) 10))

;; Hide (dismiss) the next cue containing water without claiming completion:
;; it arrives as a health-cue event (persistent invitations supersede-merge,
;; so wait for the event rather than racing the reconciliation state).
(define wa-first
  (let loop ([tries 0])
    (define c (wait-for-health-cue))
    (if (health-cue-kind? c "water")
        c
        (loop (add1 tries)))))
(define-values (dismiss-result dismiss-ev) (call "dismiss-cue" (list-ref wa-first 0)))
(check-true (void? dismiss-result))
(check-false (member (list-ref wa-first 0) (pending-ids)))

;; The dismissed water reminder is not lost: it re-fires on its normal full
;; interval and a fresh cue arrives with a HIGHER id.
(define water-again-id (list-ref wa-first 0))
(let loop ([tries 0])
  (when (< tries 200)
    (define c (wait-for-health-cue))
    (set! seen (cons c seen))
    (unless (and (health-cue-kind? c "water")
                 (> (list-ref c 0) water-again-id))
      (loop (add1 tries)))))
(define wa
  (for/first ([c (in-list seen)]
              #:when (and (health-cue-kind? c "water")
                          (> (list-ref c 0) water-again-id)))
    c))
(check-true (pair? wa) "the dismissed water reminder re-fires on schedule")

;; Later (snooze) defers by ACTIVE time: accumulator = interval - snooze.
(define wa-id (if (pair? wa) (list-ref wa 0) (list-ref (car (reverse seen)) 0)))
(define-values (snooze-result snooze-ev) (call "snooze-cue" wa-id))
(check-true (void? snooze-result))
(define loops-wire (get-state "loops"))
(define water-loop
  (findf (lambda (l) (string=? (list-ref l 0) "water")) loops-wire))
(check-true (pair? water-loop))
;; Later defers by ACTIVE time: the due point lands snooze minutes after
;; now, i.e. accumulated + due-in == the interval with due-in <= snooze.
;; Under load extra tick rounds advance the accumulator, so pin the
;; RELATION, never the exact machine-dependent numbers.
(check-equal? (+ (list-ref water-loop 2) (list-ref water-loop 1)) 60)
(check-true (<= (list-ref water-loop 1) 10))
(check-false (member wa-id (pending-ids)))

;; --- 3. quiet mode queues, and exits with a bounded summary -----------------

(define-values (quiet-on-result qon-ev) (call "set-quiet" #t))
(check-true (void? quiet-on-result))
;; While quiet, due reminders QUEUE instead of firing events: wait for at
;; least one queued entry (both cycles may eventually land; one suffices
;; to prove the contract).
(let poll ([tries 0])
  (when (and (< tries 200) (zero? (length (get-state "pending-cues"))))
    (sleep 0.05)
    (poll (add1 tries))))
(check-true (>= (length (get-state "pending-cues")) 1))
;; bounded drain of everything already on the wire: no health-cue event may
;; have fired while quiet (state frames keep flowing and are skipped)
(check-false
 (let drain ()
   (define f (async-channel-try-get frames))
   (and f
        (or (and (= (frame-type f) message:event)
                 (string=? (car (decode-value (frame-payload f))) "health-cue"))
            (drain))))
 "no health-cue event may fire while quiet")

;; Leaving quiet emits ONE summary cue carrying the queued kinds. Under
;; load a concurrently due cue may mix into the same event stream, so take
;; the first health-cue event from the response companions or, failing
;; that, the next one on the wire.
(define-values (quiet-off-result qoff-ev) (call "set-quiet" #f))
(check-true (void? quiet-off-result))
(define quiet-summary
  (or (for/first ([e (in-list qoff-ev)]
                  #:when (string=? (car e) "health-cue"))
        e)
      (wait-for-event "health-cue")))
(define qs (list-ref quiet-summary 1))
;; The summary carries a priority-ordered union of the queued kinds —
;; under load either or both of sit/water may have queued.
(check-true (pair? (list-ref qs 1)))
(check-not-false
 (andmap (lambda (k) (member k (list "sit" "water" "micro"))) (list-ref qs 1)))
  (check-true (>= (length (get-state "pending-cues")) 1))

;; --- 3b. partial acknowledgement over the wire (只做了一部分) -----------------
;; While quiet holds the open set stable, settle ONE kind of the summary cue:
;; the residual kinds stay pending under the same id; an empty selection is a
;; no-op (零选择不提交). The full lifecycle matrix lives in the orchestrator
;; tests; the wire contract here is shape + residual persistence.
(define-values (_quiet-hold-result _quiet-hold-ev) (call "set-quiet" #t))
(check-true (void? _quiet-hold-result))
(define partial-cue
  (for/first ([c (in-list (get-state "pending-cues"))]
              #:when (= (list-ref c 0) (list-ref qs 0)))
    c))
(check-true (pair? partial-cue) "the quiet summary must still be open")
(define summary-kinds (list-ref partial-cue 1))
(when (>= (length summary-kinds) 2)
  (define-values (pk-result _pk-ev)
    (call "acknowledge-cue-kinds" (list-ref qs 0) (list (car summary-kinds))))
  (check-true (void? pk-result))
  (define residual
    (for/first ([c (in-list (get-state "pending-cues"))]
                #:when (= (list-ref c 0) (list-ref qs 0)))
      c))
  (check-true (pair? residual) "a partially acknowledged cue stays open")
  (check-equal? (list-ref residual 1) (cdr summary-kinds)))
;; zero selection: void, and nothing settles
(define-values (zero-result _zero-ev)
  (call "acknowledge-cue-kinds" (list-ref qs 0) '()))
(check-true (void? zero-result))
(define still-open
  (for/first ([c (in-list (get-state "pending-cues"))]
              #:when (= (list-ref c 0) (list-ref qs 0)))
    c))
(check-true (pair? still-open) "zero selection leaves the cue untouched")
;; Confirmed acknowledgements report the actual newly settled kinds. Hold
;; Focus so accelerated test ticks cannot supersede the open id.
(define confirmed-id (list-ref still-open 0))
(define confirmed-kinds (list-ref still-open 1))
(define chosen-kind (car confirmed-kinds))
(define-values (empty-confirmed _empty-confirmed-ev)
  (call "acknowledge-cue-confirmed" confirmed-id '()))
(check-equal? empty-confirmed '())
(define-values (unknown-confirmed _unknown-confirmed-ev)
  (call "acknowledge-cue-confirmed" -1 (list chosen-kind)))
(check-equal? unknown-confirmed '())
(define-values (one-confirmed _one-confirmed-ev)
  (call "acknowledge-cue-confirmed" confirmed-id (list chosen-kind chosen-kind)))
(check-equal? one-confirmed (list chosen-kind))
(define-values (duplicate-confirmed duplicate-confirmed-ev)
  (call "acknowledge-cue-confirmed" confirmed-id (list chosen-kind)))
(check-equal? duplicate-confirmed '())
(check-false (ormap (lambda (e) (equal? (car e) "cue-acknowledged"))
                    duplicate-confirmed-ev))
(define confirmed-residual
  (for/first ([c (in-list (get-state "pending-cues"))]
              #:when (= (list-ref c 0) confirmed-id))
    c))
(if (null? (cdr confirmed-kinds))
    (check-false confirmed-residual)
    (begin
      (check-true (pair? confirmed-residual))
      (check-equal? (list-ref confirmed-residual 1) (cdr confirmed-kinds))))

;; Request a valid but absent kind, and mix the old and new RPCs. Neither
;; may consume a residual kind that the user did not select.
(define-values (legacy-repeat _legacy-repeat-ev)
  (call "acknowledge-cue-kinds" confirmed-id (list chosen-kind)))
(check-true (void? legacy-repeat))
(define after-legacy-repeat
  (for/first ([c (in-list (get-state "pending-cues"))]
              #:when (= (list-ref c 0) confirmed-id))
    c))
(check-equal? after-legacy-repeat confirmed-residual)

;; Confirm every remaining kind (including a repeated already-settled kind).
;; The reply contains exactly the remaining kinds, in ledger order, not a
;; copy of the request. The next replay has no new settlement to report.
(define-values (final-confirmed _final-confirmed-ev)
  (call "acknowledge-cue-confirmed" confirmed-id
        (reverse confirmed-kinds)))
(check-equal? final-confirmed (cdr confirmed-kinds))
(check-false (member confirmed-id (pending-ids)))
(define-values (final-replay _final-replay-ev)
  (call "acknowledge-cue-confirmed" confirmed-id confirmed-kinds))
(check-equal? final-replay '())
(define-values (legacy-after-done _legacy-after-done-ev)
  (call "acknowledge-cue" confirmed-id))
(check-true (void? legacy-after-done))
(check-false (member confirmed-id (pending-ids)))
(define-values (_quiet-release-result _quiet-release-ev) (call "set-quiet" #f))
(check-true (void? _quiet-release-result))

;; --- 4. set-config clamps + announces ---------------------------------------

(define-values (cfg-result cfg-events)
  (call "set-config"
        (list #t #f #f "klingon" #f -5 9999 5000 -7)))
(check-true (void? cfg-result))
(define config-event
  (for/first ([e (in-list cfg-events)] #:when (string=? (car e) "config-changed"))
    e))
(check-true (pair? config-event))
(define saved-config (list-ref config-event 1))
(check-true (list-ref saved-config 0))             ; sound preserved
(check-equal? (list-ref saved-config 3) "auto")    ; language normalized
(check-equal? (list-ref saved-config 5) 0)         ; quiet start clamped
(check-equal? (list-ref saved-config 6) 1439)      ; quiet end clamped
(check-equal? (list-ref saved-config 7) 1000)      ; free-x clamped
(check-equal? (list-ref saved-config 8) -1)        ; free-y -> default corner
;; the published config state carries the same slim shape
(define cfg-state (get-state "active-config"))
(check-equal? (list-ref cfg-state 3) "auto")

;; Quiet hours (#87) pause the live scheduler on the next config write and
;; resume when the user turns them off — the setting must not wait for a
;; restart or for the original window boundary.
(define-values (quiet-hours-on-result _quiet-on-ev)
  (call "set-config"
        (list #t #t #f "en" #t 0 1380 -1 -1)))
(check-true (void? quiet-hours-on-result))
(define quiet-paused (get-state "paused"))
(check-true (list-ref quiet-paused 0))
(define-values (quiet-hours-off-result _quiet-off-ev)
  (call "set-config"
        (list #t #t #f "en" #f 0 1380 -1 -1)))
(check-true (void? quiet-hours-off-result))
(define quiet-resumed (get-state "paused"))
(check-false (list-ref quiet-resumed 0))

;; --- 5. get-history zero-fills gaps -----------------------------------------


;; Let the periodic ~10-tick stats flush fire (ticks run every 50 ms).
(sleep 1.0)

(define-values (history-wire hist-ev) (call "get-history" 7))
(check-equal? (length history-wire) 7)
(check-true (>= (list-ref (list-ref history-wire 6) 1) 10)) ; today active-mins
(check-true (zero? (list-ref (list-ref history-wire 0) 1))) ; oldest is a hole

;; --- 6. autostart persists through the sandboxed home -----------------------
;; Autostart is domain-owned now (port of AutoStart.cs), so the round-trip
;; writes a real file — point MOVEBIT_AUTOSTART_HOME at a sandbox for the
;; section, whatever thread the RPC handler runs on.

(define autostart-sandbox
  (make-temporary-file "movebit-server-autostart-~a" 'directory))
(define old-autostart-home (getenv "MOVEBIT_AUTOSTART_HOME"))
(putenv "MOVEBIT_AUTOSTART_HOME" (path->string autostart-sandbox))

(define-values (autostart-before asb-ev) (call "get-autostart"))
(check-false autostart-before)
(define-values (set-autostart-result as-set-ev) (call "set-autostart" #t))
(check-true (void? set-autostart-result))
(define-values (autostart-after asa-ev) (call "get-autostart"))
(check-true autostart-after)
(case (system-type)
  [(macosx)
   (check-true
    (file-exists?
     (build-path autostart-sandbox "Library" "LaunchAgents"
                 "com.turlamai.movebit.plist")))])
(define-values (unset-autostart-result asunset-ev) (call "set-autostart" #f))
(check-true (void? unset-autostart-result))
(define-values (autostart-off asoff-ev) (call "get-autostart"))
(check-false autostart-off)

(if old-autostart-home
    (putenv "MOVEBIT_AUTOSTART_HOME" old-autostart-home)
    (putenv "MOVEBIT_AUTOSTART_HOME" ""))
(delete-directory/files autostart-sandbox #:must-exist? #f)

;; --- 7. diagnostics + flush-now touch real behavior -------------------------

(define-values (diag diag-ev) (call "get-diagnostics"))
(check-true (string-contains? diag "movebit"))
(check-true (string-contains? diag "idle-provider: constant"))
;; The version line rides the repo single source (effective-version:
;; rivet-app-info in packaged builds, the update parameter headless) — a
;; semver, never a stale hand-written epoch like "1.4.0-rivet.1".
(check-true (regexp-match? #px"movebit [0-9]+\\.[0-9]+\\.[0-9]+" diag))
(check-false (string-contains? diag "1.4.0"))

(define-values (flush-result flush-ev) (call "flush-now"))
(check-true (void? flush-result))
;; Flush and settings persist in the same real local SQLite database.
(call-with-store tmp-dir (lambda (db)
  (check-true (positive? (query-value db "SELECT count(*) FROM records")))
  (check-equal? (query-value db "PRAGMA integrity_check") "ok")))
(check-false (file-exists? (build-path tmp-dir "config.json")))
(check-false (file-exists? (build-path tmp-dir "history.json")))
(define persisted-config (config->jsexpr (load-config tmp-dir)))
(check-equal? (hash-ref persisted-config 'SchemaVersion) config-schema-version)
(check-equal? (hash-ref persisted-config 'Language) "en")
(check-false (hash-has-key? persisted-config 'ForceBreakEnabled))

;; Optional record sync is configured independently of the local DB.
(define-values (sync-before sync-before-events) (call "get-sync-dir"))
(check-equal? sync-before "")
(define exchange-dir (path->string (build-path tmp-dir "exchange")))
(define-values (sync-set sync-set-events) (call "set-sync-dir" exchange-dir))
(check-true (void? sync-set))
(define-values (sync-after sync-after-events) (call "get-sync-dir"))
(check-equal? sync-after exchange-dir)
(define-values (local-after local-after-events) (call "get-data-dir"))
(check-equal? local-after (path->string tmp-dir))
(check-false (file-exists? (build-path exchange-dir "movebit.sqlite3")))

;; --- diagnostics: JSONL into the data dir --------------------------------------
;;
;; The sink is the Windows console-avoidance contract: diagnostics append as
;; JSONL to <data-dir>/diagnostics.log, never stderr, so a bug report can
;; carry real backend records alongside the copyable failure text.

(let ([log (build-path tmp-dir "diagnostics.log")])
  (when (file-exists? log) (delete-file log))
  (parameterize ([current-data-dir tmp-dir])
    (movebit-diagnostic-sink (hasheq 'event "server-test" 'message "first"))
    (movebit-diagnostic-sink (hasheq 'event "server-test" 'message "second")))
  (define lines
    (call-with-input-file log
      (lambda (in)
        (for/list ([l (in-lines in)] #:unless (string=? l "")) l))))
  (check-equal? (length lines) 2 "each sink call appends exactly one line")
  (for ([l (in-list lines)])
    (define doc (with-input-from-string l read-json))
    (check-equal? (hash-ref doc 'event) "server-test")
    (check-true (string? (hash-ref doc 'ts)) "every record carries a timestamp")))

;; --- shutdown ----------------------------------------------------------------

(write-frame (frame message:shutdown 0 #"") client-out)
(thread-wait server-thread)

(delete-directory/files tmp-dir)
