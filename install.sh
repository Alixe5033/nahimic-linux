#!/bin/bash
# Build and install the Nahimic Linux filter for the current user.
set -e

PREFIX="${PREFIX:-$HOME/.local}"
LIBDIR="$PREFIX/lib/nahimic-linux"
BINDIR="$PREFIX/bin"
CONFDIR="${XDG_CONFIG_HOME:-$HOME/.config}/pipewire/pipewire.conf.d"
HERE="$(cd "$(dirname "$0")" && pwd)"

if [ "$1" = "--uninstall" ]; then
    rm -f "$CONFDIR/50-nahimic.conf" "$CONFDIR/51-nahimic-mic.conf"
    rm -rf "$LIBDIR"
    rm -f "$BINDIR/nahimic-tui" "$BINDIR/ctl-dump"
    echo "removed the filter configuration and binaries."
    echo "restart pipewire to drop the filter sink:"
    echo "  systemctl --user restart pipewire pipewire-pulse wireplumber"
    exit 0
fi

echo "==> building"
make -C "$HERE" all

echo "==> preflight: can the host load the plugin?"
if ! "$HERE/offline-test" --so "$HERE/nahimic_ladspa.so" --selftest; then
    echo "plugin failed its self test, refusing to install a configuration that"
    echo "would stop pipewire from starting"
    exit 1
fi

echo "==> installing plugin to $LIBDIR"
mkdir -p "$LIBDIR" "$BINDIR" "$CONFDIR"
install -m 0755 "$HERE/nahimic_ladspa.so" "$LIBDIR/nahimic_ladspa.so"
install -m 0755 "$HERE/nahimic_capture.so" "$LIBDIR/nahimic_capture.so"
install -m 0755 "$HERE/nahimic-tui" "$BINDIR/nahimic-tui"
install -m 0755 "$HERE/ctl-dump" "$BINDIR/ctl-dump"
if ls "$HERE"/data/hrir/*.bin >/dev/null 2>&1; then
    mkdir -p "$PREFIX/share/nahimic-linux/hrir"
    install -m 0644 "$HERE"/data/hrir/*.bin "$PREFIX/share/nahimic-linux/hrir/"
    echo "==> installed HRTF sets to $PREFIX/share/nahimic-linux/hrir"
fi

echo "==> writing $CONFDIR/50-nahimic.conf"
sed "s|@PLUGIN@|$LIBDIR/nahimic_ladspa.so|" "$HERE/data/50-nahimic.conf" > "$CONFDIR/50-nahimic.conf"
sed "s|@MIC_PLUGIN@|$LIBDIR/nahimic_capture.so|" "$HERE/data/51-nahimic-mic.conf" > "$CONFDIR/51-nahimic-mic.conf"

cat <<EOF

installed.

next steps:
  1. restart the audio stack:
       systemctl --user restart pipewire pipewire-pulse wireplumber
  2. select the "Nahimic Linux" output:
       wpctl status                     # find its id
       wpctl set-default <id>
  3. open the control panel:
       nahimic-tui

to remove everything again:  $0 --uninstall
EOF
