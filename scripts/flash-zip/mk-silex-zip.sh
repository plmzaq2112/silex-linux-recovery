#!/usr/bin/env bash
# Pack a TWRP + Silex Recovery dual-compatible flashable .zip (Store mode -0)
# Usage: mk-silex-zip.sh OUTPUT.zip [PACK_TYPE=full] [VERSION=0.1.0] [PAYLOAD_FILES...]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_ZIP="${1:?Usage: mk-silex-zip.sh OUTPUT.zip [PACK_TYPE] [VERSION] [boot.img rootfs.sqsh ...]}"
PACK_TYPE="${2:-full}"
VERSION="${3:-0.1.0}"
shift 3 || true

STAGING=$(mktemp -d)
trap 'rm -rf "$STAGING"' EXIT

mkdir -p "$STAGING/META-INF/com/google/android"
cp "$SCRIPT_DIR/update-binary" "$STAGING/META-INF/com/google/android/update-binary"
chmod 0755 "$STAGING/META-INF/com/google/android/update-binary"
printf '# dummy updater-script (logic is in update-binary)\n' > "$STAGING/META-INF/com/google/android/updater-script"

MANIFEST="$STAGING/manifest.env"
cat > "$MANIFEST" <<EOF
DEVICE="dandelion"
PACK_TYPE="$PACK_TYPE"
VERSION="$VERSION"
EOF

for f in "$@"; do
    [ -f "$f" ] || { echo "ERROR: missing payload $f"; exit 1; }
    bn=$(basename "$f")
    cp "$f" "$STAGING/$bn"
    sha=$(sha256sum "$f" | awk '{print $1}')
    case "$bn" in
        boot.img)      echo "SHA256_BOOT=\"$sha\"" >> "$MANIFEST" ;;
        rootfs.sqsh)   echo "SHA256_ROOTFS=\"$sha\"" >> "$MANIFEST" ;;
        modules.sqsh)  echo "SHA256_MODULES=\"$sha\"" >> "$MANIFEST" ;;
        firmware.sqsh) echo "SHA256_FIRMWARE=\"$sha\"" >> "$MANIFEST" ;;
    esac
done

rm -f "$OUT_ZIP"
(cd "$STAGING" && zip -0 -r "$OLDPWD/$OUT_ZIP" .)
sha256sum "$OUT_ZIP" | tee "$OUT_ZIP.sha256"
ls -lh "$OUT_ZIP"
