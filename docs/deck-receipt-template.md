# MappyHour Deck receipt

Copy this file to the private receipt location named in the maintainer
workflow, then fill one value per fixed word from the session. This tracked
copy carries the words only, never a private value.

artifact archive_sha256=<64 hex> module_sha256=<64 hex> info_sha256=<64 hex>
revision=<40 hex or unknown>
frontend retroarch_flatpak_commit=<64 hex or unknown> version=<token>
launcher=<direct or es-de or retrodeck> version=<token>
firmware sizes=4096,1024
content size=8192
title=<observed or not-observed>
gameplay=<observed or not-observed>
keypad_step=<observed or not-observed>
keypad_press=<observed or not-observed>
pause=<observed or not-observed>
quit=<returned or not-returned>
relaunch=<observed or not-observed>
audio=<heard or not-heard>
silent_control=<silent or not-silent>

not observed:
- real-hardware comparison (no original hardware)
