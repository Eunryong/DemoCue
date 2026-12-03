#!/usr/bin/env bash
# Downloads the models listed in scripts/models.txt into models/ and verifies each sha256.
# A file already present with the right hash is not downloaded again. Kiwi's archive is unpacked
# into models/kiwi.
set -euo pipefail

root="$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"
dest="$root/models"
mkdir -p "$dest"

sha_of() { shasum -a 256 "$1" | cut -d' ' -f1; }

grep -v '^#' "$root/scripts/models.txt" | while read -r sha file url; do
  target="$dest/$file"
  if [[ -f "$target" && "$(sha_of "$target")" == "$sha" ]]; then
    echo "ok (cached) $file" >&2
  else
    curl --fail --location --silent --show-error -o "$target.part" "$url"
    actual="$(sha_of "$target.part")"
    if [[ "$actual" != "$sha" ]]; then
      rm -f "$target.part"
      echo "sha256 mismatch for $file: expected $sha, got $actual" >&2
      exit 1
    fi
    mv "$target.part" "$target"
    echo "ok (downloaded) $file" >&2
  fi
  if [[ "$file" == kiwi_model_*.tgz ]]; then
    # The archive holds models/cong/base/<files>.
    mkdir -p "$dest/kiwi"
    tar -xzf "$target" -C "$dest/kiwi" --strip-components 3
  fi
done
