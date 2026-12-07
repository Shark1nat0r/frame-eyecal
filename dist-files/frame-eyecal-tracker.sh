#!/bin/bash
# Usage: frame-eyecal-tracker.sh {start|stop|restart|status|watch}
#   start    swap in custom tracker (SteamVR must be running)
#   stop     restore Valve's tracker
#   restart  reload custom tracker shim
#   status   print active tracker and service state
#   watch    service loop: keep custom tracker and recenter overlay running
set -u
LIB=$HOME/.local/lib/frame-eyecal
DATA=$HOME/.local/share/frame-eyecal
RUNTIME=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
RUN=$RUNTIME/frame-eyecal-tracker
CONF=$DATA/custom/active.conf
SHIM=$LIB/frame_eyecal_shim.so
BIN=/opt/steamvr/tools/eyetracking/bin/linuxarm64
SCRIPT=/opt/steamvr/bin/linuxarm64/start_eyetracking.sh

LOG_OUT=/dev/null
[ "${FRAME_EYECAL_TRACKER_LOG:-0}" = 1 ] && LOG_OUT=$DATA/tracker.log

# Every check looks at all eyetracking processes: SteamVR can start its own next to ours.
pids() { pgrep -x eyetracking; }
count() { pids | wc -l; }
# Sets START to the process's start time (field 22 of /proc/<pid>/stat, clock ticks); false if it is gone.
proc_start() {
    local s
    [ -n "$1" ] && read -r s 2>/dev/null </proc/"$1"/stat || return 1
    s=${s##*) } # comm may contain spaces; the fields after it start at 3
    read -r -a s <<<"$s"
    START=${s[19]}
}
# Reads LD_PRELOAD from NUL-separated environ file $1 into PRELOAD; false if the file cannot be read or is empty.
env_preload() {
    local kv seen=0
    PRELOAD=""
    [ -r "$1" ] || return 1
    while IFS= read -r -d '' kv || [ -n "$kv" ]; do
        seen=1
        if [[ $kv == LD_PRELOAD=* ]]; then
            PRELOAD=${kv#LD_PRELOAD=}
            return 0
        fi
    done <"$1" 2>/dev/null
    [ "$seen" = 1 ]
}
# Splits LD_PRELOAD value $1 into non-empty tokens in PRELOAD_LIBS (ld.so splits on ':' and whitespace).
split_preload() {
    local val=${1//:/ }
    PRELOAD_LIBS=()
    IFS=$' \t\n\r' read -r -d '' -a PRELOAD_LIBS <<<"$val" || true
}
# True if $1 equals any of the remaining arguments.
in_list() {
    local needle=$1 item
    shift
    for item in "$@"; do [ "$item" = "$needle" ] && return 0; done
    return 1
}
# Sets FOREIGN_LIBS to comma-separated basenames of LD_PRELOAD entries in $1 not in $2 (if $2 cannot be read, every
# entry in $1 counts as foreign and FOREIGN_UNCERTAIN=1).
foreign_preloads() {
    FOREIGN_LIBS=""
    FOREIGN_UNCERTAIN=0
    env_preload "$1" || return 0
    split_preload "$PRELOAD"
    local et=("${PRELOAD_LIBS[@]}") vr=()
    [ "${#et[@]}" -gt 0 ] || return 0
    if [ -n "${2:-}" ] && env_preload "$2"; then
        split_preload "$PRELOAD"
        vr=("${PRELOAD_LIBS[@]}")
    else
        FOREIGN_UNCERTAIN=1
    fi
    local names=() lib name
    for lib in "${et[@]}"; do
        in_list "$lib" "${vr[@]}" && continue
        name=$lib
        while [[ $name == */ ]]; do name=${name%/}; done
        name=${name##*/}
        [ -n "$name" ] || name=$lib
        in_list "$name" "${names[@]}" && continue
        names+=("$name")
        FOREIGN_LIBS="${FOREIGN_LIBS:+$FOREIGN_LIBS, }$name"
    done
}
# Sets KIND to ours, foreign (another tool's LD_PRELOAD not shared with vrserver: leave it alone), elsewhere (Valve's
# tracker from a SteamVR outside /opt/steamvr, a build this app never checked: leave it alone) or stock; sets KIND_LIB
# to the foreign library basename(s); false if the process is gone.
# Cached by pid and start time: what a process preloads is fixed when it starts, and reading maps takes the
# tracker's mmap lock.
declare -A KINDS=()
declare -A KIND_LIBS=()
kind() {
    proc_start "$1" || return 1
    local key=$1:$START vr_pid vr_env=""
    KIND=${KINDS[$key]:-}
    if [ -n "$KIND" ]; then
        KIND_LIB=${KIND_LIBS[$key]:-}
        return 0
    fi
    KIND=stock
    KIND_LIB=""
    FOREIGN_UNCERTAIN=0
    if grep -q frame_eyecal_shim /proc/"$1"/maps 2>/dev/null; then
        KIND=ours
    else
        if env_preload /proc/"$1"/environ && [ -n "$PRELOAD" ]; then
            vr_pid=$(pgrep -x vrserver | head -n 1)
            [ -n "$vr_pid" ] && vr_env=/proc/$vr_pid/environ
            foreign_preloads /proc/"$1"/environ "$vr_env"
            if [ -n "$FOREIGN_LIBS" ]; then
                KIND=foreign
                KIND_LIB=$FOREIGN_LIBS
            fi
        fi
        # -ef compares device and inode without a fork; an unreadable exe also counts as elsewhere
        [ "$KIND" = stock ] && ! [ /proc/"$1"/exe -ef "$BIN/eyetracking" ] && KIND=elsewhere
    fi
    proc_start "$1" || return 1 # gone while reading: its files were empty
    if [ "$FOREIGN_UNCERTAIN" = 0 ]; then
        [ "${#KINDS[@]}" -lt 64 ] || {
            KINDS=()
            KIND_LIBS=()
        }
        KINDS[$key]=$KIND
        KIND_LIBS[$key]=$KIND_LIB
    fi
}
ours() { [ -n "${1:-}" ] && kind "$1" && [ "$KIND" = ours ]; }
foreign() { [ -n "${1:-}" ] && kind "$1" && [ "$KIND" = foreign ]; }
elsewhere() { [ -n "${1:-}" ] && kind "$1" && [ "$KIND" = elsewhere ]; }
any() { # any eyetracking process passes check $1
    local q
    for q in $(pids); do "$1" "$q" && return 0; done
    return 1
}
# Seconds since the process started, in AGE (to about 1 s). Measured against this shell's own start, on the same
# clock: /proc/uptime can be namespaced.
proc_age() {
    proc_start "$1" || return 1
    AGE=$((SECONDS - (START - SELF_START) / HZ))
}
HZ=$(getconf CLK_TCK 2>/dev/null || echo 100)
proc_start $$ && SELF_START=$START
save_to() { cat >"$1.new" && mv -f "$1.new" "$1"; } # stdin to file $1, replaced whole
load_env() {
    while IFS= read -r -d '' kv; do export "${kv?}"; done <"$RUN/environ"
}
# Saved from Valve's tracker in this SteamVR session: environ is enough to start Valve's tracker again.
stock_session() {
    [ -f "$RUN/environ" ] && [ "$(cat "$RUN/vrserver" 2>/dev/null)" = "$(pgrep -x vrserver | head -n 1)" ]
}
# Versions before the NUL-separated cmdline saved the arguments space-joined in args (no argv[0]). Convert, split
# on whitespace as those versions did, so an update while the custom tracker runs can start it again.
migrate_args() {
    [ -f "$RUN/args" ] || return 1
    local words
    read -r -a words <"$RUN/args"
    printf '%s\0' "$BIN/eyetracking" "${words[@]}" | save_to "$RUN/cmdline" && rm -f "$RUN/args"
}
# Also has the arguments needed to start ours.
same_session() {
    stock_session && { [ -f "$RUN/cmdline" ] || migrate_args; }
}
build_ok() { "$LIB/frame-eyecal" --tracker-check >/dev/null 2>&1; }
sync_rate() { "$LIB/frame-eyecal" --sync-rate >/dev/null 2>&1; }
bin_stamp() {
    printf '%s|%s\n' \
        "$(stat -L -c '%d:%i:%s:%Y' "$BIN/eyetracking" 2>/dev/null || echo missing)" \
        "$(stat -L -c '%d:%i:%s:%Y' "$LIB/frame-eyecal" 2>/dev/null || echo missing)"
}
log() { [ "$LOG_OUT" = /dev/null ] || printf '%(%F %T)T %s\n' -1 "$*" >>"$LOG_OUT"; }
run_detached() { # separate systemd scope so stopping frame-eyecal.service never kills the tracker
    if [ -x /usr/bin/systemd-run ] && [ -S "$RUNTIME/bus" ]; then
        /usr/bin/systemd-run --user --scope --quiet -- "$@"
    else
        "$@"
    fi
}
spawn_stock() { # needs the environment saved by do_start in this SteamVR session
    run_detached /bin/bash "$0" _spawn_stock
    sleep 2
}

do_start() {
    build_ok || {
        echo "This SteamVR version is not supported yet. Standard tracker stays active."
        return 1
    }
    [ -f "$SHIM" ] || {
        echo "Custom tracker file is missing. Try reinstalling Frame-EyeCal."
        return 1
    }
    if any ours; then
        [ "$(count)" = 1 ] && {
            echo "custom tracker already running"
            return 0
        }
        # Another tracker runs next to ours: stop ours and swap again, or leave a foreign one alone below.
        stop_ours || {
            echo "The custom tracker did not stop. Restart SteamVR."
            return 1
        }
    fi
    any foreign && {
        echo "Another app's eye tracker is running${KIND_LIB:+ ($KIND_LIB)}. Leaving it alone."
        return 1
    }
    any elsewhere && {
        echo "SteamVR runs from another folder. Standard tracker stays active."
        return 1
    }
    pgrep -x vrserver >/dev/null || {
        echo "SteamVR is not running."
        return 1
    }
    mkdir -p "$RUN" && chmod 700 "$RUN"
    local p
    p=$(pids | head -n 1)
    if [ -n "$p" ]; then
        save_to "$RUN/environ" </proc/"$p"/environ || return 1
        # NUL-separated, so arguments with spaces or glob characters come back unchanged in _spawn
        save_to "$RUN/cmdline" </proc/"$p"/cmdline || return 1
        pgrep -x vrserver | head -n 1 >"$RUN/vrserver"
        "$SCRIPT" stop >/dev/null
    elif ! same_session; then
        echo "Eye tracker is not running yet. Wait a moment and try again."
        return 1
    fi
    [ -z "$(pids)" ] || {
        echo "SteamVR restarted its eye tracker during the switch. Try again."
        return 1
    }
    [ "$LOG_OUT" != /dev/null ] && [ "$(stat -c %s "$LOG_OUT" 2>/dev/null || echo 0)" -gt 1000000 ] && : >"$LOG_OUT"
    run_detached /bin/bash "$0" _spawn "$LOG_OUT"
    sleep 2
    local n
    n=$(count)
    if [ "$n" = 1 ] && any ours; then
        echo "custom tracker running, pid $(pids | head -n 1)"
        return 0
    fi
    if [ "$n" -gt 1 ]; then # raced with SteamVR starting stock tracker: yield
        stop_ours
    elif [ "$n" = 0 ]; then # ours did not start: put Valve's back rather than leave no eye tracker
        spawn_stock
        if [ -n "$(pids)" ]; then
            echo "Could not start the custom tracker. The standard tracker is running again."
            return 1
        fi
    fi
    echo "Could not switch the eye tracker. Try again or restart SteamVR."
    return 1
}

# The overlay this watch started or found, checked by pid and start time without forking.
OVERLAY_PID="" OVERLAY_START=""
keep_overlay() {
    proc_start "$OVERLAY_PID" && [ "$START" = "$OVERLAY_START" ] && return 0
    OVERLAY_PID=$(pgrep -u "$UID" -f -x "$LIB/frame-eyecal --recentre" | head -n 1) # one from before this watch
    if [ -z "$OVERLAY_PID" ]; then
        log "starting the re-centre overlay"
        setsid nohup "$LIB/frame-eyecal" --recentre >>"$LOG_OUT" 2>&1 </dev/null &
        OVERLAY_PID=$!
    fi
    proc_start "$OVERLAY_PID" && OVERLAY_START=$START
}
stop_overlay() {
    pkill -u "$UID" -f -x "$LIB/frame-eyecal --recentre" 2>/dev/null
    OVERLAY_PID=""
    return 0
}

stop_ours() { # false if one of ours is still running
    stop_overlay
    local q mine=()
    for q in $(pids); do ours "$q" && kill "$q" 2>/dev/null && mine+=("$q"); done
    for q in "${mine[@]}"; do timeout 5 tail --pid="$q" -f /dev/null 2>/dev/null; done
    for q in "${mine[@]}"; do
        ours "$q" || continue
        kill -9 "$q" 2>/dev/null
        timeout 2 tail --pid="$q" -f /dev/null 2>/dev/null
    done
    ! any ours
}

do_stop() {
    stop_ours
    sleep 1
    if [ -z "$(pids)" ] && pgrep -x vrserver >/dev/null && stock_session; then
        spawn_stock
    fi
    if any ours; then
        echo "The custom tracker did not stop. Restart SteamVR."
        return 1
    fi
    status_line
}

status_line() {
    local p line=""
    for p in $(pids); do
        kind "$p" || continue
        case $KIND in
        ours) line="$line; custom tracker, pid $p" ;;
        foreign) line="$line; another tool's tracker${KIND_LIB:+ ($KIND_LIB)}, pid $p" ;;
        elsewhere) line="$line; Valve's tracker from another SteamVR folder, pid $p" ;;
        *) line="$line; Valve's tracker, pid $p" ;;
        esac
    done
    if [ -n "$line" ]; then echo "${line:2}"; else echo "no tracker running"; fi
}

# Drops swap times older than 10 min from SWAPS; true if 3 remain.
prune_swaps() {
    local now t recent="" left
    printf -v now '%(%s)T' -1
    for t in $SWAPS; do [ $((now - t)) -lt 600 ] && recent="$recent $t"; done
    SWAPS=$recent
    read -r -a left <<<"$SWAPS"
    [ "${#left[@]}" -ge 3 ]
}

# Service loop, every 3 s. Steady state costs a sleep and two pgreps: what each tracker is gets cached (kind), the
# overlay is checked by pid, and the binaries are stat'ed every 30 s.
do_watch() {
    log "watch started"
    SWAPS=""
    local gone=0 tick=0 stamp="" all q what out
    local bad_bin="" # cached unsupported binary stamp to avoid running --tracker-check every 3 s
    local have_ours others other_tool young
    while sleep 3; do
        tick=$((tick + 1))
        # Stop custom tracker when SteamVR exits so it doesn't hold the eye cameras.
        if ! pgrep -x vrserver >/dev/null; then
            if any ours; then
                log "SteamVR ended: stopping the custom tracker"
                stop_ours
            fi
            gone=0
            continue
        fi
        all=$(pids)
        # Wait 3 ticks before restarting a vanished tracker: SteamVR stops it first during shutdown.
        if [ -z "$all" ]; then
            gone=$((gone + 1))
            if [ "$gone" -lt 3 ] || ! same_session; then continue; fi
        else gone=0; fi
        have_ours=0 others=0 other_tool=0 young=0
        for q in $all; do
            if ! kind "$q"; then # gone since pids: wait like for a young one
                others=$((others + 1)) young=1
                continue
            fi
            if [ "$KIND" = ours ]; then
                have_ours=1
                continue
            fi
            others=$((others + 1))
            [ "$KIND" = stock ] || other_tool=1 # foreign or elsewhere: leave it alone
            { proc_age "$q" && [ "$AGE" -ge 5 ]; } || young=1
        done
        if [ "$have_ours" = 1 ]; then
            if [ "$others" = 0 ]; then
                keep_overlay
                continue
            fi
            # Both would fight over the eye cameras. Yield: the next ticks swap again (counted in SWAPS below)
            # or leave another tool's tracker alone.
            log "another eye tracker runs next to the custom tracker (pids ${all//$'\n'/ }): stopping ours"
            stop_ours || log "the custom tracker did not stop"
            continue
        fi
        [ "$other_tool" = 0 ] || continue
        [ "$young" = 0 ] || continue # let stock settle
        if [ -z "$stamp" ] || [ $((tick % 10)) = 0 ]; then stamp=$(bin_stamp); fi
        [ "$stamp" = "$bad_bin" ] && continue
        if ! build_ok; then
            log "unsupported SteamVR build: standard tracker stays active"
            bad_bin=$stamp
            continue
        fi
        bad_bin=""
        if prune_swaps; then
            log "3 swaps within 10 min: something keeps replacing the tracker, pausing 10 min"
            sleep 600
            SWAPS=""
            continue
        fi
        printf -v q '%(%s)T' -1
        SWAPS="$SWAPS $q"
        what="no tracker running"
        [ -z "$all" ] || what="Valve's tracker pid ${all//$'\n'/ } found"
        if out=$(do_start 2>&1); then
            sync_rate || true
        fi
        log "$what: ${out##*$'\n'}"
    done
}

[ "${BASH_SOURCE[0]}" = "$0" ] || return 0

case "${1:-}" in
status)
    status_line
    en=$(systemctl --user is-enabled frame-eyecal-tracker.service 2>/dev/null)
    echo "service: ${en:-not installed} / $(systemctl --user is-active frame-eyecal-tracker.service 2>/dev/null)"
    ;;
start) do_start ;;
stop) do_stop ;;
restart)
    stop_ours
    do_start || do_stop # back to stock if the new shim refuses the current tracker build
    sync_rate || true
    ;;
watch) do_watch ;;
_spawn)
    out=${2:-/dev/null}
    cd "$BIN" || exit 1
    load_env
    export FRAME_EYECAL_CONF="$CONF"
    mapfile -d '' -t args <"$RUN/cmdline"
    # Intentionally replaces any inherited service-wide LD_PRELOAD (e.g. camera tap); _spawn_stock restores it.
    LD_PRELOAD=$SHIM setsid nohup taskset -c 0,1 "$BIN/eyetracking" "${args[@]:1}" >>"$out" 2>&1 </dev/null &
    ;;
_spawn_stock)
    cd "$BIN" || exit 1
    load_env
    "$SCRIPT" start >/dev/null 2>&1 </dev/null
    ;;
*)
    sed -n 2,7p "$0"
    exit 1
    ;;
esac
