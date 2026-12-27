#!/bin/bash
# Makes an SD card image: Raspberry Pi OS Lite with the player installed.
#
#   sudo ./build-image.sh BASE.img.xz mini_light_player OUTPUT.img.xz
#
# Runs on arm64 Linux, as it runs programs of the image. Needs systemd-container
# and xz-utils. The result is started in a container to see that the player
# comes up before it is packed.
set -euo pipefail

BASE=$(realpath "$1")
BINARY=$(realpath "$2")
OUTPUT=$(realpath -m "$3")
HERE=$(dirname "$(realpath "$0")")
WORK=$(mktemp -d "$(dirname "$OUTPUT")/image.XXXXXX")
IMAGE=$WORK/card.img
ROOT=$WORK/root
MACHINE=mini-light-player-image
LOOP=

cleanup() {
    machinectl terminate $MACHINE 2>/dev/null || true
    for _ in 1 2 3 4 5; do
        mountpoint -q "$WORK/test" || break
        umount "$WORK/test" 2>/dev/null || sleep 1
    done
    umount -R "$ROOT" 2>/dev/null || true
    [ -z "$LOOP" ] || losetup -d "$LOOP"
    rm -rf --one-file-system "$WORK"
}
trap cleanup EXIT

xz -dc -T0 "$BASE" > "$IMAGE"
LOOP=$(losetup --find --show --partscan "$IMAGE")
udevadm settle
mkdir "$ROOT"
mount "${LOOP}p2" "$ROOT"
mount "${LOOP}p1" "$ROOT/boot/firmware"

# --- Install -----------------------------------------------------------------

mkdir "$ROOT/opt/player"
cp "$BINARY" "$ROOT/opt/player/mini_light_player"
cp "$HERE/../linux/install.sh" "$ROOT/opt/player/"
systemd-nspawn --quiet --directory="$ROOT" --machine=$MACHINE --resolv-conf=off --timezone=off \
    /bin/sh /opt/player/install.sh
rm -r "$ROOT/opt/player"

# Found as lightplayer.local, unless Raspberry Pi Imager gives it another name.
OLD=$(cat "$ROOT/etc/hostname")
echo lightplayer > "$ROOT/etc/hostname"
sed -i "s/\b$OLD\b/lightplayer/g" "$ROOT/etc/hosts"

# What raspi-config does for I2C, so an OLED works without logging in.
sed -i 's/^#\?dtparam=i2c_arm=.*/dtparam=i2c_arm=on/' "$ROOT/boot/firmware/config.txt"
grep -q '^dtparam=i2c_arm=on$' "$ROOT/boot/firmware/config.txt"
echo i2c-dev > "$ROOT/etc/modules-load.d/mini_light_player.conf"

# --- Try ---------------------------------------------------------------------

# On top of the image, not in it: the first start has to happen on the Pi.
mkdir "$WORK/test"
mount -t tmpfs tmpfs "$WORK/test"
mkdir "$WORK/test"/{upper,work,root}
mount -t overlay overlay -o "lowerdir=$ROOT,upperdir=$WORK/test/upper,workdir=$WORK/test/work" "$WORK/test/root"
systemd-nspawn --quiet --directory="$WORK/test/root" --machine=$MACHINE --private-network --boot \
    < /dev/null > "$WORK/boot.log" 2>&1 &

inside() {
    nsenter --target "$(machinectl show $MACHINE -p Leader --value)" --all "$@"
}
for _ in $(seq 1 90); do
    if inside curl -fsS http://localhost/api/status > "$WORK/status" 2>/dev/null; then break; fi
    sleep 2
done
if [ ! -s "$WORK/status" ]; then
    tail -50 "$WORK/boot.log"
    inside systemctl list-jobs || true
    inside journalctl --no-pager -b -u mini_light_player | tail -50 || true
    echo "The player did not come up in the image." >&2
    exit 1
fi
cat "$WORK/status"; echo
[ "$(inside systemctl show -p User --value mini_light_player)" = lightplayer ]
[ "$(inside hostname)" = lightplayer ]
inside systemctl is-enabled avahi-daemon NetworkManager ssh || true
# The player loads it when it finds it, and has no sound otherwise.
inside sh -c 'ldconfig -p | grep libasound.so.2'
machinectl poweroff $MACHINE
wait %1 || true
umount "$WORK/test/root"
umount "$WORK/test"

# --- Pack --------------------------------------------------------------------

df -h "$ROOT" "$ROOT/boot/firmware"
# Empties what is not in use any more, which packs better.
fstrim "$ROOT" || true
umount -R "$ROOT"
e2fsck -fn "${LOOP}p2"
losetup -d "$LOOP"
LOOP=
xz -T0 -6 -c "$IMAGE" > "$OUTPUT"
ls -lh "$OUTPUT"
