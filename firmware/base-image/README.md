# Base image

Unmodified upstream firmware (`base/`, commit 463bd2a) built for the Waveshare
ESP32-S3-Touch-AMOLED-1.75 with profile `s3n`. It holds no SDK token or Wi-Fi details.

Flash it with `scripts/flash-base.sh`.

Known problem: on this board its chat can't start, because a task needs an 8 KB
stack and the largest free internal block is 7.5 KB. Pairing still works. The
Tamagotchi gadget fixes it with `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=2048`.
