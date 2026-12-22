#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-only
# Put a released version onto https://drivesim.org:   tools/deploy.sh v2.1.2 [--stage]
#
# Takes the browser build that CI made for the tag's commit (the "github-pages" artifact of build.yml – the same
# files the test site shows), points it at the site's own map address (map/, as the build is made; CI turns it to
# the test site's neighbour) and puts it into /var/www/drivesim on the VPS: unpacked beside the live folder first,
# then swapped in, the folder before kept as drivesim.before (one step back: --back).
#   --stage   everything but the swap (the new folder stays at /var/www/drivesim.next)
#   --back    swap drivesim.before in again
# Needs gh (the repository's account) and gcloud (logged in; the VPS has no IPv4 address of its own, so the
# connection goes through IAP).
set -euo pipefail
REPO="${FS_REPO:-drivesim-org/driving-simulator.cpp}"
PROJECT="${FS_GCP_PROJECT:-project-74234dd4-fca1-4743-ab0}"
ZONE="${FS_GCP_ZONE:-us-central1-b}"
VM="${FS_GCP_VM:-instance-20260330-175230}"
SSH_HOST="${FS_SSH_HOST:-}"
SSH_KEY="${FS_SSH_KEY:-$HOME/.ssh/google_compute_engine}"
ROOT=/var/www/drivesim
on_vm() {
  if [ -n "$SSH_HOST" ]; then
    ssh -o BatchMode=yes -o StrictHostKeyChecking=accept-new -i "$SSH_KEY" "$SSH_HOST" "$1"
  else
    gcloud compute ssh "$VM" --project "$PROJECT" --zone "$ZONE" --quiet --tunnel-through-iap --command "$1"
  fi
}
to_vm() {
  if [ -n "$SSH_HOST" ]; then
    local target="$SSH_HOST"
    case "$target" in
      *\[*\]) ;;
      *@*:*) target="${target%%@*}@[${target#*@}]" ;;
      *:*)   target="[$target]" ;;
    esac
    scp -o BatchMode=yes -o StrictHostKeyChecking=accept-new -i "$SSH_KEY" "$1" "$target:$2"
  else
    gcloud compute scp "$1" "$VM:$2" --project "$PROJECT" --zone "$ZONE" --quiet --tunnel-through-iap
  fi
}

if [ "${1:-}" = "--back" ]; then
  on_vm "set -e; test -d $ROOT.before; sudo mv $ROOT $ROOT.next && sudo mv $ROOT.before $ROOT && sudo mv $ROOT.next $ROOT.before; grep -o 'fahrsim-version\" content=\"[^\"]*' $ROOT/index.html || true"
  echo "the folder before is live again"; exit 0
fi

tag="${1:?usage: tools/deploy.sh vX.Y.Z [--stage]}"; stage="${2:-}"
sha=$(gh api "repos/$REPO/commits/$tag" -q .sha)
run=$(gh run list -R "$REPO" -w build -c "$sha" -s success -L 1 --json databaseId -q '.[0].databaseId')
[ -n "$run" ] || { echo "no green build run for $tag ($sha)"; exit 1; }
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
gh run download "$run" -R "$REPO" -n github-pages -D "$work/dl"
mkdir "$work/site"; tar -xf "$work/dl/artifact.tar" -C "$work/site"
# the site's own map address, as the build is made (CI's sed for the test site, undone)
sed -i 's|<meta name="fahrsim-map" content="[^"]*" />|<meta name="fahrsim-map" content="map/" />|' "$work/site/index.html"
grep -q '<meta name="fahrsim-map" content="map/" />' "$work/site/index.html"
test -s "$work/site/fahrsim.wasm"
# the server lets browsers keep the program for a week and the page's files for an hour: each version asks for its
# own addresses (?v=<commit>), so nobody runs a new page with an old program
v=${sha:0:12}
sed -i \
  -e "s|src=\"fahrsim\.js\"|src=\"fahrsim.js?v=$v\"|" \
  -e "s|s\.src = 'fahrsim\.js'|s.src = 'fahrsim.js?v=$v'|" \
  -e "s|\(href=\"css/[a-z0-9-]*\.css\)\"|\1?v=$v\"|g" \
  "$work/site/index.html"
sed -i "s|var f=\"fahrsim\.wasm\"|var f=\"fahrsim.wasm?v=$v\"|" "$work/site/fahrsim.js"
grep -q "fahrsim\.js?v=$v" "$work/site/index.html"
grep -q "fahrsim\.wasm?v=$v" "$work/site/fahrsim.js"
echo "$tag $sha (run $run)" > "$work/site/version.txt"
tar -C "$work/site" -czf "$work/site.tgz" .
echo "$tag: $(du -sh "$work/site" | cut -f1) unpacked, $(du -h "$work/site.tgz" | cut -f1) to send"
to_vm "$work/site.tgz" "/tmp/drivesim-site.tgz"
on_vm "set -e; owner=\$(stat -c %U:%G $ROOT); sudo rm -rf $ROOT.next; sudo mkdir $ROOT.next; sudo tar -xzf /tmp/drivesim-site.tgz -C $ROOT.next; rm /tmp/drivesim-site.tgz; sudo chown -R \$owner $ROOT.next; sudo chmod -R u=rwX,go=rX $ROOT.next; test -s $ROOT.next/fahrsim.wasm; cat $ROOT.next/version.txt; df -h / | tail -1"
if [ "$stage" = "--stage" ]; then echo "staged at $ROOT.next – not live"; exit 0; fi
on_vm "set -e; sudo rm -rf $ROOT.before; sudo mv $ROOT $ROOT.before; sudo mv $ROOT.next $ROOT"
sleep 2
live=$(curl -fsS "https://drivesim.org/version.txt?$(date +%s)" || true)
echo "live: $live"
case "$live" in "$tag "*) echo "$tag is on https://drivesim.org";; *) echo "the site does not answer with $tag yet (a cache in front? check by hand)"; exit 1;; esac
