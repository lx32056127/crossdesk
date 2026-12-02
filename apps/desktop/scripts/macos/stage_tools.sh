#!/usr/bin/env bash
set -euo pipefail

tools="$1"
macos="$2/MacOS"
resources="$2/Resources"

# Keep executables in MacOS and seal scripts, licenses and npm data as resources.
install -m 0755 "$tools/crossdesk-cli" "$tools/crossdesk-mcp" "$macos/"
cp -R "$tools/mcp" "$tools/platform-tools" "$resources/"
for tool in mcp/node platform-tools/adb; do
    name="${tool##*/}"
    mv "$resources/$tool" "$macos/$name"
    ln -s "../../MacOS/$name" "$resources/$tool"
done
# The staged MCP package finds its native CLI relative to dist/main.js.
ln -s ../MacOS/crossdesk-cli "$resources/crossdesk-cli"
