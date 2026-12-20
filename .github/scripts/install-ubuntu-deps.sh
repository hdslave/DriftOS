#!/usr/bin/env bash
# All CI dependencies come from Ubuntu. Ignore unrelated runner feeds without
# editing the runner's APT configuration. Noble uses deb822, Jammy a list.
set -euo pipefail
sources=/etc/apt/sources.list.d/ubuntu.sources
if [[ ! -s "$sources" ]]; then
    sources=/etc/apt/sources.list
fi
if [[ ! -s "$sources" ]]; then
    echo "No Ubuntu package sources found" >&2
    exit 1
fi
options=(-o "Dir::Etc::sourcelist=$sources" -o Dir::Etc::sourceparts=- -o Acquire::Retries=3)
sudo apt-get "${options[@]}" update
sudo apt-get "${options[@]}" install -y "$@"
