#!/usr/bin/env sh
set -eu

REPO="AchillesOrg/AchSH"
BIN_NAME="achsh"
INSTALL_DIR="${INSTALL_DIR:-$HOME/.local/bin}"
REPO_URL="https://hub.mandrusia.tech/$REPO.git"

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "Cloning $REPO..."
git clone --depth 1 "$REPO_URL" "$TMP_DIR/repo" >/dev/null 2>&1

echo "Building $BIN_NAME..."
make -C "$TMP_DIR/repo" >/dev/null

mkdir -p "$INSTALL_DIR"
rm -f "$INSTALL_DIR/$BIN_NAME"
cp "$TMP_DIR/repo/build/$BIN_NAME" "$INSTALL_DIR/$BIN_NAME"
chmod +x "$INSTALL_DIR/$BIN_NAME"

echo "Installed $BIN_NAME to $INSTALL_DIR/$BIN_NAME"
case ":${PATH}:" in
  *":$INSTALL_DIR:"*) ;;
  *)
    echo ""
    echo "Add $INSTALL_DIR to your PATH:"
    echo "  export PATH=\"$INSTALL_DIR:\$PATH\""
    ;;
esac
