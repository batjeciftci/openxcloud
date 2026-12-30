#!/bin/bash
# Copy an .ipk to the TV over SSH and install it with webOS's developer installer.
# Usage: tools/tv-install.sh <file.ipk>
# Env: TV_HOST (default: ssh alias "tv"), TV_KEY (optional private key path)
# Notes: scp doesn't work with this TV (no SFTP), so the file goes over a plain ssh pipe;
# luna-send only works with a TTY, hence ssh -tt. BusyBox timeout syntax differs between
# webOS releases (webOS 4: `timeout -t N`; webOS 11: `timeout N`), so probe it.
# The app id is derived from the IPK filename prefix, so release (io.github.batjeciftci.openxcloud)
# and preview (io.github.batjeciftci.openxcloud.preview) packages install side by side.
set -euo pipefail
ipk=${1:?usage: tools/tv-install.sh <file.ipk>}
host=${TV_HOST:-tv}
key=${TV_KEY:-}
# Reuse one multiplexed SSH connection for copy, install, launch and log follow.
control_dir=${TMPDIR:-/tmp}/xcloud-ssh-$(id -u)
mkdir -p "$control_dir"
chmod 700 "$control_dir" 2>/dev/null || true
ssh_opts=(-o ControlMaster=auto -o "ControlPath=$control_dir/%C" -o ControlPersist=60
          -o ServerAliveInterval=2 -o ServerAliveCountMax=3)
[[ -n $key ]] && ssh_opts+=(-i "$key" -o IdentitiesOnly=yes)
id=$(basename "$ipk" | cut -d_ -f1)
remote=/tmp/$(basename "$ipk")

ssh "${ssh_opts[@]}" "$host" "cat > '$remote'" < "$ipk"
# Subscribe to progress and stop at the final state ("installed" or "install failed").
ssh -tt "${ssh_opts[@]}" "$host" "if timeout -t 1 true >/dev/null 2>&1; then to='timeout -t 120'; else to='timeout 120'; fi; \
  \$to luna-send -i -f luna://com.webos.appInstallService/dev/install \
  '{\"id\":\"$id\",\"ipkUrl\":\"$remote\",\"subscribe\":true}' 2>&1 \
  | grep -E '\"(state|errorText|reason)\"' | sed '/\"installed\"\\|failed/q'; rm -f '$remote'" </dev/null
# Empty when a mocked ssh leaves no control socket; real persisted masters keep the directory.
rmdir "$control_dir" 2>/dev/null || true
