#!/usr/bin/env bash
set -euo pipefail

MODULE_NAME="kmod_mon"
KO_FILE="${MODULE_NAME}.ko"
PROC_FILE="/proc/kmod_monitor"
IFACE="vnet_mon0"

cleanup() {
    set +e
    if lsmod | grep -q "^${MODULE_NAME}\b"; then
        echo " Unloading ${MODULE_NAME}..."
        sudo rmmod "${MODULE_NAME}"
    fi
}
trap cleanup EXIT

# Cleaning at start
cleanup

echo " Building ${KO_FILE}..."
make

echo " Loading ${KO_FILE}..."
sudo insmod "${KO_FILE}"

echo " Waiting for interface ${IFACE} and ${PROC_FILE}..."
sleep 0.5

if ! ip link show "${IFACE}" >/dev/null 2>&1; then
    echo "ERROR: Interface ${IFACE} was not created."
    exit 1
fi

if [[ ! -r "${PROC_FILE}" ]]; then
    echo "ERROR: ${PROC_FILE} is not readable."
    exit 1
fi

echo " Bringing up ${IFACE}..."
sudo ip link set "${IFACE}" up
sudo ip addr add 198.51.100.2/24 dev "${IFACE}" 2>/dev/null || true

echo " Sending test traffic through ${IFACE}..."
if command -v ping >/dev/null 2>&1; then
    ping -I "${IFACE}" -c 2 -W 1 198.51.100.1 >/dev/null 2>&1 || true
fi

if command -v python3 >/dev/null 2>&1; then
    python3 - <<'PYEOF'
import socket

# Send a small UDP packet toward the virtual interface subnet
try:
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("198.51.100.2", 0))
    s.sendto(b"kmod_monitor_probe", ("198.51.100.1", 9999))
    s.close()
except OSError:
    pass
PYEOF
fi

echo " /proc/${MODULE_NAME} output :"
cat "${PROC_FILE}"

echo " ip -s link show ${IFACE} :"
ip -s link show "${IFACE}"

echo " Recent dmesg :"
sudo dmesg | tail -n 15

# Cleaning at end
cleanup


