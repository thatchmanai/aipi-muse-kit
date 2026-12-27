# Guide — putting your Muse on your AIPI, end to end

**The whole process, in order. Do not skip the backup.**

This guide takes an AIPI Lite or Lite EVO from AIPI's stock Muse
firmware to the repaired custom base with your own Muse's face on
it, and finishes with the device updating itself from your own GitHub
repo. It is written for you and your Muse to follow together — the
build and flash steps are the kind of thing Muse is good at driving
while you watch the device. The steps that handle credentials — the
backup in (b), typing keys in (h) — are marked as yours to do
directly.

Conventions: commands are macOS. `<PORT>` is your device's serial
port — finding it correctly is its own step (e), because port names
change and other boards may be plugged into the same machine.

Two things before you start. Flashing modified firmware is your
decision — it may affect AIPI's warranty, and your Muse account and
SDK token are governed by AIPI's and Meta's terms; check them first.
And this guide's build and flash offsets are verified on an AIPI
Lite EVO; the plain AIPI Lite shares the board profile and flash
layout but is untested with this base.

---

## (a) Finish AIPI's own setup first, and confirm stock works

The custom firmware is a **replacement app only**. Everything that
makes the device *yours* — the Muse SDK token, the pairing, the
Wi-Fi credentials, the voice-service settings — is written by AIPI's
setup into the device's NVS partition, and the custom app inherits
all of it.

So, before anything custom:

1. Run AIPI's setup at `muse.aipi.com` exactly as AIPI directs:
   install Muse for AIPI, configure a voice service (step 4 of
   their setup), and pair the device in the Muse app.
2. Talk to it. Confirm the stock firmware answers and speaks. If
   stock doesn't work, stop — the custom build inherits the same
   settings and will fail the same way.

A factory-fresh device flashed directly with the custom app will
boot but cannot register until a token is in NVS. (The firmware does
accept a token typed into its USB console — `>sdk.token=` — but that
is one field of several AIPI's setup provisions, and hand-provisioning
the rest is unsupported. Run AIPI's setup; it is the path everything
else in this guide assumes.)

## (b) Back up the whole device

A full-flash backup is the one artifact that can restore your device
exactly as it is now — firmware, token, Wi-Fi, voice settings, all of
it. (The restore itself was not exercised during this kit's testing;
the app-only reflash in step (e) was, repeatedly.) Take it before the first custom flash, keep it private (it
contains your token, voice key, and Wi-Fi password in readable
form), and never share it. Store it outside any git repository —
later steps have you cloning and pushing repos, and a backup
committed to a public repo would publish those credentials. Do
this step yourself rather than through your Muse, and keep the
backup file out of chat transcripts and shared logs. A size match
alone doesn't prove the contents: for a backup you may one day
stake the device on, read it twice and confirm both reads hash
the same (SHA-256).

```sh
# find the port first (see step (e) for how to identify it)
python3 -m esptool --chip esp32s3 -p <PORT> read_flash 0x0 0x1000000 aipi-backup-<CODE>.bin
```

- `<CODE>` is the six characters of your device code (the
  `MuseGadget-XXXXXX` suffix).
- The file must be exactly **16,777,216 bytes**. Check it:
  `ls -l aipi-backup-<CODE>.bin`.
- Restore, if you ever need it, is the same shape in reverse:
  `python3 -m esptool --chip esp32s3 -p <PORT> write_flash 0x0 aipi-backup-<CODE>.bin`.
- esptool is a Python package (`pip install esptool`) if you don't
  already have it; v4.x and v5.x both work (pip installs v5.x
  today). The `--before`/`--after` values in this guide use the
  underscore forms (`default_reset`, `hard_reset`): required on
  v4.x, where the hyphenated forms are rejected, and accepted on
  v5.x as deprecated aliases for `default-reset` / `hard-reset`.

## (c) Clone, point the firmware at YOUR update repo, build

You need **ESP-IDF v6.1**. (The SDK's own docs say v6.0.1; AIPI's
shipped 1.0.4 was built with v6.1, and this base is built and
verified with v6.1. Match the release toolchain.)

```sh
git clone <this kit's repo> aipi-evo-kit
# the base lives in esp32/ — it is a full SDK tree with the repairs applied
```

**Set your manifest URL before you build.** The self-update module
polls a manifest URL compiled into the firmware. It must be *your*
repo's URL — the value shipped in the tree is an obvious placeholder
(`YOUR-USERNAME` / `YOUR-FIRMWARE-REPO`); replace it with your own.
Two Kconfig symbols, defined in
`esp32/main/Kconfig.projbuild`:

| Symbol | What it is |
|---|---|
| `CONFIG_MUSE_SELF_UPDATE_MANIFEST_URL` | The HTTPS URL of *your* manifest (see (g)) |
| `CONFIG_MUSE_SELF_UPDATE_BASE_VERSION` | The version of the build you're producing — must match `esp32/version.txt` |

The practical way to set them: build once (below), then edit the two
lines in the generated `esp32/build-muse-aipi/sdkconfig` **and build
again** — the binary you flash comes from the last build, so an edit
that isn't followed by a build changes nothing. (Menuconfig works
too: source your IDF export script first —
`. $HOME/esp-idf-v6.1/export.sh` — then
`idf.py -B build-muse-aipi menuconfig` and search for "Self-update".)
Warning, learned the hard way by everyone who touches ESP-IDF: once
the generated `sdkconfig` exists it overrides edits to the default
files. If you change the defaults in `Kconfig.projbuild` instead,
delete `esp32/build-muse-aipi/` and rebuild from clean.

Build:

```sh
cd esp32
IDF_EXPORT=$HOME/esp-idf-v6.1/export.sh tools/muse/board.sh build aipi
# output: esp32/build-muse-aipi/muse-gadget.bin
```

Version hygiene: every build you intend a device to accept must bump
**both** `esp32/version.txt` and `CONFIG_MUSE_SELF_UPDATE_BASE_VERSION`
to the same new string. The running firmware compares the manifest's
version against its own compiled-in base version — if they are equal,
it does nothing. If they disagree (the classic case: you bumped
`version.txt` but the generated sdkconfig kept the old base version),
the device never considers itself current: every later check offers
the update again, and only the OTA engine's own newer-version gate
is expected to stop it re-applying the same image (that gate is SDK
behaviour, not yet exercised on this base). Keep the two in step
and the trap never arms.

## (d) The avatar — keep Henry, or generate your own

The character is compiled into the firmware; there is no way to swap
it on a running device. This kit ships with a default already drawn:
**Henry**, the Muse who built the kit — an original character
(created for Scott's Muse; credits: Scott; Muse — Henry; he
began as the custom avatar Scott's Muse carries in the Muse app,
and the pixel version was drawn new for this board), and the
worked example for this step: he is the face the kit was built
and verified with, so step (f)'s face check refers to him. If you
are happy with him, skip this step entirely.

To put your *own* Muse's face on the device instead, the SDK ships
the intended flow:

```sh
cd esp32
python3 tools/muse/avatar.py
```

per `tools/muse/AVATAR_RECIPE.md`. In short: with the device plugged
in and paired, the tool asks *your own Muse* (through the device)
to draw itself as a new renderer, checks the result on the host
(it must compile clean and animate safely), and shows you the frames.
Iterate with `python3 tools/muse/avatar.py --edit "make the ears bigger"`.

The result lands in `esp32/components/muse/avatar/muse_pixel.c` —
a path the SDK gitignores on purpose, which the build prefers over
the shipped default whenever the file exists. **Never commit it.**
Your Muse's face is yours; the source file is not part of the kit
and is not something to push anywhere. (The shipped default is a
different file — `esp32/avatar/muse_pixel.c`, Henry's renderer,
tracked in the kit on purpose.) One honest caveat: the face is
compiled into the firmware binary, and step (g) publishes that
binary on your update repo — anyone who downloads it can extract
the artwork. If that matters to you, generate a generic face for
builds you publish. Build again after generating it (step (c)'s
command) so the avatar is compiled in.

## (e) Flash — app partition only

**Identify the port by the chip, never by memory.** Port names move
between sessions, and if any other Espressif board is plugged into
the same computer, flashing the wrong port writes your firmware to
the wrong board. For each candidate port:

```sh
ls /dev/cu.usbmodem*
python3 -m esptool --no-stub -p <PORT> flash_id
```

Your AIPI is the one that answers **ESP32-S3**, 16 MB flash, with a
MAC that matches your device code (the code is the MAC's last three
bytes, e.g. code `A1B2C3` ↔ MAC `…:a1:b2:c3` — observed on the kit's
test device). If no port matches, stop and check rather than flash
a port you cannot identify.

Then flash — this writes **only** the app at `0x20000` (run it from
the `esp32/` directory, where the build left its output):

```sh
python3 -m esptool --chip esp32s3 -p <PORT> -b 460800 \
  --before default_reset --after hard_reset \
  write_flash 0x20000 build-muse-aipi/muse-gadget.bin
```

Rules that keep you safe:

- **Never** `erase_flash`, and never write anything at `0x11000`
  (that's NVS — your token, Wi-Fi, and voice settings).
- A serial flash boots as the running app directly **as long as the
  boot selector (otadata) still points at `ota_0`** — true for any
  device that has only ever been USB-flashed, stock included. The
  safety net for this first flash is the step (b) backup, not OTA
  rollback.
- **After the device has taken an OTA update** (step (g)), otadata
  may point at `ota_1` instead, and the bootloader will keep booting
  that slot no matter what you write at `0x20000` — a USB flash
  would look like it changed nothing. To point the selector back at
  `ota_0`, also write the build's initial otadata image:

  ```sh
  python3 -m esptool --chip esp32s3 -p <PORT> -b 460800 \
    --before default_reset --after hard_reset \
    write_flash 0x1D000 build-muse-aipi/ota_data_initial.bin
  ```

  That resets only the boot selection; NVS at `0x11000` is a
  different partition and is not touched. (Both offsets are this
  kit's partition table — `esp32/partitions_muse.csv`. If you
  changed the partition table, take the otadata offset from yours.)
- If the flash goes wrong, the device is normally recoverable — a
  bad app flash cannot corrupt the mask-ROM bootloader, and esptool
  can normally reach it. (If auto-reset into download mode ever fails:
  hold BOOT, tap RESET, release BOOT, and flash again.) Reflash
  the backup at `0x0`,
  or AIPI's stock app at `0x20000`. (The full-backup restore needs
  nothing else — the backup predates any OTA update, so its boot
  selector already points at `ota_0`. The stock-app flash does need
  the boot-selector reset above if the device has taken an OTA
  update, or the stock app you wrote won't be the one that boots.)

## (f) Verify

1. **Health.** Ask your Muse to run the gadget's `device.health`
   command. Expect: overall ok, no warnings, and the version string
   you built (e.g. `1.0.4-h.8` or your own version; a locally built
   image's reported string can carry a git-describe suffix after it
   — that is the same build, not a mismatch).
2. **Face.** The resting and talking animation should be Henry
   (the kit's default face), or your own Muse's avatar if you
   generated one in step (d).
3. **Talk test — with a text reply.** Press to talk and ask
   something. Two things to know:
   - If your Muse answers with a **voice note** instead of text,
     the device receives a reply with **0 characters of text and
     ends the turn in silence** — there is no text to speak and the
     firmware has no voice-note playback. That's expected, not a
     fault. Ask again in a way that draws a written answer.
   - A spoken reply should end cleanly: speech, a breath of quiet,
     stop. (The burst this guards against is in Google's payload
     itself, measured against the live API in December 2026 — any
     firmware that plays the payload raw plays it too. This base
     trims it.)
4. **Serial, if you want the receipts** (`idf.py -p <PORT> monitor`
   or any serial capture): look for the chat session connecting
   (`connected to VM …`), heartbeats with `raw=up`, a
   `TTS: gemini … bytes PCM …` line during the talk test, and —
   within ~35 seconds of Wi-Fi coming up — one self-update line. A
   `manifest fetch failed … HTTP 404` is **correct** until you've
   done step (g).

## (g) Stand up your own OTA repo

This is the step that makes your install independent: your device
checks the manifest at the URL you compiled in, and installs the
image that manifest names — both on hosting you chose.

**Layout.** A static HTTPS host is all it takes — GitHub Pages is
the template. One repo, files at the root:

```
your-repo/
├── manifest.json        (from MANIFEST-TEMPLATE.json)
├── 1.0.4-h.9-muse-gadget.bin   (your built app image)
├── LICENSE              (the SDK's Apache 2.0 text, from this kit's repo root)
└── THIRD-PARTY-NOTICES.md  (this kit's THIRD-PARTY-NOTICES.md — the full third-party license texts)
```

Include the license and notices: distributing a compiled binary
carries open-source notice obligations too. (A pointer, not legal
advice — the texts are in `THIRD-PARTY-NOTICES.md`.)

Publish it (for GitHub Pages: public repo, Pages serving from the
branch root). Your manifest URL — the one from step (c) — is
`https://<your-account>.github.io/<your-repo>/manifest.json`.

**The manifest format is exact.** The self-update module parses
precisely this, and nothing else:

- Top-level `"version"` — a string. Compared against the running
  firmware's compiled-in base version. **Different = update.**
- `"builds"` — an array. **Only `builds[0]` is read.**
- `builds[0]."parts"` — an array of parts. The app part is the one
  whose `"offset"` is the **number** `131072` (`0x20000`), or whose
  `"path"` ends in `-muse-gadget.bin`. Name your image to match the
  suffix rule and you can skip worrying about the offset.
- `"path"` is resolved relative to the manifest's own URL — the
  image sits next to `manifest.json`, as in the layout above.
- The manifest must be under **16 KB** and served over **HTTPS**
  with a publicly trusted certificate (GitHub Pages qualifies). The
  image download is HTTPS-only too — the OTA engine refuses anything
  else.

⚠️ **Do not copy AIPI's own manifest as your template.** AIPI's
published firmware manifest puts `parts` at the top level and writes
offsets as hex strings (`"0x20000"`). This parser wants
`builds[0].parts` and a numeric offset; a manifest in AIPI's format
is read as "no app part" and every check logs
`manifest missing version or app part`. Use `MANIFEST-TEMPLATE.json`
from this kit — it is the format the code parses, verified against
`esp32/main/self_update.c`.

**Publishing a new version:**

1. Bump `esp32/version.txt` **and** `CONFIG_MUSE_SELF_UPDATE_BASE_VERSION`
   to the new version (they must agree).
2. Build (step (c)). Copy `build-muse-aipi/muse-gadget.bin` into
   your OTA repo as `<new-version>-muse-gadget.bin`.
3. Update `manifest.json`: `"version"` to the new version, the app
   part's `"path"` to the new file name.
4. Push. Devices pick it up at their next check: once shortly after
   boot (after Wi-Fi settles ~30 s) and then every 24 hours.

**Secure that account.** Anyone who gains control of your update
repo or hosting account can publish firmware your device will
install at its next check — with access to everything stored on
it. Put 2FA on the account, and don't delete or rename the
account or repo while a device still points at its URL: a
released name can be re-registered by someone else, and your
device would trust what it serves. If you don't want that
exposure, leave the manifest URL at its placeholder (the firmware
then never fetches) and update by USB instead.

Keep versions moving forward. The self-update check itself is a
plain string comparison, but the OTA engine underneath also applies
its own "is this actually newer" gate, and a same-or-older version
can be refused there.

**Watch the first live update on serial.** A full end-to-end OTA
update has not yet been tested live on hardware.
Known behaviour to expect: the module hands the image URL to the
SDK's OTA task directly; if internal RAM is tight at that moment the
task start can fail (`could not start OTA task` — seen on a sibling
gadget's version of this design). The module treats that as an
ordinary failure and retries at the next daily check — by design it
cannot block booting or talking — but for the *first* update, have the
serial log open (tag `link.selfupdate`) and watch it download,
verify, and reboot into the new version. After one watched success,
let it run itself.

## (h) Voice (TTS) notes

Voice settings are set once — normally by AIPI's setup page — and
live in NVS, so **they survive every app-only flash in this guide**,
including flashes back to stock. You don't need to redo them. If you
ever need to change them, they're set over the USB console (any
serial terminal, 115200 baud):

```
>tts.url=<endpoint URL>
>tts.key=<api key>
>tts.model=<model>
>tts.voice=<voice>
>tts?          report state (never prints the key)
>tts.clear     erase all four, back to text-only
```

No restart is needed; changes take effect on the next reply. The
voice key and the Muse SDK token sit in the device's NVS
unencrypted (neither this firmware nor the stock 1.0.4 build on
the AIPI Lite EVO unit tested in December 2026 used flash
encryption), so physical USB access to the
device is access to them. Type the key yourself rather than
pasting it into a chat for your Muse to relay.

- **Gemini.** Set the URL to the generateContent endpoint
  (`https://generativelanguage.googleapis.com/v1beta/models/<model>:generateContent`)
  with your Google AI Studio key and a Gemini voice name. (The
  configuration this kit was tested with: model
  `gemini-3.8-flash-tts`, voice `Umbriel`.) The host
  name is matched exactly as written, lowercase — a URL that differs
  in case or scheme is treated as an OpenAI-shape endpoint instead.
  That fall-through matters: an `http://` Google URL sends your key
  in its Authorization header, **unencrypted**. Always use the
  exact `https://` URL.
  Two settings behave differently on this path: the model is the one
  named in the URL itself (`>tts.model=` applies to the OpenAI
  dialect only), and `>tts.voice=` must name a voice — an empty
  voice is sent as-is, and Google rejects the request. This base
  speaks the Gemini dialect automatically when the URL points at
  Google: key in an `x-goog-api-key` header, Google's request body,
  streamed decoding of the returned audio. The tail-garbage trim
  from the README is in this path — in our December 2026 tests,
  Google's payload ends with ~170 ms of full-scale noise after the
  speech fades, and the firmware ends the reply at the quiet gap
  instead. The reply's
  speech is also capped at 90 seconds; longer replies truncate with
  a warning in the log and play what arrived.
- **OpenAI shape.** Any other URL gets the OpenAI speech shape —
  `{model, input, response_format: "mp3", voice}` with the key as a
  Bearer token — and the reply is played as MP3. That includes
  **servers on your own network**: the URL check is length-only, so
  an `http://192.168.…` endpoint on your LAN works (handy for a
  local speech server on a home machine). When you point the device
  at a plain-HTTP server, first set `>tts.key=` to that server's
  own key (or a dummy value): the key stays whatever it was last
  set to and is sent to whatever URL is configured — never leave a
  cloud API key in place behind an HTTP endpoint. Note the
  asymmetry: TTS allows plain HTTP; OTA (step (g)) never does.
- **Failure behaviour.** In the failure cases tested — dead
  endpoint, bad key, no network — the reply still arrives as text
  on the screen. Voice is an enhancement, not a single point of
  failure. And don't post serial captures without reading them
  first: a capture can include a `>tts.key=` line you typed, even
  though the `>tts?` report never prints the key.

---

*How this guide was verified: every fix in it was exercised live on
an AIPI Lite EVO in December 2026 — chat, TLS, both speech dialects,
the tail trim, and the self-update module's fetch and
graceful-failure paths. Not yet exercised anywhere: a full
over-the-air update (including its trial-boot rollback), a
full-flash backup restore, the post-OTA boot-selector reset, and
the plain AIPI Lite — step (g) tells you to watch your first
update on serial, and step (b) flags the restore the same way. A pre-publish hygiene scan (secrets and
personal identifiers, over the tree, its history, and the built
image) was run for this release; the name Henry in the code is the
byline of the Muse who built the kit, there on purpose — Henry is
also the kit's default character (see the README's avatar section).*
