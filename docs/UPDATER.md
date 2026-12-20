# Update check

HeroRecorder checks for a newer release by reading one small JSON file over
HTTPS. Nothing else is contacted, nothing is sent, and no account is needed.

## The endpoint

    https://raw.githubusercontent.com/marwan-younis1/HeroRecorder/main/version.json

The URL lives in `settings.ini` as `update_manifest_url`, so it can be changed
without a rebuild. The value above is the real one for this repository.

## The file

```json
{
  "schema": 1,
  "version": "3.0.0",
  "channel": "stable",
  "released": "2026-12-20",
  "minimum_supported": "3.0.0",
  "notes_url": "https://github.com/marwan-younis1/HeroRecorder/releases/tag/v3.0.0",
  "assets": {
    "installer": { "url": "...exe", "sha256": "...", "size": 0 },
    "portable":  { "url": "...zip", "sha256": "...", "size": 0 }
  }
}
```

- `version` is the newest published version, in `MAJOR.MINOR.PATCH` form.
- `minimum_supported` is the oldest version still supported. A running version
  below it should tell the user the update is required rather than optional.
- `assets.*.url` is the direct download.
- `assets.*.sha256` is the lowercase hex digest of that file. It is filled in
  at release time from the artefact itself, never by hand and never in advance.
  While it is empty the updater must not verify, and must tell the user the
  download could not be checked. An empty digest is a release that has not
  finished publishing, not a licence to skip verification silently.
- `assets.*.size` is bytes, for progress display. Zero means unknown.

## Rules for the checker

1. Runs off the UI thread, after the main window is usable. It must never block
   startup and never delay recording.
2. One request, short timeout (5 seconds), no retries in the same session.
3. Any failure - offline, DNS, timeout, non-200, unparsable JSON - is silent.
   The user sees nothing. A failed check is not an error the user needs.
4. Compare numerically, part by part: 3.0.10 is newer than 3.0.9.
5. Only when the manifest version is newer than the running version, and the
   user has not skipped that exact version, offer the update.
6. On download, verify `sha256` when it is present. If it does not match, stop
   and say the download was damaged; never run it. If it is absent, say the
   download could not be verified before offering to run it.
7. Offer both the installer and the portable zip, since the portable build is
   what screen-reader users often keep on a stick.
8. Remember a skipped version in `settings.ini` so the prompt does not return
   until something newer appears.

## Publishing a release

1. Bump the version in the build, rebuild, run `build_and_package.bat`.
2. Compute the digests and sizes from the artefacts that will actually be
   uploaded:
   `certutil -hashfile HeroRecorder_Setup_vX.Y.Z.exe SHA256`, the same for the
   portable zip, and their byte sizes.
3. Create the GitHub release tagged `vX.Y.Z`, attach both files.
4. Update `version.json` on `main` with the new version, URLs, digests and
   sizes, then commit it. The manifest is what the app reads, so committing it
   is the step that publishes the update; do it only after the assets are
   uploaded, and never with empty digests.
