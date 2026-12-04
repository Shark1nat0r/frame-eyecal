#!/bin/sh
set -eu

main() {
    [ "$(id -un)" = steamos ] || {
        echo "running this script with sudo or a different user than steamos is not supported" >&2
        exit 1
    }
    repo=${FRAME_EYECAL_REPO:-Shark1nat0r/frame-eyecal}
    lib="$HOME/.local/lib/frame-eyecal"
    apps="$HOME/.local/share/applications"
    icons="$HOME/.local/share/icons/hicolor"
    [ "$(uname -m)" = aarch64 ] || {
        echo "Frame-EyeCal runs on the Steam Frame only" >&2
        exit 1
    }

    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    if [ -n "${FRAME_EYECAL_TARBALL:-}" ]; then
        cp "$FRAME_EYECAL_TARBALL" "$tmp/release.tar.gz"
        [ ! -f "$FRAME_EYECAL_TARBALL.sha256" ] || cp "$FRAME_EYECAL_TARBALL.sha256" "$tmp/release.tar.gz.sha256"
    else
        url="https://github.com/$repo/releases/latest/download/frame-eyecal.tar.gz"
        curl -fsSL --connect-timeout 15 --max-time 90 -o "$tmp/release.tar.gz" "$url"
        # Only a release without a checksum file (404) installs unchecked; any other failure stops here.
        code=$(curl -sSL --connect-timeout 15 --max-time 30 -o "$tmp/release.tar.gz.sha256" -w '%{http_code}' "$url.sha256" 2>/dev/null) || code=error
        if [ "$code" = 404 ]; then
            rm -f "$tmp/release.tar.gz.sha256"
        elif [ "$code" != 200 ]; then
            echo "Could not download the checksum (HTTP $code). Nothing was changed. Try again." >&2
            exit 1
        fi
    fi
    if [ -f "$tmp/release.tar.gz.sha256" ]; then
        want=$(cut -d' ' -f1 "$tmp/release.tar.gz.sha256")
        have=$(sha256sum "$tmp/release.tar.gz" | cut -d' ' -f1)
        [ "$want" = "$have" ] || {
            echo "The download was damaged. Nothing was changed. Try again." >&2
            exit 1
        }
    else
        echo "note: this release has no checksum file, installing without the check" >&2
    fi
    tar -xzf "$tmp/release.tar.gz" -C "$tmp"
    [ -x "$tmp/frame-eyecal/frame-eyecal" ] || {
        echo "The download was incomplete. Nothing was changed. Try again." >&2
        exit 1
    }
    old=$(cat "$lib/VERSION" 2>/dev/null || true)

    # Stop the tracker service's watch loop before $lib changes under it; started again below.
    tracker_on=0
    if systemctl --user is-enabled frame-eyecal-tracker.service >/dev/null 2>&1; then
        tracker_on=1
        systemctl --user stop frame-eyecal-tracker.service 2>/dev/null || true
    fi
    systemctl --user stop frame-eyecal 2>/dev/null || true
    mkdir -p "${lib%/*}" "$apps"
    rm -rf "$lib.new"
    cp -r "$tmp/frame-eyecal" "$lib.new"
    rm -rf "$lib"
    mv "$lib.new" "$lib"
    mkdir -p "$icons/scalable/apps"
    cp "$lib/frame-eyecal.svg" "$icons/scalable/apps/frame-eyecal.svg"
    # GTK rescans icon themes only when the top folder's mtime changes.
    touch "$icons"
    # Transient unit prevents duplicate instances.
    cat >"$apps/frame-eyecal.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Frame-EyeCal
Comment=Calibrate the eye tracker and test its accuracy
Exec=/usr/bin/systemd-run --user --collect --quiet --unit=frame-eyecal $lib/frame-eyecal
Icon=frame-eyecal
Terminal=false
Categories=Utility;
OnlyShowIn=gamescope;
DESKTOP
    update-desktop-database "$apps" >/dev/null 2>&1 || true
    kbuildsycoca6 --noincremental >/dev/null 2>&1 || true

    if [ -f "$lib/frame-eyecal-tracker.service" ]; then
        units="$HOME/.config/systemd/user"
        mkdir -p "$units"
        cp "$lib/frame-eyecal-tracker.service" "$units/"
        systemctl --user daemon-reload 2>/dev/null || true
        if [ "$tracker_on" = 1 ]; then
            echo "Custom eye tracker: $("$lib/frame-eyecal-tracker.sh" restart 2>&1 | tail -n 1)"
            systemctl --user start frame-eyecal-tracker.service 2>/dev/null || true
        fi
    fi

    new=$(cat "$lib/VERSION")
    if [ -n "$old" ] && [ "$old" != "$new" ]; then
        echo "Frame-EyeCal updated: $old -> $new"
    else echo "Frame-EyeCal $new installed"; fi
    echo "Start it from the SteamVR dashboard: + > Frame-EyeCal (a new entry can need a headset restart)."
    echo "Remove it with: ~/.local/lib/frame-eyecal/uninstall.sh"
}

main "$@"
