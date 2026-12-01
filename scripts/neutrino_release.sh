#!/usr/bin/env bash
set -euo pipefail

repo=ps2max32/neutrino
# The development build uses a moving `latest` tag. Tagged betas and stable
# releases can be published independently, and moving tags can replace their asset in place.
release=$(gh api --paginate "repos/$repo/releases?per_page=100" | jq -ser '
  add
  | map(select(.draft == false and .published_at != null))
  | [ .[] | .tag_name as $tag | .published_at as $published
      | select($tag == "latest" or ($tag | test("^v[0-9]+[.][0-9]+[.][0-9]+(-[A-Za-z0-9.-]+)?$")))
      | .assets[]
      | select(if $tag == "latest" then (.name | test("^neutrino_v[0-9][A-Za-z0-9.-]*[.]7z$"))
               else .name == "neutrino_\($tag).7z" end)
      | [([$published, .updated_at] | max), $tag, .name, (.digest // "")] ]
  | max_by(.[0]) // error("no published Neutrino archive")
  | .[1:]
  | @tsv')
IFS=$'\t' read -r tag asset digest <<< "$release"
if [[ ! "$digest" =~ ^sha256:[0-9a-f]{64}$ ]]; then
  echo "GitHub did not provide a SHA-256 for $asset" >&2
  exit 1
fi

if [[ $# == 0 ]]; then
  printf '%s\t%s\t%s\n' "$tag" "$asset" "${digest#sha256:}"
else
  mkdir -p "$1"
  gh release download "$tag" --repo "$repo" --dir "$1" --pattern "$asset" --clobber >&2
  printf '%s  %s\n' "${digest#sha256:}" "$1/$asset" | sha256sum --check >&2
  printf '%s\n' "$1/$asset"
fi
