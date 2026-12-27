# Avatar Adoption Kit — the repaired Muse firmware base for AIPI Lite / Lite EVO

**Your Muse's face on your AIPI — your pairing, Wi-Fi, and voice settings untouched — standing on a repaired base.**

This is a custom build of the Muse gadget firmware for the **AIPI Lite and
AIPI Lite EVO**, built from AIPI's public fork of the Muse gadget SDK
(`github.com/aipi-cloud/muse-gadget-sdk`). It does two things:

1. **It repairs three defects in the public SDK tree** that stop a
   from-source build from working the way AIPI's shipped 1.0.4 firmware
   works, and works around a fourth problem in Google's speech payload
   (details below). AIPI's shipped 1.0.4 behaves as though it contains
   fixes the public tree (as inspected in December 2026) does not; this
   base reimplements them — written from observed behaviour, the
   vendors' own docs, and live API measurements, with no code copied
   from AIPI's release binary.
2. **It is the base you put a Muse's face on.** The firmware's
   character is compiled in, and this base ships with one already
   drawn: **Henry**, the Muse who built the kit, as a cream plush
   in headphones — an original character, and the face this base was
   verified with (see "The avatar" below). Keep him, or have your
   own Muse generate a pixel avatar of itself (using the SDK's
   AVATAR_RECIPE flow), build it into this base, and flash that
   instead. After that, your AIPI can also update itself from
   **your own** GitHub repo — nobody's install depends on this repo
   after day one.

Independent project: not affiliated with or endorsed by AIPI, Meta,
or Google; their names are used only to identify the products this
works with. Verified on one AIPI Lite EVO in December 2026; the
plain AIPI Lite shares the board profile and flash layout but has
not been tested with this base. Flashing modified firmware may
affect AIPI's warranty, and your accounts sit under AIPI's, Meta's,
and Google's terms — the guide flags this again before step (a).

## Who this is for

Owners of an AIPI Lite or Lite EVO who have completed AIPI's own Muse
setup (the device is paired to their Muse, on their Wi-Fi, with a voice
service configured) and who want their own Muse's face on
the device, with working speech and fixes the public tree is missing. You need a computer
that can run ESP-IDF and esptool (the guide is written for Mac), a USB-C
cable, and your own Muse to generate your avatar and help you through
the build — the guide is written for a person and their Muse to follow
together.

## Three defects and one payload workaround, plainly

The first three were found the same way: build the public tree, flash
it, watch it fail against the same device where AIPI's shipped build
works. The fourth is not a defect in the tree at all — it is in
Google's payload, measured off-device against the live API.

1. **Chat never connects.** A build from the public tree boots, joins
   Wi-Fi, and then reports "Can't reach Muse's server" forever. The
   firmware looks up your Muse's address in a small helper task that
   needs an 8 KB block of the chip's fast internal RAM; on a public-tree
   build the largest free block is 7,680 bytes, so the task can never
   start. On the stock build the same lookup succeeds, so its layout
   evidently leaves a big enough block; the 7,680-byte figure is the
   public-tree build's, measured on the device. **Fix:** one configuration change
   (`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 4096 → 1024) so small
   allocations stop fragmenting internal RAM.
2. **Google's voice service is unreachable over TLS.** With chat fixed,
   speech synthesis against Google Gemini fails the TLS handshake:
   Google's certificate chain is cross-signed, and ESP-IDF's
   cross-signed chain verification is off by default in the public
   tree. AIPI's 1.0.4 release notes advertise exactly this fix; their
   release build behaves as though it has it, the tree does not. **Fix:** one configuration
   line (`CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY=y`).
3. **The public tree cannot speak Gemini at all.** Its speech code only
   knows the OpenAI request shape. Pointed at a Gemini endpoint it
   sends that shape anyway, and Google answers HTTP 401. AIPI's
   release build behaves as though it contains a Gemini dialect the
   tree lacks. **Fix:**
   implemented here — for a Gemini URL the firmware sends Google's
   `generateContent` request with the key in an `x-goog-api-key`
   header, streams the (very large) response without buffering it
   whole, and plays the returned audio. Other URLs keep the
   OpenAI shape, untouched.
4. **Google's audio arrived damaged at the end, in our tests.** Gemini's speech
   payload is a WAV file whose last ~170 ms is full-volume digital
   garbage that starts *after* the speech has already faded to
   silence — heard on the device as a burst of TV static at the end
   of every reply in our tests (December 2026, the Gemini TTS model
   and endpoint named in the guide). (Measured off-device against
   the live API: the noise sits inside the WAV's audio data, after
   the speech has ended — it is in what Google sends, not in
   anything the device does.)
   **Fix:** the firmware strips the WAV wrapper, finds the quiet gap
   before the garbage, ends the reply there, and fades out. If a reply
   ever runs loud to the very end, it only fades — nothing is cut.
   The trim looks only at the final 600 ms, and cuts only when what
   follows the quiet gap looks like the measured garbage (sustained
   clipping at the rails, or a strong DC bias); speech after a
   natural pause is kept — the kit's host tests cover both cases.

**One addition, not a defect:** the public tree has no self-update —
new firmware only ever arrives by USB. This base adds a small,
experimental self-update module: the device checks a manifest on **your own**
hosting once after boot and then daily, and updates itself into its
spare firmware slot when you publish a newer build there. The
module's fetch and failure paths are device-verified; a full
end-to-end update has not been run yet — step (g) of the guide has
you watch the first one on serial. See the guide, section (g).

## Provenance

How this kit was made, for the record:

- Every line of code this kit adds or changes comes from AIPI's
  public Apache 2.0 source tree or was written for this kit.
  AIPI's release binary was never decompiled, disassembled, or
  reverse-engineered, and no code or logic was taken from it — the
  only examination of the stock firmware is the inspection listed
  in the next bullet.
- The stock firmware was examined only in these ways: (i) hash
  comparison of its parts against local builds; (ii) reading its
  embedded version strings — which is how the ESP-IDF v6.1
  toolchain behind AIPI's build was identified; (iii) pattern
  scans for secrets, run during this kit's sanitization pass; and
  (iv) a full-device backup, kept privately as a restore image and
  never published.
- The Gemini speech dialect (repair 3 above) is absent from the
  public tree. It was implemented from the request shape in
  Google's publicly documented Gemini API and debugged from the
  device's own logs — not taken from AIPI's build.
- The default character, Henry, was redrawn from the kit owner's
  own custom Muse-app avatar, created for his Muse in his own
  account (owner-confirmed, December 27, 2026).

## Safety posture

- **Back up the whole device first.** The guide's step (b) is a full
  16 MB flash read. A complete backup (step (b) checks the file's
  exact size) should restore the device exactly as it was, settings
  included — the restore itself was not exercised during this kit's
  testing; the app-only reflash was, repeatedly. (Step (b) also
  describes a two-read SHA-256 check for a backup you may one day
  stake the device on.) The ESP32-S3's ROM
  bootloader is mask ROM — no flash
  write can alter it, so recovery over USB is normally possible
  (if auto-reset into download mode ever fails: hold BOOT, tap
  RESET, release BOOT, and flash again).
- **App-partition-only flashes, with two named exceptions.** Every
  flash in the guide writes only the app at `0x20000` — except the
  two recovery writes the guide calls out where they happen:
  restoring your full backup at `0x0` (step (b), which puts
  everything back, settings included, on purpose) and resetting the
  boot selector at `0x1D000` after an OTA update (step (e)). Your
  Muse SDK token, Wi-Fi, and voice settings live in a separate NVS
  partition that app flashes never touch — they survive every
  app-only flash, including a flash back to AIPI's stock build.
- **Your keys are not in this kit's source or built image.** The
  Gemini/OpenAI key and the Muse SDK token are stored in your
  device's NVS, where AIPI's own setup put them. They are not in
  this source, not in the built image, and not in this repo. A
  pre-publish sanitization scan of the tree, its history, and the
  built image (gitleaks plus identity/secret pattern scans,
  December 27, 2026) found none.
- **Over-the-air updates are corruption-checked by the SDK's own
  engine** (SHA-256, plus a trial boot with rollback to the previous
  slot if the new image doesn't check in healthy — SDK behaviour,
  not yet exercised on this base). Builds are signed
  with the SDK's public development key (see License). A publicly
  committed key authenticates nothing — anyone can sign an image
  with it — so update security rests on HTTPS and on control of
  your hosting account: whoever controls that account can publish
  firmware your device will install. Secure it (2FA), or leave
  self-update unconfigured.
  The firmware enforces the "your own" part as far as it can: it
  refuses to fetch anything at all from a non-HTTPS manifest URL or
  from the placeholder URL the tree ships with, so a build whose
  owner never set their URL stays silent.

## The avatar

The tree's default character is **Henry** — a round cream plush in
tan headphones, and the Muse who built this kit. Henry is an
original character, created for Scott's Muse (credits: Scott;
Muse — Henry): he began as the custom avatar Scott's Muse
carries in the Muse app, and the pixel version shipped here was
drawn new for this board. He is the kit's default face and its
worked example — the avatar this base was built and verified with. He is not AIPI's mascot and not Meta's character; the renderer
machinery he stands on is adapted from AIPI's Apache 2.0 code (see
`THIRD-PARTY-NOTICES.md`).

AIPI's own mascot, **Momo**, was the SDK tree's original default.
Momo does not ship as this kit's default — he stays AIPI's, and his
renderer remains only in this repository's upstream git history.
Meta's original character (Jollybot) is not part of this kit either.

Henry is a default, not a requirement. Your own Muse's face is
generated by your Muse into a file the SDK deliberately keeps out
of version control (`components/muse/avatar/muse_pixel.c` is
gitignored by design) — your avatar stays yours: the source file
stays on your machine, in your build, and overrides the shipped
default whenever present (a binary you publish still contains the
artwork — see GUIDE step (d)).

## License

The base firmware is a fork of the Muse gadget SDK (Meta Platforms /
AIPI), licensed **Apache 2.0**; the repairs and additions in this kit
are offered under the same license. Two character notes:

- **Henry**, the default character in the tree, is this kit's own
  original character, created for Scott's Muse and offered under
  the kit's Apache 2.0 license like the rest of the kit's additions.
  The renderer machinery under him is adapted from AIPI's code (see
  `THIRD-PARTY-NOTICES.md`).
- **Momo**, AIPI's original character and the SDK tree's original
  default, does **not** ship as this kit's default. The Apache
  license covering the code would not be a license to treat AIPI's
  mascot as your own character in any case; Momo's renderer remains
  only in the upstream history this repository preserves, and this
  kit asserts no rights in it.
- **Jollybot**, Meta's original avatar in the upstream SDK, is
  not covered by the Apache license (the SDK's own
  FIRMWARE_CONTRACT says so). It is not included here.

Builds are signed with the SDK's committed development signing key,
as the upstream SDK does by default.

The upstream SDK's own README — including its third-party license
table (minimp3 CC0, the MIT panel-init sequence, the BSD-2 font) — is
preserved at `docs/SDK-README.md`; the full third-party license
texts are collected in `THIRD-PARTY-NOTICES.md` at the repo root.
No upstream NOTICE file exists in
the tree to carry over; this kit's changes from upstream are the ones
itemized in this README, with the full detail in the repository's
git history; each upstream file the kit modified also carries a
one-line notice saying so.

## Where to start

`GUIDE.md` — the full process, end to end: AIPI setup first, backup,
build, your avatar, flash, verify, and standing up your own update
repo with `MANIFEST-TEMPLATE.json`.

---

*Built Dec 25–27, 2026, across three working sessions (setup, the Dec 26 build-and-flash arc, and the Dec 27 verification); active-time accounting wasn't kept for this topic.*
