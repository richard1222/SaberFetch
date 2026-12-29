# SaberFetch

SaberFetch v1.00 - by Richard (Saber)

WHAT IT IS
SaberFetch is a file downloader that runs right on your PS3. Give it a URL and the file downloads straight to your console - no PC middleman, no FTP shuffle. Point it at a PKG and it lands in your packages folder ready to install.

WHAT IT DOES
- Add a URL with the on-screen keyboard, or queue a whole list at once from a links.txt file in the app's folder - the queue runs in order, one file at a time.
- Live progress while downloading: progress bar, percent, MB downloaded, and transfer speed.
- Resume interrupted downloads: a partial file is kept as .part and the next attempt picks up where it left off instead of starting over.
- Destination picker: /dev_hdd0/packages (the default - PKGs land ready to install), /dev_hdd0/downloads, or USB.
- Circle cancels a download and keeps the partial file for later; a failed entry stays in the list with the reason it failed, and Square re-queues it.
- A log in the app's folder records what downloaded, what failed, and why.

WHY IT'S BETTER
- The console downloads for itself - grab homebrew, updates, and files directly, without moving them through a PC first.
- Resume is verified against the server's own responses, so a dropped connection doesn't cost you the whole file - and a server that answers wrong is refused instead of corrupting your download.
- Honest failures: entries don't vanish or pretend to finish - you see the reason, and the partial file is kept for resume.

Requirements: PS3 with CFW or HEN and an internet connection.

## Build

PSL1GHT + libcurl + SDL2 (PS3 toolchain).

- `make pkg` - build the PKG
- `make host-test` - run the host test suite (fetch core + live download-engine tests)

## Credits

by Richard (Saber)

## Community

- Discord server: https://discord.gg/kxjXMva2NG
- Discord: unosdoppleganger

Contributors: Saber (Muse) — contributor
