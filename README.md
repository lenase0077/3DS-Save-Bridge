# SaveBridge 
<img width="48" height="48" alt="icon-48" src="https://github.com/user-attachments/assets/ee14a6cc-d5a2-423e-8693-aa1e6fc2dfba" />

SaveBridge synchronizes save folders between a modded Nintendo 3DS and a PC on the same local network.

The 3DS never connects to a cloud provider. The PC runs the companion server and keeps a mirror of each configured folder. During a sync, the newest version of every file wins. Files are never deleted automatically.



## Important: choose dedicated folders

SaveBridge synchronizes **every regular file and subfolder** found inside each configured folder. It does not detect or filter save-file extensions.

Do not add broad locations such as `/roms/nds`, `/3ds`, or the SD card root unless every file in that location is intended to be mirrored to the PC. A dedicated folder per game or emulator keeps the backup focused and transfer plans small.

For `nsd-gba`, change its save path to a dedicated location before adding it to SaveBridge, for example `/saves/nsd-gba`. Then configure only that dedicated folder in SaveBridge instead of a parent folder that also contains unrelated games or data.

## Requirements

- New Nintendo 3DS / 2DS with Luma3DS and homebrew access.
- Both devices connected to the same trusted LAN.
- A PC with the companion server running.
- `devkitPro` and `libctru` only to build the 3DS client.

## Quick start

1. Build and start the PC application.
2. Choose a PC backup folder and start the server.
3. Enter the shown PC IP address on the 3DS.
4. Add only the dedicated save folders you want to back up.
5. Press `A` on the 3DS to synchronize.

## PC application

```powershell
powershell -ExecutionPolicy Bypass -File .\build-windows.ps1
```

Run `dist\savebridge-gui.exe`. It is built next to `savebridge-server.exe` automatically.

1. Choose the folder where PC backups will be stored.
2. Press **Start server**.
3. Copy the local IP shown by the application.

The server stores each 3DS folder under the selected backup folder. Allow TCP port `38521` when Windows Firewall asks for permission on a private network.

The selected PC backup folder is remembered in `%LOCALAPPDATA%\SaveBridge\settings.ini` and restored the next time the application opens.

During a transfer, the application shows the direction, current file, file progress, and aggregate progress for the synchronization plan.

<img width="516" height="508" alt="image" src="https://github.com/user-attachments/assets/76652c52-e67e-4a65-b052-3999d0d607ea" />


## 3DS application

Copy the built `.3dsx` to `sdmc:/3ds/savebridge/savebridge.3dsx` and open it through Homebrew Launcher.

1. Press `L` and enter the IP shown by the PC application.
2. Review the default `nds-saves` folder, which points to `/roms/nds/saves`, the normal TWiLight Menu++ save location.
3. Press `X` to browse the SD card and add dedicated save folders. The app assigns their internal names automatically.
4. Use `Up` and `Down` to select a configured folder, then press `Y` to remove it if needed.
5. Press `A` to synchronize every configured folder.

Press `B` during a synchronization to cancel it. Files already completed remain in place, and an incomplete file is not committed over its existing copy. Configuration is saved automatically on the SD card.

The upper screen is used for menus. During a sync, the lower screen shows the current file and total transfer progress. Folder browsing shows 20 entries at a time; use `Up` and `Down` to change pages.

## Sync behavior

- The PC and 3DS exchange a manifest of file paths, sizes, and modification times.
- Every regular file in the configured folders is considered, including files in nested subfolders.
- For each path, the newest file is copied to the other device.
- Equal timestamps leave both copies untouched.
- Missing files are copied from the device where they exist.
- Deletions are deliberately not propagated. This makes the first version safe for save data, but stale files need manual cleanup.

SaveBridge uses an unencrypted local TCP connection without an account or password. Use it only on a trusted private network; do not expose the port to the Internet.
