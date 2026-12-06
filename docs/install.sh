#!/bin/sh
# Install or update the latest nightly build of bro (Linux x64 / macOS arm64).
#
# Usage:
#   curl -fsSL https://wlejon.github.io/bro/install.sh | sh
#
# Environment overrides:
#   BRO_INSTALL_DIR  where the extracted bro bundle lives (default: ~/.local/share/bro/nightly)
#   BRO_BIN_DIR      where CLI symlinks/wrappers are placed (default: ~/.local/bin)

set -eu

OS="$(uname -s)"
ARCH="$(uname -m)"

case "$OS" in
    Linux)
        case "$ARCH" in
            x86_64|amd64) ASSET="bro-linux-x64.zip" ;;
            *)
                echo "bro: unsupported Linux architecture '$ARCH' (nightly builds target x86_64)." >&2
                exit 1
                ;;
        esac
        ;;
    Darwin)
        # Allow Rosetta shells running on Apple Silicon.
        if [ "$ARCH" != "arm64" ] && [ "$(sysctl -n hw.optional.arm64 2>/dev/null || echo 0)" != "1" ]; then
            echo "bro: macOS nightly builds target Apple Silicon (arm64). See BUILDING.md to build on Intel." >&2
            exit 1
        fi
        ASSET="bro-macos-arm64.zip"
        ;;
    *)
        echo "bro: unsupported OS '$OS'. On Windows, run:" >&2
        echo "  irm https://wlejon.github.io/bro/install.ps1 | iex" >&2
        exit 1
        ;;
esac

URL="https://github.com/wlejon/bro/releases/latest/download/${ASSET}"
INSTALL_DIR="${BRO_INSTALL_DIR:-$HOME/.local/share/bro/nightly}"
BIN_DIR="${BRO_BIN_DIR:-$HOME/.local/bin}"

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/bro-install.XXXXXX")"
cleanup() { rm -rf "$TMP_DIR"; }
trap cleanup EXIT INT TERM

ZIP_PATH="$TMP_DIR/$ASSET"
echo "Downloading $URL ..."
if command -v curl >/dev/null 2>&1; then
    curl -fL --progress-bar "$URL" -o "$ZIP_PATH"
elif command -v wget >/dev/null 2>&1; then
    wget -q --show-progress "$URL" -O "$ZIP_PATH"
else
    echo "bro: curl or wget is required to download bro." >&2
    exit 1
fi

EXTRACT_DIR="$TMP_DIR/extract"
mkdir -p "$EXTRACT_DIR"
echo "Extracting..."
if [ "$OS" = "Darwin" ] && command -v ditto >/dev/null 2>&1; then
    ditto -x -k "$ZIP_PATH" "$EXTRACT_DIR"
elif command -v unzip >/dev/null 2>&1; then
    unzip -q "$ZIP_PATH" -d "$EXTRACT_DIR"
elif command -v bsdtar >/dev/null 2>&1; then
    bsdtar -xf "$ZIP_PATH" -C "$EXTRACT_DIR"
else
    echo "bro: unzip (or ditto/bsdtar) is required to extract $ASSET." >&2
    exit 1
fi

# Descend into the zip's top-level bro-nightly-* directory.
TOP_DIR=""
for entry in "$EXTRACT_DIR"/*; do
    if [ -d "$entry" ]; then
        TOP_DIR="$entry"
        break
    fi
done
if [ -z "$TOP_DIR" ]; then
    echo "bro: unexpected archive layout in $ASSET." >&2
    exit 1
fi

mkdir -p "$(dirname "$INSTALL_DIR")" "$BIN_DIR"
rm -rf "${INSTALL_DIR}.new"
mv "$TOP_DIR" "${INSTALL_DIR}.new"
rm -rf "$INSTALL_DIR"
mv "${INSTALL_DIR}.new" "$INSTALL_DIR"

if [ "$OS" = "Darwin" ]; then
    xattr -dr com.apple.quarantine "$INSTALL_DIR" 2>/dev/null || true
    cat > "$BIN_DIR/bro" <<EOF
#!/bin/sh
exec "$INSTALL_DIR/Bro.app/Contents/MacOS/bro" "\$@"
EOF
    chmod +x "$BIN_DIR/bro"
else
    ln -sf "$INSTALL_DIR/bro" "$BIN_DIR/bro"
fi

for tool in bro-headless bro-ctl bro-server bromux; do
    if [ -x "$INSTALL_DIR/$tool" ]; then
        ln -sf "$INSTALL_DIR/$tool" "$BIN_DIR/$tool"
    fi
done

echo ""
echo "Installed bro to: $INSTALL_DIR"
echo "Commands linked in: $BIN_DIR"

case ":${PATH:-}:" in
    *":$BIN_DIR:"*) ;;
    *)
        echo ""
        echo "Add bro to your PATH (or restart your shell after adding to ~/.bashrc / ~/.zshrc):"
        echo "  export PATH=\"$BIN_DIR:\$PATH\""
        ;;
esac

echo ""
echo "Try it now:"
echo "  bro                                   # open the project manager"
if [ -d "$INSTALL_DIR/workshop" ]; then
    echo "  bro \"$INSTALL_DIR/workshop\"          # browse 90+ games, tools & demos"
fi
echo "  bro --init hello && bro hello         # create and run your first app"
echo "  bro --list-templates                  # see all starter templates"
echo ""
echo "Offline API docs & agent guide: $INSTALL_DIR/docs/  ($INSTALL_DIR/AGENTS.md)"
