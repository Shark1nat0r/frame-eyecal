#!/bin/sh
set -u
[ "$(id -un)" = steamos ] || {
    echo "running this script with sudo or a different user than steamos is not supported" >&2
    exit 1
}
lib="$HOME/.local/lib/frame-eyecal"
apps="$HOME/.local/share/applications"
cfg="$HOME/.config/openvr/config"
uid=$(id -u)

systemctl --user stop frame-eyecal frame-eyecal-update 2>/dev/null || true
pkill -u "$uid" -x frame-eyecal 2>/dev/null || true

units="$HOME/.config/systemd/user"
if [ -f "$units/frame-eyecal-tracker.service" ] || [ -L "$units/default.target.wants/frame-eyecal-tracker.service" ]; then
    systemctl --user disable --now frame-eyecal-tracker.service >/dev/null 2>&1 || true
    rm -f "$units/frame-eyecal-tracker.service" "$units/default.target.wants/frame-eyecal-tracker.service"
    systemctl --user daemon-reload 2>/dev/null || true
fi
pkill -u "$uid" -f "$lib/frame-eyecal-tracker.sh watch" 2>/dev/null || true
if [ -x "$lib/frame-eyecal-tracker.sh" ]; then
    echo "Eye tracker: $("$lib/frame-eyecal-tracker.sh" stop 2>&1 | tail -n 1)"
fi
rm -rf "${XDG_RUNTIME_DIR:-/tmp}/frame-eyecal-tracker" "/run/user/$uid/frame-eyecal-tracker" 2>/dev/null || true
rm -f /dev/shm/frame-eyecal-shim /dev/shm/frame-eyecal-cal.req /dev/shm/frame-eyecal-cal.bin /dev/shm/frame-eyecal-recentre

# Restore SteamVR settings: through vrserver if it runs (it overwrites steamvr.vrsettings on exit), else by editing
# the file; the binary decides.
"$lib/frame-eyecal" --forget-settings ||
    echo "note: could not remove Frame-EyeCal's settings from SteamVR (left unchanged)" >&2
rm -f "$cfg"/openxr/*frame-eyecal*_binding.json "$cfg"/vrappconfig/*frame-eyecal* \
    "$HOME/.local/share/Steam/logs"/vrclient_*frame-eyecal*.txt \
    "$HOME/.local/share/Steam/logs"/xrclient_*frame-eyecal*.txt

rm -rf "$lib" "$lib.new" "$HOME/.local/share/frame-eyecal" "$apps/frame-eyecal.desktop" \
    "$HOME/.local/share/icons/hicolor/scalable/apps/frame-eyecal.svg"
touch -c "$HOME/.local/share/icons/hicolor" 2>/dev/null || true # force GTK icon rescan without creating file
update-desktop-database "$apps" >/dev/null 2>&1 || true
kbuildsycoca6 --noincremental >/dev/null 2>&1 || true
echo "Frame-EyeCal removed"
