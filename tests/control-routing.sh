#!/bin/sh
exec "${LUAJIT:-luajit}" "$(dirname "$0")/control-routing.lua" "$@"
