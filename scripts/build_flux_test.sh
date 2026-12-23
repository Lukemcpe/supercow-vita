#!/usr/bin/env bash
# Keep old local commands working after the switch to FluxGL.
exec bash "$(dirname "$0")/build_both.sh" "$@"
