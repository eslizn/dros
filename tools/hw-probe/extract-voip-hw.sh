#!/bin/sh
# Offline probe helper for discovering VoIP SLIC hardware hints (chip model, SPI CS,
# PCM/ZSI bindings, and reset/IRQ GPIOs) from an unpacked stock FiberHome firmware backup.

set -eu

if [ "$#" -lt 1 ]; then
	printf 'usage: extract-voip-hw.sh <stock-backup-dir-or-dtb>\n' >&2
	exit 2
fi

TARGET="$1"
if [ ! -e "$TARGET" ]; then
	printf 'extract-voip-hw.sh: path does not exist: %s\n' "$TARGET" >&2
	exit 1
fi

printf '=== Bifrost VoIP / SLIC Probe: %s ===\n' "$TARGET"

if [ -f "$TARGET" ]; then
	case "$TARGET" in
	*.dtb)
		if command -v dtc >/dev/null 2>&1; then
			printf '\n-- Device Tree PCM / SPI / SLIC matches --\n'
			dtc -I dtb -O dts "$TARGET" 2>/dev/null |
				grep -inE -C 4 'slic|fxs|pcm|zsi|pef3|le964|si3217|proslic|zarlink' || true
		else
			printf 'note: install device-tree-compiler (dtc) to inspect .dtb files\n' >&2
		fi
		;;
	*)
		printf '\n-- Binary/text string matches --\n'
		strings "$TARGET" 2>/dev/null |
			grep -iE 'pef3|le964|si3217|proslic|zarlink|slic|fxs|pcm@1fbd0000|libvoice' |
			head -n 80 || true
		;;
	esac
	exit 0
fi

printf '\n-- Kernel modules matching voice/slic/pcm --\n'
find "$TARGET" -type f \( -name '*slic*.ko' -o -name '*voice*.ko' -o -name '*pcm*.ko' -o -name '*fxs*.ko' -o -name '*dusun*.ko' \) 2>/dev/null || true

printf '\n-- Userspace voice libraries / binaries --\n'
find "$TARGET" -type f \( -iname '*voice*' -o -iname '*slic*' -o -iname '*voip*' -o -iname '*sip*' \) 2>/dev/null | head -n 60 || true

printf '\n-- Config/DTS text clues --\n'
grep -rInE 'pef3|le964|si3217|proslic|zarlink|slic_rst|fxs_reset|pcm@1fbd0000' "$TARGET" 2>/dev/null | head -n 60 || true
