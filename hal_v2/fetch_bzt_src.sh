#!/bin/bash
#
# Downloading Telink BLE and Zigbee sources (develop_bzt branches).
# !!! This script is for Telink internal usage only !!!
#
# Usage: ./fetch_bzt_src.sh
# Copyright (c) 2026 Telink Semiconductor
# SPDX-License-Identifier: Apache-2.0

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)

# default values
BLE_REPO_URL="http://192.168.48.36/src/ble/telink_b91m_ble_multi_connection_src.git"
BLE_TARGET="develop_bzt/V4.0.4.8"
BLE_DEST_DIR="$SCRIPT_DIR/tl_ble_src"

ZIGBEE_REPO_URL="http://192.168.48.36/src/zigbee/telink_zigbee_src.git"
ZIGBEE_TARGET="develop_bzt"
ZIGBEE_DEST_DIR="$SCRIPT_DIR/tl_zigbee_src"

# show help message
show_help() {
    echo "Usage: $0"
    echo ""
    echo "Fetch the Telink BLE and Zigbee sources:"
    echo "  BLE     : $BLE_REPO_URL ($BLE_TARGET)"
    echo "  Zigbee  : $ZIGBEE_REPO_URL ($ZIGBEE_TARGET)"
    echo ""
    echo "The repositories are cloned into:"
    echo "  $BLE_DEST_DIR"
    echo "  $ZIGBEE_DEST_DIR"
    echo ""
}

# check parameters
case "$1" in
    -h|--help)
        show_help
        exit 0
        ;;
    "")
        ;;
    *)
        echo "Error: unknown parameter '$1'"
        show_help
        exit 1
        ;;
esac

# sync_repo <name> <repo_url> <target> <dest_dir>
sync_repo() {
    local name="$1"
    local repo_url="$2"
    local target="$3"
    local dest_dir="$4"
    local current_commit

    echo "=========================================="
    echo "Fetching Telink $name sources"
    echo "=========================================="
    echo "Repository: $repo_url"
    echo "Target: $target"
    echo "Destination: $dest_dir"
    echo "=========================================="

    # check if target repo exists
    if [ -d "$dest_dir/.git" ]; then
        echo "Repository already exists, updating..."
        cd "$dest_dir" || return 1

        # acquire latest data
        git fetch --all --tags --prune || return 1
    else
        # repository does not exist, clone it
        echo "Cloning repository..."
        git clone "$repo_url" "$dest_dir" || return 1
        cd "$dest_dir" || return 1
    fi

    # try to checkout target as local branch, remote branch, or commit/tag
    if git show-ref --quiet --verify "refs/heads/$target"; then
        # TARGET is local branch
        git checkout "$target" || return 1
    elif git show-ref --quiet --verify "refs/remotes/origin/$target"; then
        # TARGET is remote branch
        git checkout -b "$target" --track "origin/$target" 2>/dev/null || git checkout "$target" || return 1
    elif git rev-parse --quiet --verify "$target^{commit}" >/dev/null 2>&1; then
        # TARGET is valid commit hash or tag
        git checkout "$target" || return 1
    else
        echo "Error: Target '$target' not found. Please check the branch name, commit hash, or tag."
        return 1
    fi

    # update the branch from origin
    if git rev-parse --quiet --verify "refs/remotes/origin/$target" >/dev/null 2>&1; then
        git pull --ff-only origin "$target" || echo "Warning: failed to update '$target' (local changes or diverged history?)"
    fi

    current_commit=$(git rev-parse HEAD)
    echo "------------------------------------------"
    echo "Sync complete!"
    echo "Current directory: $(pwd)"
    echo "Current Commit: $current_commit"
    echo ""

    cd "$SCRIPT_DIR" || return 1
    return 0
}

FAILED=0

sync_repo "BLE" "$BLE_REPO_URL" "$BLE_TARGET" "$BLE_DEST_DIR" || FAILED=1
sync_repo "Zigbee" "$ZIGBEE_REPO_URL" "$ZIGBEE_TARGET" "$ZIGBEE_DEST_DIR" || FAILED=1

echo "=========================================="
if [ "$FAILED" -eq 0 ]; then
    echo "All sources are up to date."
    exit 0
else
    echo "One or more repositories failed to sync."
    exit 1
fi
