#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
app="${TB_KEYBOARD_APP:-$here/build/TrackerBoy Keyboard.app}"
mkdir -p "$app/Contents/MacOS"
clang -std=gnu11 -fobjc-arc -Wall -Wextra -Werror -mmacosx-version-min=10.15 \
  -framework Cocoa -framework ApplicationServices -framework CoreMIDI \
  "$here/TrackerBoyKeyboard.m" "$here/keyboard_core.c" -o "$app/Contents/MacOS/TrackerBoy Keyboard"
cat > "$app/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>TrackerBoy Keyboard</string>
<key>CFBundleIdentifier</key><string>com.johnny.trackerboy.keyboard</string>
<key>CFBundleName</key><string>TrackerBoy Keyboard</string>
<key>CFBundleDisplayName</key><string>TrackerBoy Keyboard</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>0.4.0</string>
<key>CFBundleVersion</key><string>4</string>
<key>NSHighResolutionCapable</key><true/>
<key>LSMinimumSystemVersion</key><string>10.15</string>
</dict></plist>
PLIST
codesign --force --sign - --identifier com.johnny.trackerboy.keyboard "$app" >/dev/null 2>&1
printf 'Built %s\n' "$app"
