#!/bin/sh
# Installs mini_light_player as a service that starts at boot, on Raspberry Pi
# OS or any Linux with systemd. Running it again updates the program.
#
#   sudo ./install.sh [--port N] [--show FOLDER] [--i2c] [binary]
#
# --i2c turns on the I2C bus of a Raspberry Pi, for an OLED status screen.
#   sudo ./install.sh --uninstall
set -eu

NAME=mini_light_player
RUN_AS=lightplayer
STATE=/var/lib/$NAME
UNIT=/etc/systemd/system/$NAME.service
POLKIT=/etc/polkit-1/rules.d/50-$NAME.rules
PORT=80
SHOW=$STATE/show
BINARY=$(dirname "$0")/$NAME

fail() { echo "$1" >&2; exit 1; }

[ "$(id -u)" = 0 ] || fail "Run this with sudo."

while [ $# -gt 0 ]; do
    case $1 in
        --port) [ $# -gt 1 ] || fail "--port needs a number."; PORT=$2; shift 2 ;;
        --show) [ $# -gt 1 ] || fail "--show needs a folder."; SHOW=$2; shift 2 ;;
        --i2c)
            command -v raspi-config >/dev/null || fail "--i2c is for Raspberry Pi OS. Turn on I2C the way this system does it."
            raspi-config nonint do_i2c 0
            shift ;;
        --uninstall)
            systemctl disable --now $NAME 2>/dev/null || true
            rm -f "$UNIT" "$POLKIT" /usr/local/bin/$NAME
            systemctl daemon-reload
            echo "Removed. The show is still in $STATE."
            exit 0 ;;
        -*) fail "Unknown option: $1" ;;
        *) BINARY=$1; shift ;;
    esac
done

case $PORT in ''|*[!0-9]*) fail "Not a port number: $PORT" ;; esac
case $SHOW in
    /*) ;;
    *) fail "Give the full path of the show folder, starting with /." ;;
esac
case $SHOW in *[\"\\%\$]*) fail "The show folder path cannot contain quotes, \\, % or \$." ;; esac
[ -f "$BINARY" ] || fail "Not found: $BINARY. Pass the path of the program you built."

# Catches a download for the wrong kind of processor before anything changes.
chmod +x "$BINARY"
"$BINARY" --help >/dev/null 2>&1 || fail "$BINARY does not run on this machine. Build it here instead, see the README."

if ! id $RUN_AS >/dev/null 2>&1; then
    useradd --system --home-dir "$STATE" --shell /usr/sbin/nologin $RUN_AS
fi
mkdir -p "$STATE"
chown $RUN_AS: "$STATE"
if [ ! -d "$SHOW" ]; then
    mkdir -p "$SHOW"
    chown $RUN_AS: "$SHOW"
fi

# Moved into place, since a running program cannot be written over.
install -m 755 "$BINARY" /usr/local/bin/$NAME.new
mv /usr/local/bin/$NAME.new /usr/local/bin/$NAME

# audio is for the sound card, dialout for serial DMX and Renard adapters, i2c
# for the OLED. systemd refuses to start a service with a group that is missing.
GROUPS_WANTED=
for group in audio dialout i2c; do
    if getent group $group >/dev/null; then GROUPS_WANTED="$GROUPS_WANTED $group"; fi
done

# CAP_NET_BIND_SERVICE is for port 80, CAP_SYS_TIME to set the clock from a phone,
# CAP_NET_RAW for Colorlight cards, which do not use IP.
cat > "$UNIT" <<UNIT_END
[Unit]
Description=Mini Light Player
Wants=network-online.target
After=network-online.target sound.target time-sync.target

[Service]
ExecStart=/usr/local/bin/$NAME "$SHOW" --web=$PORT
WorkingDirectory=$STATE
User=$RUN_AS
SupplementaryGroups=$GROUPS_WANTED
AmbientCapabilities=CAP_NET_BIND_SERVICE CAP_SYS_TIME CAP_NET_RAW
NoNewPrivileges=yes
Restart=always
RestartSec=3
Nice=-10

[Install]
WantedBy=multi-user.target
UNIT_END

# Lets the web interface change the address of the machine.
if [ -d /etc/polkit-1/rules.d ]; then
    cat > "$POLKIT" <<POLKIT_END
polkit.addRule(function(action, subject) {
    if (subject.user == "$RUN_AS" &&
        (action.id == "org.freedesktop.NetworkManager.settings.modify.system" ||
         action.id == "org.freedesktop.NetworkManager.network-control")) {
        return polkit.Result.YES;
    }
});
POLKIT_END
    chmod 644 "$POLKIT"
fi

if [ ! -d /run/systemd/system ]; then
    # In an SD card image being made, see packaging/pi.
    systemctl enable $NAME
    echo "Installed. It starts at the next boot."
    exit 0
fi
systemctl daemon-reload
systemctl enable $NAME >/dev/null 2>&1
systemctl restart $NAME
sleep 2
systemctl is-active --quiet $NAME || fail "The player did not start. See: journalctl -u $NAME"

ADDRESS=$(hostname -I 2>/dev/null | cut -d' ' -f1)
[ "$PORT" = 80 ] && SUFFIX= || SUFFIX=:$PORT
echo "Installed. Open http://${ADDRESS:-$(hostname)}$SUFFIX in a browser."
