#!/bin/bash
#
# Reproduce the setup of "[PATCH v2 0/5] Add PCIe Endpoint emulation for the
# Linux PCI Endpoint framework"
# (20261204-pcie-ep-emulation-v2-0-ce3b3a393e7f@kernel.org).
#
# A single aarch64 guest drives both ends of the emulated link: the
# pci-ep-generic EPC driver programs pcie-ep-ctrl, a pci_epf_test Function is
# built through configfs, and the same kernel enumerates it on the Root Port
# and runs the pci_endpoint selftest against it.
#
# Kernel and rootfs come from qemu-ep-artifacts/build.sh (defconfig +
# PCI_ENDPOINT, PCI_ENDPOINT_CONFIGFS, PCI_EP_GENERIC, PCI_EPF_TEST,
# PCI_ENDPOINT_TEST, HOTPLUG_PCI, HOTPLUG_PCI_PCIE).
#
# Usage: repro.sh [-i] [-a] [-q QEMU_BINARY]
#   -i  interactive: boot to the ep-sh# shell and do the bring-up by hand
#   -a  run every selftest case, not only those expected to pass
#   -q  QEMU binary (default: ./build/qemu-system-aarch64)
# Image and rootfs.cpio.gz are taken from the script directory (or $STACK).

set -eu

TOP=$(cd "$(dirname "$0")" && pwd)
QEMU=${QEMU:-$TOP/build/qemu-system-aarch64}
STACK=${STACK:-$TOP}
INTERACTIVE=0
# Same filter as tests/functional/aarch64/test_pcie_ep.py
FILTER='-T BAR_SUBRANGE_TEST -T LEGACY_IRQ_TEST -T MSIX_TEST -T DOORBELL_TEST -V dma'

while getopts "iaq:" opt; do
	case $opt in
	i) INTERACTIVE=1 ;;
	a) FILTER= ;;
	q) QEMU=$OPTARG ;;
	*) sed -n '17,22p' "$0"; exit 1 ;;
	esac
done

check_deps() {
	local -A pkg=([cat]=coreutils [mktemp]=coreutils [timeout]=coreutils
		      [cpio]=cpio [gzip]=gzip [grep]=grep)
	local -A pkgs=()
	local missing=() tools=(cat grep)

	# The non-interactive mode builds an extra initramfs and bounds the run.
	[ $INTERACTIVE = 1 ] || tools+=(cpio gzip mktemp timeout)
	for t in "${tools[@]}"; do
		if ! command -v "$t" >/dev/null 2>&1; then
			missing+=("$t")
			pkgs[${pkg[$t]}]=1
		fi
	done
	if [ ${#missing[@]} -gt 0 ]; then
		echo "missing tools: ${missing[*]} (e.g. apt-get install ${!pkgs[*]})" >&2
		exit 1
	fi

	if [ ! -x "$QEMU" ]; then
		echo "missing QEMU binary $QEMU (build it, or pass -q)" >&2
		exit 1
	fi
	if ! "$QEMU" -machine virt -device help 2>/dev/null | grep -q '"pcie-ep-ctrl"'; then
		echo "$QEMU has no pcie-ep-ctrl device (apply the PCIe EP series)" >&2
		exit 1
	fi

	for f in "$STACK/Image" "$STACK/rootfs.cpio.gz"; do
		if [ ! -f "$f" ]; then
			echo "missing $f (build it with qemu-ep-artifacts/build.sh, or set STACK)" >&2
			exit 1
		fi
	done
}

check_deps

QEMU_ARGS=(
	-machine virt -cpu cortex-a57 -m 1G
	-display none -no-reboot -nographic
	-device pcie-root-port,id=rp0,bus=pcie.0,chassis=1,slot=1,hotplug=on
	-device pcie-ep-ctrl,target-bus=rp0
	-kernel "$STACK/Image"
)

if [ $INTERACTIVE = 1 ]; then
	cat <<'EOF'
Bring-up commands (from the cover letter), Ctrl-a x to quit:
  cd /sys/kernel/config/pci_ep
  CTRL=$(ls controllers/ | head -n 1)
  mkdir functions/pci_epf_test/ep0
  echo 0x104c > functions/pci_epf_test/ep0/vendorid
  echo 0xb00d > functions/pci_epf_test/ep0/deviceid
  echo 1 > functions/pci_epf_test/ep0/msi_interrupts
  ln -s functions/pci_epf_test/ep0 controllers/$CTRL/
  echo 1 > controllers/$CTRL/start
  pci_endpoint_test
EOF
	exec "$QEMU" "${QEMU_ARGS[@]}" -initrd "$STACK/rootfs.cpio.gz" \
		-append "console=ttyAMA0"
fi

# Non-interactive: append a second cpio holding /repro-init, which does the
# configfs bring-up, runs the selftest and powers off.
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir "$WORK/root"
cat > "$WORK/root/repro-init" <<EOF
#!/bin/busybox sh
/bin/busybox --install -s /bin
mount -t proc none /proc
mount -t sysfs none /sys
mount -t devtmpfs none /dev
mkdir -p /sys/kernel/config
mount -t configfs none /sys/kernel/config
echo 4 > /proc/sys/kernel/printk
set -x
cd /sys/kernel/config/pci_ep
CTRL=\$(ls controllers/ | head -n 1)
mkdir functions/pci_epf_test/ep0
echo 0x104c > functions/pci_epf_test/ep0/vendorid
echo 0xb00d > functions/pci_epf_test/ep0/deviceid
echo 1 > functions/pci_epf_test/ep0/msi_interrupts
ln -s functions/pci_epf_test/ep0 controllers/\$CTRL/
echo 1 > controllers/\$CTRL/start
for i in \$(seq 30); do [ -e /dev/pci-endpoint-test.0 ] && break; sleep 1; done
set +x
lspci 2>/dev/null
if [ -e /dev/pci-endpoint-test.0 ]; then
	pci_endpoint_test $FILTER
else
	echo "REPRO: /dev/pci-endpoint-test.0 never appeared"
	dmesg | tail -30
fi
poweroff -f
EOF
chmod 755 "$WORK/root/repro-init"
(cd "$WORK/root" && echo repro-init | cpio -o -H newc --quiet | gzip) > "$WORK/extra.cpio.gz"
cat "$STACK/rootfs.cpio.gz" "$WORK/extra.cpio.gz" > "$WORK/rootfs.cpio.gz"

timeout ${TIMEOUT:-600} "$QEMU" "${QEMU_ARGS[@]}" -initrd "$WORK/rootfs.cpio.gz" \
	-append "console=ttyAMA0 rdinit=/repro-init" </dev/null
