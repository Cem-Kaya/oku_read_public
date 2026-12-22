#!/usr/bin/env bash
# Configure, build and run OkuRead's window-free tests for a Linux preset.
#
#   bash tools/linux/build.sh [--preset linux-cpu] [--skip-tests]
#                             [--test-filter REGEX] [--work-dir DIR]
#
# Build trees and run records go under <repo>/.work unless --work-dir or
# OKUREAD_WORK_DIR names another directory. When the checkout is on a Windows
# drive mounted in WSL, the build tree moves to ~/okuread-work/<checkout> on
# the Linux file system: Windows drives lack POSIX file semantics that the
# tests check (symbolic links, FIFOs, inode identity). Run records still go to
# <repo>/.work/evidence there, so removing a distribution cannot delete them.
#
# Tests never see DISPLAY, WAYLAND_DISPLAY, WAYLAND_SOCKET or XDG_RUNTIME_DIR
# (Wayland clients fall back to $XDG_RUNTIME_DIR/wayland-0), so none can open a
# window on the WSLg or Hyprland desktop.
set -euo pipefail

preset=linux-cpu
skip_tests=0
filter=
work_dir=${OKUREAD_WORK_DIR:-}
while (( $# )); do
  case "$1" in
    --preset) preset=${2:?--preset needs a value}; shift 2 ;;
    --skip-tests) skip_tests=1; shift ;;
    --test-filter) filter=${2:?--test-filter needs a value}; shift 2 ;;
    --work-dir) work_dir=${2:?--work-dir needs a value}; shift 2 ;;
    -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
    *) echo "Unknown option: $1" >&2; exit 2 ;;
  esac
done
if [[ ! ${preset} =~ ^linux-[a-z0-9-]+$ ]]; then
  echo "Choose a linux-* preset (cmake --list-presets)." >&2
  exit 2
fi

# Arch's cuda package puts nvcc on PATH in login shells only.
if ! command -v nvcc >/dev/null 2>&1 && [[ -x /opt/cuda/bin/nvcc ]]; then
  export PATH=/opt/cuda/bin:${PATH}
fi

repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
evidence=
if [[ -z ${work_dir} ]]; then
  case "$(stat -f -c %T "${repo}" 2>/dev/null)" in
    v9fs|9p|drvfs)
      work_dir=${HOME}/okuread-work/$(basename "${repo}")
      evidence=${repo}/.work/evidence ;;
    *) work_dir=${repo}/.work ;;
  esac
fi
# A relative --work-dir or OKUREAD_WORK_DIR is relative to the caller's
# directory, so resolve it before changing directory.
mkdir -p "${work_dir}"
work=$(cd "${work_dir}" && pwd)
# cmake --preset reads CMakePresets.json from the working directory.
cd "${repo}"
evidence=${evidence:-${work}/evidence}
build=${work}/build/${preset}
run=${evidence}/linux-build-$(date -u +%Y%m%dT%H%M%SZ)-$$
mkdir -p "${run}"
jobs=$(( $(nproc) < 8 ? $(nproc) : 8 ))

{
  echo "preset=${preset}"
  echo "source=${repo}"
  echo "build=${build}"
  echo "user=$(id -un)"
  echo "commit=$(git -c safe.directory="${repo}" -C "${repo}" rev-parse HEAD 2>/dev/null || echo unknown)"
  echo "changed_paths=$(git -c safe.directory="${repo}" -C "${repo}" status --porcelain 2>/dev/null | wc -l)"
  echo "kernel=$(uname -srm)"
  grep -h '^PRETTY_NAME=' /etc/os-release || true
  for tool in g++ clang++ cmake ninja python3 nvcc glslc; do
    if command -v "${tool}" >/dev/null 2>&1; then
      echo "${tool}=$("${tool}" --version 2>&1 | grep -m1 -E '[0-9]+\.[0-9]+')"
    fi
  done
  if command -v nvidia-smi >/dev/null 2>&1; then
    echo "gpu=$({ nvidia-smi --query-gpu=name,driver_version,compute_cap --format=csv,noheader 2>&1 || true; } | paste -sd ';')"
  fi
  if command -v vulkaninfo >/dev/null 2>&1; then
    echo "vulkan=$({ env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u XDG_RUNTIME_DIR vulkaninfo --summary 2>/dev/null | grep -E 'deviceName|driverInfo' | sed 's/^[[:space:]]*//' || true; } | paste -sd '; ')"
  fi
} > "${run}/environment.txt"

# errexit does not apply inside a function whose status is tested, so every
# step returns its own failure.
steps() {
  # Logs from an earlier run must not appear in this run's record, even when
  # this run fails to build or skips the tests.
  rm -rf "${build}/Testing/Temporary" || return
  local extra_cmake=()
  if [[ -n ${OKUREAD_CMAKE_EXTRA_ARGS:-} ]]; then
    read -r -a extra_cmake <<< "${OKUREAD_CMAKE_EXTRA_ARGS}"
  fi
  cmake --preset "${preset}" -B "${build}" -DOKUREAD_WORK_DIR="${work}" ${extra_cmake[@]+"${extra_cmake[@]}"} || return
  cmake --build "${build}" || return
  (( skip_tests )) && return 0
  ctest --test-dir "${build}" --show-only=json-v1 > "${run}/test-catalog.json" || return
  python3 -B "${repo}/tools/linux/test_catalog.py" "${run}/test-catalog.json" || return
  local arguments=(--test-dir "${build}" -L '^window-free$' --parallel "${jobs}" --no-tests=error --output-on-failure)
  if [[ -n ${filter} ]]; then
    arguments+=(-R "${filter}")
  fi
  env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u XDG_RUNTIME_DIR \
    OKUREAD_WORK_DIR="${work}" ctest "${arguments[@]}"
}

set +e
steps 2>&1 | tee "${run}/output.log"
statuses=("${PIPESTATUS[@]}")
set -e
status=${statuses[0]}
# A run whose log could not be saved has no complete record.
if (( status == 0 && statuses[1] != 0 )); then
  echo "Saving ${run}/output.log failed." >&2
  status=${statuses[1]}
fi

if [[ -f ${build}/CMakeCache.txt ]]; then
  cp "${build}/CMakeCache.txt" "${run}/"
fi
# Only a run that reached the tests has logs of its own.
if [[ -f ${run}/test-catalog.json && -d ${build}/Testing/Temporary ]]; then
  cp -r "${build}/Testing/Temporary" "${run}/ctest"
fi
echo "Evidence: ${run}"
exit "${status}"
