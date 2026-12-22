#!/usr/bin/env bash
# Give an Arch WSL distribution its owner's Linux account.
# tools/wsl.ps1 -Setup -User <name> runs this as root after setup_arch.sh.
#
#   bash tools/linux/configure_wsl.sh <user>    (as root)
#
# Creates <user> (use the same name as in your other WSL distributions) in the
# wheel group, lets wheel use sudo and makes <user> the default WSL user.
# Everything else stays as Arch's WSL image ships it, including systemd and
# the Windows PATH. A new account has no password: WSL logins do not ask for
# one, sudo does, so set it with `passwd`.
# Changes to /etc/wsl.conf apply after `wsl --terminate <distribution>`.
set -euo pipefail

if [[ $# -ne 1 || ! $1 =~ ^[a-z_][a-z0-9_-]{0,31}$ ]]; then
  echo "Usage: $0 <lowercase user name>" >&2
  exit 2
fi
if [[ ${EUID} -ne 0 ]]; then
  echo "Run as root." >&2
  exit 1
fi
if [[ ! -e /proc/sys/fs/binfmt_misc/WSLInterop ]] && ! grep -qi microsoft /proc/sys/kernel/osrelease 2>/dev/null; then
  echo "This script configures WSL distributions only." >&2
  exit 1
fi
if ! command -v visudo >/dev/null 2>&1; then
  echo "sudo is missing. Run tools/linux/setup_arch.sh first." >&2
  exit 1
fi

user=$1
if id -u "${user}" >/dev/null 2>&1; then
  usermod --append --groups wheel "${user}"
else
  useradd --create-home --shell /bin/bash --groups wheel "${user}"
fi

rule_tmp=$(mktemp)
conf_tmp=$(mktemp)
trap 'rm -f "${rule_tmp}" "${conf_tmp}"' EXIT

# Arch ships the wheel rule commented out in /etc/sudoers.
rule=/etc/sudoers.d/10-wheel
if [[ ! -f ${rule} ]]; then
  echo '%wheel ALL=(ALL:ALL) ALL' > "${rule_tmp}"
  visudo -c -q -f "${rule_tmp}"
  install -m 0440 "${rule_tmp}" "${rule}"
fi

# Replace only the [user] section and keep the image's other settings.
conf=/etc/wsl.conf
if [[ -f ${conf} ]]; then
  awk '
    /^[[:space:]]*\[/ { skip = ($0 ~ /^[[:space:]]*\[user\][[:space:]]*$/) }
    skip { next }
    /^[[:space:]]*$/ { blank++; next }
    { while (blank > 0) { print ""; blank-- } print }
  ' "${conf}" > "${conf_tmp}"
fi
if [[ -s ${conf_tmp} ]]; then
  echo >> "${conf_tmp}"
fi
printf '[user]\ndefault=%s\n' "${user}" >> "${conf_tmp}"
install -m 0644 "${conf_tmp}" "${conf}"

echo "Default WSL user: ${user}. Run 'wsl --terminate <distribution>' to apply."
if passwd --status "${user}" | awk '{ exit !($2 == "L" || $2 == "NP") }'; then
  echo "${user} has no password yet; sudo needs one: wsl -d <distribution> -u root passwd ${user}"
fi
