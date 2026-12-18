# DiRT test build (no low-address patch)

The DiRT test artifact contains `autorun-dirt-test.zip`. Extract that ZIP at the
root of the SD card. It installs only into `switch/winetest/`, not
`switch/wine/`. The test launcher does not offer Quick setup. After the initial manual install
of a build with **Check for test update**, use that action in **Settings → System**
for later builds. It accepts only Winetest prereleases and verifies the ZIP
against GitHub's digest before installing into the test directory. If asked to
restart from HOME, open your test forwarder, not the main Autorun icon.

Logs stay on the SD card. Review `switch/winetest/logs/DiRT.log` and
`autorun_runtime.log` before sharing; they can contain game paths and arguments.

1. Open `switch/winetest/wine-nx-runtime.nro` from Homebrew Menu with full
   application memory. In the test launcher, install **Windows DLLs** in
   **Settings → System**; they are not bundled in the ZIP.
2. To keep game-local settings and saves separate as well, copy the DiRT
   folder to `switch/winetest/drive_c/DiRT-Test/`, then add the copied
   `DiRT.exe` to the test library. Name the library entry **DiRT Test**.
3. In `DiRT.wine-nx.txt` next to the copied EXE, set `large-address-aware=1`
   and `compact-native-window=1`. Create a **32-bit, no alias** game forwarder
   from that library entry and use it from HOME. Its title ID includes the
   test runtime's path; it does not replace the normal game forwarder.
4. Check `switch/winetest/logs/DiRT.log` for the compact window message and
   whether the `0x28000000` reservation still fails.

To remove the test, uninstall its game forwarder and delete `switch/winetest/`.

## Upload logs to the GitHub inbox

**Settings → System → Upload logs** sends all regular files directly in the
Winetest `logs/` folder, without truncation, after one public-sharing confirmation.
It does not read `switch/wine`, save data or settings. The ZIP and uncompressed
input are each capped at 64 MiB; an oversized set is rejected rather than cut.
Local logs are left untouched. The upload uses HTTPS without redirects.

One-time deployment is required. Deploy `horizon-wine/tools/log-inbox/` as a
Cloudflare Worker using its `wrangler.toml`. Configure `GITHUB_RELEASE_TOKEN`
as a Worker secret with release write access to `berlint-hub/autorun`, and
`UPLOAD_KEY` as a separate random secret (at least 32 ASCII characters). Never
put the GitHub token on the SD card. The Worker targets only the existing
`winetest-log-inbox` release. On the SD card put:

- `switch/winetest/config/log-upload-url.txt`: the deployed HTTPS Worker URL ending in `/logs`.
- `switch/winetest/config/log-upload-key.txt`: the Worker upload key, not the GitHub token.

The two files are configured once. On success the latest ZIP appears in the
[GitHub inbox](https://github.com/berlint-hub/autorun/releases/tag/winetest-log-inbox).
If more than one managed asset remains after overlapping uploads or a cleanup
failure, use the greatest timestamp in `winetest-logs-<timestamp>-<id>.zip`.
Failed uploads do not delete existing assets. Uploaded logs are public; only
share logs you are comfortable publishing.
