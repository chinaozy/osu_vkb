#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RULE_SRC="${SCRIPT_DIR}/99-osu-vkb.rules"
RULE_DST="/etc/udev/rules.d/99-osu-vkb.rules"

if [[ $EUID -ne 0 ]]; then
  echo "Installing udev rule with sudo..."
  exec sudo "$0" "$@"
fi

install -m 0644 "${RULE_SRC}" "${RULE_DST}"
modprobe uinput || true
udevadm control --reload-rules
udevadm trigger --subsystem-match=misc --subsystem-match=usb

echo "Installed ${RULE_DST} and reloaded udev rules."
echo "If /dev/uinput still lacks permissions for your user, log out and back in or add your user to the 'input' group."
