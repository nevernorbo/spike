#!/usr/bin/env bash
# Installs Spike from the disk image the way a user does, lets it hear a sentence, and opens its settings.
set -euo pipefail
hdiutil attach -quiet -mountpoint /tmp/image dist/Spike.dmg
ls -l /tmp/image
cp -R /tmp/image/Spike.app /Applications/
hdiutil detach -quiet /tmp/image
codesign --verify --strict /Applications/Spike.app
spike=/Applications/Spike.app/Contents/MacOS/spike

open /Applications/Spike.app
sleep 5
pgrep -fl "$spike"
screencapture -x dist/mac.png || true
"$spike" settings 2> settings.txt &
sleep 3
url=$(grep -o 'http://.*' settings.txt)
curl -fsS "${url}settings" | grep -q '"system":"mac"'
curl -fsS --data-raw '{"hotkey":"ctrl+alt+j","languages":["en"],"names":[],"push_to_talk":"f9","free_memory":true,"free_after":1}' "${url}settings" | tee saved.txt
grep -q '"running":true' saved.txt
screencapture -x dist/mac-settings.png || true
"$spike" quit
sleep 2
if pgrep -f "$spike\$"; then echo "Spike is still running"; exit 1; fi

models="$HOME/Library/Application Support/Spike"
mkdir -p "$models"
at=$(sed -n 's/^const MODELS_AT: str = "\(.*\)"/\1/p' models.blood)
for f in en-ru-uk.tzf silero_vad.onnx; do curl -fsSL "$at/$f.gz" | gunzip > "$models/$f"; done
say -o said.wav --data-format=LEI16@16000 "The weather is beautiful today, and I would like to go for a walk."
"$spike" hear said.wav en | tee heard.txt
grep -qi 'beautiful today' heard.txt
