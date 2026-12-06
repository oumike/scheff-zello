### Added
- Over-the-air updates. Settings and the web config's new Firmware update section show the installed version and check this project's GitHub releases (shortly after Wi-Fi connects, then daily, or on demand). Installing is always your choice: the update downloads straight from GitHub, its signature is checked before it is used, and if the new firmware doesn't start properly the device goes back to the previous one. Settings and channels are kept.
- `scripts/build-upload-monitor.sh --cardputer-zero` (`-Z`) builds the CardputerZero app and installs it over ssh.

### Changed
- New flash layout with two app slots, needed for over-the-air updates. **Install this release once over USB or with the web flasher**; later releases can then be installed from the device. Saved settings and the channel list stay where they were and are kept.
- The CardputerZero app is unchanged and still updates from its app store.
