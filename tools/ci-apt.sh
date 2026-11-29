#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
#
# `apt-get install` for CI that survives a flaky Ubuntu mirror. A single dropped
# connection to archive.ubuntu.com failed AppVeyor build 1.0.173.
#
#   bash tools/ci-apt.sh PACKAGE...
#
# Three attempts, each after a fresh `apt-get update`, which also restores an
# index that a dropped connection left incomplete.

opts=(-o Acquire::Retries=3 -o Acquire::http::Timeout=30)

for attempt in 1 2 3; do
    sudo apt-get "${opts[@]}" update -qq
    if sudo apt-get "${opts[@]}" install -y --no-install-recommends "$@"; then
        exit 0
    fi
    echo "ci-apt: attempt $attempt of 3 failed: $*" >&2
    [ "$attempt" -lt 3 ] && sleep "$((attempt * 30))"
done
exit 1
