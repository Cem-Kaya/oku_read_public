#!/usr/bin/env bash
# Install OkuRead's Linux build and test dependencies on Arch Linux.
#
# Omarchy (Arch Linux + Hyprland) is the primary Linux target. The same
# packages serve an Omarchy machine and the arch WSL distribution that
# tools/wsl.ps1 manages. Run as root.
#
#   sudo bash tools/linux/setup_arch.sh [--cuda] [--vulkan] [--no-upgrade]
#
#   --cuda        also install the CUDA toolkit for the CUDA GPU preset. In WSL
#                 the Windows NVIDIA driver supplies libcuda; no Linux driver
#                 package is installed there.
#   --vulkan      also install Vulkan headers/loader/shaderc/spirv-tools/ncnn
#                 for the vendor-neutral Vulkan preset (plus vulkan-dzn and
#                 vulkan-swrast in WSL).
#   --no-upgrade  install from the current package databases without a full
#                 system upgrade (for a machine you upgrade yourself).
set -euo pipefail

cuda=0
vulkan=0
upgrade=1
for argument in "$@"; do
  case "${argument}" in
    --cuda) cuda=1 ;;
    --vulkan) vulkan=1 ;;
    --no-upgrade) upgrade=0 ;;
    -h|--help) sed -n '2,18p' "$0"; exit 0 ;;
    *) echo "Unknown option: ${argument}" >&2; exit 2 ;;
  esac
done

if [[ ${EUID} -ne 0 ]]; then
  echo "Run as root, for example: sudo $0" >&2
  exit 1
fi
if [[ ! -r /etc/arch-release ]]; then
  echo "This script supports Arch Linux and Arch-based systems such as Omarchy." >&2
  exit 1
fi

in_wsl=0
if [[ -e /proc/sys/fs/binfmt_misc/WSLInterop ]] || grep -qi microsoft /proc/sys/kernel/osrelease 2>/dev/null; then
  in_wsl=1
fi

# The Arch WSL image creates its pacman keyring only on the first interactive
# launch, which an unattended install skips.
if [[ ! -s /etc/pacman.d/gnupg/trustdb.gpg ]]; then
  pacman-key --init
  pacman-key --populate archlinux
fi

packages=(base-devel cmake ninja python git openssl clang lld gdb onnxruntime-cpu)
if (( cuda )); then
  packages+=(cuda)
fi
if (( vulkan )); then
  packages+=(vulkan-headers vulkan-icd-loader shaderc spirv-tools vulkan-tools ncnn)
  if (( in_wsl )); then
    packages+=(vulkan-dzn vulkan-swrast)
  fi
fi

pacman_flags=(--noconfirm --needed)
if (( cuda && in_wsl )); then
  # The cuda package pulls the native driver's OpenCL library. WSL reaches the
  # GPU only through the Windows driver (/usr/lib/wsl/lib), so skip it there.
  pacman_flags+=(--assume-installed opencl-nvidia)
fi

if (( upgrade )); then
  pacman -Syu "${pacman_flags[@]}" "${packages[@]}"
else
  pacman -S "${pacman_flags[@]}" "${packages[@]}"
fi

echo "OkuRead Linux build dependencies are installed."
