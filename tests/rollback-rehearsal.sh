#!/bin/sh
exec "${LUAJIT:-luajit}" "$(dirname "$0")/rehearse.lua" rollback "$@"
